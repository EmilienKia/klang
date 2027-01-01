/*
 * K Language standard library -- serialization I/O file bridge
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#define _GNU_SOURCE
#include <openssl/crypto.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* Status codes shared with serialization_io.k. */
enum {
    SIO_OK = 0,
    SIO_INVALID = -1,        /* invalid path or argument */
    SIO_NOT_FOUND = -2,      /* ENOENT / ENOTDIR */
    SIO_LIMIT = -3,          /* size limit exceeded or file changed while reading */
    SIO_IO = -4,             /* other system failure, errno reported */
    SIO_NOT_DURABLE = -5,    /* renamed in place, but directory fsync failed */
    SIO_NOT_REGULAR = -6     /* not a regular file, or a symbolic link */
};

enum { SIO_PATH_MAX = 4096, SIO_NAME_MAX = 255, SIO_TEMP_ATTEMPTS = 16, SIO_CHUNK = 1 << 30 };

static int fail_errno(int e, int *err) {
    if (err) *err = e;
    if (e == ENOENT || e == ENOTDIR) return SIO_NOT_FOUND;
    if (e == ELOOP) return SIO_NOT_REGULAR;
    return SIO_IO;
}

/* libk's blocking lane keeps a managed caller's carrier free.  Weak: native
 * tests link this bridge without libk and then run the calls directly. */
extern void k_blocking_call(void (*fn)(void *), void *arg) __attribute__((weak));

typedef struct {
    const char *path;
    unsigned long max_bytes;
    unsigned long *size;
    int fd;
    unsigned char *out;
    const unsigned char *data;
    unsigned long length;
    int *err;
    int *cleanup_err;
    int result;
} SioCall;

static void run_blocking(void (*fn)(void *), SioCall *call) {
    if (k_blocking_call) k_blocking_call(fn, call);
    else fn(call);
}

void __k_serialization_io_wipe(unsigned char *data, unsigned long length) {
    if (data && length) OPENSSL_cleanse(data, (size_t)length);
}

void __k_serialization_io_wipe_unsigned(unsigned char *data, unsigned long length) {
    __k_serialization_io_wipe(data, length);
}

/* Returns a read-only descriptor for a regular file of at most max_bytes, or a negative status. */
static int open_file(const char *path, unsigned long max_bytes,
                     unsigned long *size, int *err) {
    if (err) *err = 0;
    if (size) *size = 0;
    if (!path || !size || !path[0] || strlen(path) >= SIO_PATH_MAX) return SIO_INVALID;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) return fail_errno(errno, err);
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int e = errno;
        close(fd);
        return fail_errno(e, err);
    }
    if (!S_ISREG(st.st_mode)) {
        close(fd);
        return SIO_NOT_REGULAR;
    }
    if (st.st_size < 0 || (unsigned long)st.st_size > max_bytes) {
        close(fd);
        return SIO_LIMIT;
    }
    *size = (unsigned long)st.st_size;
    return fd;
}

static void do_open(void *raw) {
    SioCall *call = raw;
    call->result = open_file(call->path, call->max_bytes, call->size, call->err);
}

int __k_serialization_io_open(const char *path, unsigned long max_bytes,
                              unsigned long *size, int *err) {
    SioCall call = { .path = path, .max_bytes = max_bytes, .size = size, .err = err };
    run_blocking(do_open, &call);
    return call.result;
}

/* Reads exactly size bytes and verifies that the file ends there. Does not close fd. */
static int read_file(int fd, unsigned char *out, unsigned long size, int *err) {
    if (err) *err = 0;
    if (fd < 0 || (size && !out)) return SIO_INVALID;
    unsigned long done = 0;
    while (done < size) {
        size_t want = size - done > SIO_CHUNK ? SIO_CHUNK : (size_t)(size - done);
        ssize_t n = read(fd, out + done, want);
        if (n < 0) {
            if (errno == EINTR) continue;
            return fail_errno(errno, err);
        }
        if (n == 0) return SIO_LIMIT; /* truncated while reading */
        done += (unsigned long)n;
    }
    for (;;) {
        unsigned char probe;
        ssize_t n = read(fd, &probe, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return fail_errno(errno, err);
        OPENSSL_cleanse(&probe, sizeof probe);
        return n == 0 ? SIO_OK : SIO_LIMIT; /* grew while reading */
    }
}

static void do_read(void *raw) {
    SioCall *call = raw;
    call->result = read_file(call->fd, call->out, call->length, call->err);
}

int __k_serialization_io_read(int fd, unsigned char *out, unsigned long size, int *err) {
    SioCall call = { .fd = fd, .out = out, .length = size, .err = err };
    run_blocking(do_read, &call);
    return call.result;
}

int __k_serialization_io_close(int fd) {
    return fd >= 0 && close(fd) == 0 ? SIO_OK : SIO_IO;
}

static int write_all(int fd, const unsigned char *data, unsigned long length, int *err) {
    unsigned long done = 0;
    while (done < length) {
        size_t want = length - done > SIO_CHUNK ? SIO_CHUNK : (size_t)(length - done);
        ssize_t n = write(fd, data + done, want);
        if (n < 0) {
            if (errno == EINTR) continue;
            return fail_errno(errno, err);
        }
        if (n == 0) return fail_errno(EIO, err);
        done += (unsigned long)n;
    }
    return SIO_OK;
}

static int sync_fd(int fd, int *err) {
    while (fsync(fd) != 0) {
        if (errno != EINTR) return fail_errno(errno, err);
    }
    return SIO_OK;
}

static int make_temp_name(const char *base, char *out, size_t cap, int *err) {
    unsigned char rnd[8];
    size_t got = 0;
    while (got < sizeof rnd) {
        ssize_t n = getrandom(rnd + got, sizeof rnd - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return fail_errno(errno, err);
        }
        if (n == 0) return fail_errno(EIO, err);
        got += (size_t)n;
    }
    char hex[17];
    for (int i = 0; i < 8; ++i) snprintf(hex + 2 * i, 3, "%02x", rnd[i]);
    int n = snprintf(out, cap, ".%s.tmp.%s", base, hex);
    return n > 0 && (size_t)n < cap ? SIO_OK : SIO_INVALID;
}

/*
 * Atomically replaces path with data: private same-directory temporary file
 * (O_EXCL, 0600), full write, fsync, rename, directory fsync. The temporary file
 * is removed on every failure before the rename.
 */
static int save_file(const char *path, const unsigned char *data,
                     unsigned long length, int *err, int *cleanup_err) {
    if (err) *err = 0;
    if (cleanup_err) *cleanup_err = 0;
    if (!path || (length && !data)) return SIO_INVALID;
    size_t plen = strlen(path);
    if (plen == 0 || plen >= SIO_PATH_MAX) return SIO_INVALID;

    char dir[SIO_PATH_MAX];
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    if (slash == path) {
        strcpy(dir, "/");
    } else if (slash) {
        memcpy(dir, path, (size_t)(slash - path));
        dir[slash - path] = '\0';
    } else {
        strcpy(dir, ".");
    }
    size_t blen = strlen(base);
    if (blen == 0 || !strcmp(base, ".") || !strcmp(base, "..") || blen > SIO_NAME_MAX - 24)
        return SIO_INVALID;

    int dirfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirfd < 0) return fail_errno(errno, err);

    char tmp[SIO_NAME_MAX + 1];
    int status = SIO_IO;
    int fd = -1;
    for (int attempt = 0; attempt < SIO_TEMP_ATTEMPTS; ++attempt) {
        status = make_temp_name(base, tmp, sizeof tmp, err);
        if (status != SIO_OK) {
            close(dirfd);
            return status;
        }
        fd = openat(dirfd, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd >= 0) break;
        if (errno != EEXIST) {
            status = fail_errno(errno, err);
            close(dirfd);
            return status;
        }
        status = fail_errno(EEXIST, err);
    }
    if (fd < 0) {
        close(dirfd);
        return status;
    }

    status = SIO_OK;
    if (fchmod(fd, 0600) != 0) status = fail_errno(errno, err);
    if (status == SIO_OK) status = write_all(fd, data, length, err);
    if (status == SIO_OK) status = sync_fd(fd, err);
    if (close(fd) != 0 && status == SIO_OK) status = fail_errno(errno, err);
    if (status == SIO_OK && renameat(dirfd, tmp, dirfd, base) != 0)
        status = fail_errno(errno, err);
    if (status != SIO_OK) {
        int saved = err ? *err : 0;
        if (unlinkat(dirfd, tmp, 0) != 0 && cleanup_err) *cleanup_err = errno;
        if (err) *err = saved;
        if (close(dirfd) != 0 && cleanup_err && !*cleanup_err) *cleanup_err = errno;
        return status;
    }

    if (sync_fd(dirfd, err) != SIO_OK) {
        int saved = err ? *err : 0;
        close(dirfd);
        if (err) *err = saved;
        return SIO_NOT_DURABLE;
    }
    if (close(dirfd) != 0) {
        if (err) *err = errno;
        return SIO_NOT_DURABLE;
    }
    return SIO_OK;
}

static void do_save(void *raw) {
    SioCall *call = raw;
    call->result = save_file(call->path, call->data, call->length, call->err,
                             call->cleanup_err);
}

int __k_serialization_io_save(const char *path, const unsigned char *data,
                              unsigned long length, int *err, int *cleanup_err) {
    SioCall call = { .path = path, .data = data, .length = length, .err = err,
                     .cleanup_err = cleanup_err };
    run_blocking(do_save, &call);
    return call.result;
}

int __k_serialization_io_save_unsigned(const char *path, const unsigned char *data,
                                       unsigned long length, int *err, int *cleanup_err) {
    return __k_serialization_io_save(path, data, length, err, cleanup_err);
}
