/*
 * K Language runtime — File I/O C wrappers
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * Thin wrappers around POSIX / C stdio functions for the K standard library
 * File I/O classes (File, FileDescriptor, FileInputStream, FileOutputStream).
 *
 * All functions are prefixed __k_io_file_ and use void* for the opaque
 * FILE* handle (mapped to CFile* on the K side).
 *
 * A managed task must not block its carrier here.  Stream calls served by the
 * stdio buffer, or writing to a descriptor that cannot block, stay inline;
 * calls that may block run on the blocking lane, one at a time and in call order
 * per FILE*.  Path operations always use the lane.  Other callers run every call
 * directly.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdio_ext.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>

#include "../../runtime/blocking_lane.h"
#include "../../runtime/fiber_runtime.h"

/* ── UTF-32 (K char) → UTF-8 path transcoding ───────────────────────────────
 * K `char` is a 32-bit Unicode scalar value (UTF-32). Filesystem paths passed
 * to libc must be UTF-8 byte strings, so every path/mode argument coming from
 * the K side is a null-terminated UTF-32 string that we transcode here. */

#define K_PATH_BUF 8192

static void k_utf32_to_utf8(const uint32_t* src, char* dst, size_t dst_cap) {
    size_t out = 0;
    if (!src) { if (dst_cap) dst[0] = '\0'; return; }
    for (size_t i = 0; src[i] != 0 && out + 4 < dst_cap; ++i) {
        uint32_t cp = src[i];
        if (cp < 0x80) {
            dst[out++] = (char)cp;
        } else if (cp < 0x800) {
            dst[out++] = (char)(0xC0 | (cp >> 6));
            dst[out++] = (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            dst[out++] = (char)(0xE0 | (cp >> 12));
            dst[out++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            dst[out++] = (char)(0x80 | (cp & 0x3F));
        } else {
            dst[out++] = (char)(0xF0 | (cp >> 18));
            dst[out++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            dst[out++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            dst[out++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    dst[out] = '\0';
}

static int k_utf8_to_utf32(const char* src, uint32_t* dst, size_t dst_cap) {
    if (!src || !dst || dst_cap == 0) return -1;
    size_t out = 0;
    size_t in = 0;
    while (src[in] != '\0' && out + 1 < dst_cap) {
        uint8_t c = (uint8_t)src[in++];
        uint32_t cp;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0) {
            if ((src[in] & 0xC0) != 0x80) break;
            cp = ((c & 0x1F) << 6) | (src[in++] & 0x3F);
        } else if ((c & 0xF0) == 0xE0) {
            if ((src[in] & 0xC0) != 0x80 || (src[in+1] & 0xC0) != 0x80) break;
            cp = ((c & 0x0F) << 12) | ((src[in++] & 0x3F) << 6);
            cp |= (src[in++] & 0x3F);
        } else if ((c & 0xF8) == 0xF0) {
            if ((src[in] & 0xC0) != 0x80 || (src[in+1] & 0xC0) != 0x80 || (src[in+2] & 0xC0) != 0x80) break;
            cp = ((c & 0x07) << 18) | ((src[in++] & 0x3F) << 12);
            cp |= ((src[in++] & 0x3F) << 6);
            cp |= (src[in++] & 0x3F);
        } else {
            break;
        }
        dst[out++] = cp;
    }
    dst[out] = 0;
    return (int)out;
}

/* ── Lane dispatch ──────────────────────────────────────────────────────── */

typedef struct {
    FILE*       fp;
    void*       buf;
    const void* data;
    int32_t     len;
    int         byte;
    int         result;
} KStreamOp;

/* Run a stream call, inline when `inline_call` can serve it without blocking. */
static void stream_call(FILE* fp, bool (*inline_call)(KStreamOp*),
                        void (*call)(void*), KStreamOp* op) {
    if (!k_fiber_current()) {
        call(op);
        return;
    }
    if (inline_call && !k_blocking_serial_busy(fp) && ftrylockfile(fp) == 0) {
        bool served = inline_call(op); /* the FILE lock is recursive */
        funlockfile(fp);
        if (served) return;
    }
    k_blocking_call_serial(fp, call, op);
}

/* Whether `len` bytes are absorbed by the write buffer without a flush. */
static bool fits_write_buffer(FILE* fp, const void* data, size_t len) {
    size_t size = __fbufsize(fp), pending = __fpending(fp);
    return size > 1 && pending < size && len < size - pending &&
           (!__flbf(fp) || !memchr(data, '\n', len));
}

/* Whether pushing the pending bytes plus `len` cannot block: a writable pipe or
 * socket takes PIPE_BUF bytes at once and a regular file is always writable.
 * This keeps unbuffered (stderr) and line-buffered output free of suspensions
 * as long as its reader keeps up. */
static bool fd_accepts(FILE* fp, size_t len) {
    size_t pending = __fpending(fp);
    if (pending > PIPE_BUF || len > PIPE_BUF - pending) return false;
    struct pollfd ready = { .fd = fileno_unlocked(fp), .events = POLLOUT };
    int err = errno;
    bool accepts = ready.fd >= 0 && poll(&ready, 1, 0) == 1 && ready.revents == POLLOUT;
    errno = err;
    return accepts;
}

typedef struct {
    const char* path;
    const char* other;
    int         flags;
    ssize_t     result;
    void*       ptr;
    struct stat st;
} KPathOp;

static void do_stat(void* raw) {
    KPathOp* op = raw;
    op->result = stat(op->path, &op->st);
}

static void do_lstat(void* raw) {
    KPathOp* op = raw;
    op->result = lstat(op->path, &op->st);
}

/* ── FILE* open / close ─────────────────────────────────────────────────── */

static void do_fopen(void* raw) {
    KPathOp* op = raw;
    op->ptr = fopen(op->path, op->other); /* a FIFO blocks until its peer */
}

void* __k_io_file_fopen(const uint32_t* path, const uint32_t* mode) {
    char pbuf[K_PATH_BUF];
    char mbuf[16];
    k_utf32_to_utf8(path, pbuf, sizeof(pbuf));
    k_utf32_to_utf8(mode, mbuf, sizeof(mbuf));
    KPathOp op = { .path = pbuf, .other = mbuf };
    k_blocking_call(do_fopen, &op);
    return op.ptr;
}

static void do_fclose(void* raw) {
    KStreamOp* op = raw;
    op->result = fclose(op->fp);
}

int __k_io_file_fclose(void* fp) {
    if (!fp) return -1;
    KStreamOp op = { .fp = fp };
    stream_call(op.fp, NULL, do_fclose, &op);
    return op.result;
}

/* ── Single-byte read / write ───────────────────────────────────────────── */

static void do_getc(void* raw) {
    KStreamOp* op = raw;
    int c = fgetc(op->fp);
    op->result = (c == EOF) ? -1 : c;
}

static bool buffered_getc(KStreamOp* op) {
    if (op->fp->_IO_read_ptr >= op->fp->_IO_read_end) return false;
    do_getc(op);
    return true;
}

int __k_io_file_fread_byte(void* fp) {
    if (!fp) return -1;
    KStreamOp op = { .fp = fp };
    stream_call(op.fp, buffered_getc, do_getc, &op);
    return op.result;
}

static void do_putc(void* raw) {
    KStreamOp* op = raw;
    op->result = (fputc(op->byte, op->fp) == EOF) ? -1 : 0;
}

static bool buffered_putc(KStreamOp* op) {
    char byte = (char)op->byte;
    if (!fits_write_buffer(op->fp, &byte, 1) && !fd_accepts(op->fp, 1)) return false;
    do_putc(op);
    return true;
}

int __k_io_file_fwrite_byte(void* fp, int32_t b) {
    if (!fp) return -1;
    KStreamOp op = { .fp = fp, .byte = b & 0xFF };
    stream_call(op.fp, buffered_putc, do_putc, &op);
    return op.result;
}

/* ── Bulk read / write ──────────────────────────────────────────────────── */

static void do_fread(void* raw) {
    KStreamOp* op = raw;
    size_t n = fread(op->buf, 1, (size_t)op->len, op->fp);
    if (n == 0) op->result = !feof(op->fp) && ferror(op->fp) ? -1 : 0;
    else op->result = (int)n;
}

static bool buffered_fread(KStreamOp* op) {
    if (op->fp->_IO_read_end - op->fp->_IO_read_ptr < op->len) return false;
    do_fread(op);
    return true;
}

int32_t __k_io_file_fread(void* fp, uint8_t* buf, int32_t len) {
    if (!fp || !buf || len <= 0) return -1;
    KStreamOp op = { .fp = fp, .buf = buf, .len = len };
    stream_call(op.fp, buffered_fread, do_fread, &op);
    return op.result;
}

static void do_fwrite(void* raw) {
    KStreamOp* op = raw;
    op->result = (int)fwrite(op->data, 1, (size_t)op->len, op->fp);
}

static bool buffered_fwrite(KStreamOp* op) {
    if (!fits_write_buffer(op->fp, op->data, (size_t)op->len) &&
        !fd_accepts(op->fp, (size_t)op->len)) return false;
    do_fwrite(op);
    return true;
}

int32_t __k_io_file_fwrite(void* fp, const uint8_t* buf, int32_t len) {
    if (!fp || !buf || len <= 0) return 0;
    KStreamOp op = { .fp = fp, .data = buf, .len = len };
    stream_call(op.fp, buffered_fwrite, do_fwrite, &op);
    return op.result;
}

/* ── Flush ──────────────────────────────────────────────────────────────── */

static void do_fflush(void* raw) {
    KStreamOp* op = raw;
    errno = 0;
    op->result = fflush(op->fp);
}

static bool buffered_fflush(KStreamOp* op) {
    if (!__fwriting(op->fp)) return false;
    if (__fpending(op->fp) != 0) {
        if (!fd_accepts(op->fp, 0)) return false;
        do_fflush(op);
        return true;
    }
    errno = 0;
    op->result = 0;
    return true;
}

int __k_io_file_fflush(void* fp) {
    if (!fp) return -1;
    KStreamOp op = { .fp = fp };
    stream_call(op.fp, buffered_fflush, do_fflush, &op);
    return op.result;
}

int __k_io_file_errno(void) {
    return errno;
}

/* ── FileDescriptor helpers ─────────────────────────────────────────────── */

int __k_io_file_fileno(void* fp) {
    if (!fp) return -1;
    return fileno((FILE*)fp);
}

void* __k_io_file_get_stdin(void) {
    return (void*)stdin;
}

void* __k_io_file_get_stdout(void) {
    return (void*)stdout;
}

void* __k_io_file_get_stderr(void) {
    return (void*)stderr;
}

/* ── File metadata (stat-based) ─────────────────────────────────────────── */

static int stat_path(const uint32_t* path, struct stat* st) {
    char pbuf[K_PATH_BUF];
    k_utf32_to_utf8(path, pbuf, sizeof(pbuf));
    KPathOp op = { .path = pbuf };
    k_blocking_call(do_stat, &op);
    *st = op.st;
    return (int)op.result;
}

int __k_io_file_exists(const uint32_t* path) {
    struct stat st;
    return (stat_path(path, &st) == 0) ? 1 : 0;
}

int __k_io_file_is_file(const uint32_t* path) {
    struct stat st;
    if (stat_path(path, &st) != 0) return 0;
    return S_ISREG(st.st_mode) ? 1 : 0;
}

int __k_io_file_is_directory(const uint32_t* path) {
    struct stat st;
    if (stat_path(path, &st) != 0) return 0;
    return S_ISDIR(st.st_mode) ? 1 : 0;
}

int64_t __k_io_file_length(const uint32_t* path) {
    struct stat st;
    if (stat_path(path, &st) != 0) return -1;
    return (int64_t)st.st_size;
}

/* ── File management ────────────────────────────────────────────────────── */

static void do_remove(void* raw) {
    KPathOp* op = raw;
    op->result = remove(op->path);
}

int __k_io_file_delete(const uint32_t* path) {
    char pbuf[K_PATH_BUF];
    k_utf32_to_utf8(path, pbuf, sizeof(pbuf));
    KPathOp op = { .path = pbuf };
    k_blocking_call(do_remove, &op);
    return (op.result == 0) ? 0 : -1;
}

static void do_create_new(void* raw) {
    KPathOp* op = raw;
    int fd = open(op->path, O_CREAT | O_EXCL | O_WRONLY, 0644);
    op->result = fd < 0 ? -1 : 0;
    if (fd >= 0) close(fd);
}

int __k_io_file_create_new(const uint32_t* path) {
    char pbuf[K_PATH_BUF];
    k_utf32_to_utf8(path, pbuf, sizeof(pbuf));
    KPathOp op = { .path = pbuf };
    k_blocking_call(do_create_new, &op);
    return (int)op.result;
}

/* ── Path utilities ─────────────────────────────────────────────────────── */

/* Return the code-point index of the last '/' separator, or -1 if none.
 * Operates directly on the UTF-32 path so the returned index matches the
 * K-side char[] indexing used by File.getName(). */
int __k_io_file_last_separator(const uint32_t* path) {
    if (!path) return -1;
    int last = -1;
    for (int i = 0; path[i] != 0; ++i) {
        if (path[i] == (uint32_t)'/') last = i;
    }
    return last;
}

/* ── Extended Filesystem Operations ─────────────────────────────────────── */

int __k_io_fs_lstat_type(const uint32_t* path) {
    char pbuf[K_PATH_BUF];
    k_utf32_to_utf8(path, pbuf, sizeof(pbuf));
    KPathOp op = { .path = pbuf };
    k_blocking_call(do_lstat, &op);
    if (op.result != 0) return -1;
    if (S_ISREG(op.st.st_mode)) return 0;
    if (S_ISDIR(op.st.st_mode)) return 1;
    if (S_ISLNK(op.st.st_mode)) return 2;
    return 3;
}

int64_t __k_io_fs_stat_size(const uint32_t* path) {
    struct stat st;
    if (stat_path(path, &st) != 0) return -1;
    return (int64_t)st.st_size;
}

static void do_mkdir(void* raw) {
    KPathOp* op = raw;
    op->result = mkdir(op->path, (mode_t)op->flags);
}

int __k_io_fs_mkdir(const uint32_t* path, int mode) {
    char pbuf[K_PATH_BUF];
    k_utf32_to_utf8(path, pbuf, sizeof(pbuf));
    KPathOp op = { .path = pbuf, .flags = mode };
    k_blocking_call(do_mkdir, &op);
    return (op.result == 0) ? 0 : -1;
}

static void do_rmdir(void* raw) {
    KPathOp* op = raw;
    op->result = rmdir(op->path);
}

int __k_io_fs_rmdir(const uint32_t* path) {
    char pbuf[K_PATH_BUF];
    k_utf32_to_utf8(path, pbuf, sizeof(pbuf));
    KPathOp op = { .path = pbuf };
    k_blocking_call(do_rmdir, &op);
    return (op.result == 0) ? 0 : -1;
}

static void do_unlink(void* raw) {
    KPathOp* op = raw;
    op->result = unlink(op->path);
}

int __k_io_fs_unlink(const uint32_t* path) {
    char pbuf[K_PATH_BUF];
    k_utf32_to_utf8(path, pbuf, sizeof(pbuf));
    KPathOp op = { .path = pbuf };
    k_blocking_call(do_unlink, &op);
    return (op.result == 0) ? 0 : -1;
}

static void do_rename(void* raw) {
    KPathOp* op = raw;
    op->result = rename(op->path, op->other);
}

int __k_io_fs_rename(const uint32_t* src, const uint32_t* dst) {
    char sbuf[K_PATH_BUF];
    char dbuf[K_PATH_BUF];
    k_utf32_to_utf8(src, sbuf, sizeof(sbuf));
    k_utf32_to_utf8(dst, dbuf, sizeof(dbuf));
    KPathOp op = { .path = sbuf, .other = dbuf };
    k_blocking_call(do_rename, &op);
    return (op.result == 0) ? 0 : -1;
}

static void do_copyfile(void* raw) {
    KPathOp* op = raw;
    op->result = -1;
    int sfd = open(op->path, O_RDONLY);
    if (sfd < 0) return;
    struct stat st;
    if (fstat(sfd, &st) != 0) {
        close(sfd);
        return;
    }
    int flags = O_WRONLY | O_CREAT;
    if (op->flags) {
        flags |= O_TRUNC;
    } else {
        flags |= O_EXCL;
    }
    int dfd = open(op->other, flags, st.st_mode & 0777);
    if (dfd < 0) {
        close(sfd);
        return;
    }
    char buf[65536];
    ssize_t n;
    int err = 0;
    while ((n = read(sfd, buf, sizeof(buf))) > 0) {
        char* p = buf;
        ssize_t remaining = n;
        while (remaining > 0) {
            ssize_t written = write(dfd, p, remaining);
            if (written <= 0) {
                err = -1;
                break;
            }
            remaining -= written;
            p += written;
        }
        if (err != 0) break;
    }
    if (n < 0) err = -1;
    close(sfd);
    close(dfd);
    op->result = err;
}

int __k_io_fs_copyfile(const uint32_t* src, const uint32_t* dst, int overwrite) {
    char sbuf[K_PATH_BUF];
    char dbuf[K_PATH_BUF];
    k_utf32_to_utf8(src, sbuf, sizeof(sbuf));
    k_utf32_to_utf8(dst, dbuf, sizeof(dbuf));
    KPathOp op = { .path = sbuf, .other = dbuf, .flags = overwrite };
    k_blocking_call(do_copyfile, &op);
    return (int)op.result;
}

static void do_readlink(void* raw) {
    KPathOp* op = raw;
    op->result = readlink(op->path, op->ptr, K_PATH_BUF - 1);
}

int __k_io_fs_readlink(const uint32_t* path, uint32_t* target_buf, int max_chars) {
    char pbuf[K_PATH_BUF];
    char tbuf[K_PATH_BUF];
    k_utf32_to_utf8(path, pbuf, sizeof(pbuf));
    KPathOp op = { .path = pbuf, .ptr = tbuf };
    k_blocking_call(do_readlink, &op);
    if (op.result < 0) return -1;
    tbuf[op.result] = '\0';
    return k_utf8_to_utf32(tbuf, target_buf, (size_t)max_chars);
}

static void do_symlink(void* raw) {
    KPathOp* op = raw;
    op->result = symlink(op->path, op->other);
}

int __k_io_fs_symlink(const uint32_t* target, const uint32_t* link) {
    char tbuf[K_PATH_BUF];
    char lbuf[K_PATH_BUF];
    k_utf32_to_utf8(target, tbuf, sizeof(tbuf));
    k_utf32_to_utf8(link, lbuf, sizeof(lbuf));
    KPathOp op = { .path = tbuf, .other = lbuf };
    k_blocking_call(do_symlink, &op);
    return (op.result == 0) ? 0 : -1;
}

/* Resolves the in-memory working directory: no I/O, no lane. */
int __k_io_fs_getcwd(uint32_t* buf, int max_chars) {
    char cwd[K_PATH_BUF];
    if (!getcwd(cwd, sizeof(cwd))) return -1;
    return k_utf8_to_utf32(cwd, buf, (size_t)max_chars);
}

static void do_opendir(void* raw) {
    KPathOp* op = raw;
    op->ptr = opendir(op->path);
}

void* __k_io_fs_opendir(const uint32_t* path) {
    char pbuf[K_PATH_BUF];
    k_utf32_to_utf8(path, pbuf, sizeof(pbuf));
    KPathOp op = { .path = pbuf };
    k_blocking_call(do_opendir, &op);
    return op.ptr;
}

typedef struct {
    DIR*      dir;
    uint32_t* name;
    int       max_chars;
    int*      type;
    int       result;
} KDirOp;

static void do_readdir(void* raw) {
    KDirOp* op = raw;
    struct dirent* entry;
    while ((entry = readdir(op->dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if (op->type) {
#ifdef DT_DIR
            if (entry->d_type == DT_DIR) {
                *op->type = 1;
            } else if (entry->d_type == DT_REG) {
                *op->type = 0;
            } else if (entry->d_type == DT_LNK) {
                *op->type = 2;
            } else {
                *op->type = 3;
            }
#else
            *op->type = 3;
#endif
        }
        k_utf8_to_utf32(entry->d_name, op->name, (size_t)op->max_chars);
        op->result = 1;
        return;
    }
    op->result = 0; // EOF
}

int __k_io_fs_readdir(void* dir, uint32_t* name_buf, int max_chars, int* out_type) {
    if (!dir) return -1;
    KDirOp op = { .dir = dir, .name = name_buf, .max_chars = max_chars, .type = out_type };
    k_blocking_call(do_readdir, &op);
    return op.result;
}

static void do_closedir(void* raw) {
    KDirOp* op = raw;
    op->result = closedir(op->dir);
}

int __k_io_fs_closedir(void* dir) {
    if (!dir) return -1;
    KDirOp op = { .dir = dir };
    k_blocking_call(do_closedir, &op);
    return op.result;
}
