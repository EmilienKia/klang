/*
 * K Language runtime — OS entropy helper (C)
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
 * Central full-read loop for OS-provided random bytes, reusable by every
 * runtime consumer (random sources, UUID generation).
 */

#define _GNU_SOURCE
#include "random_os.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/random.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

#define K_RANDOM_OS_CHUNK ((size_t)(1u << 20))

static ssize_t default_getrandom(void* buf, size_t len, unsigned int flags) {
    return getrandom(buf, len, flags);
}

static int default_open(const char* path, int flags) {
    return open(path, flags);
}

static ssize_t default_read(int fd, void* buf, size_t len) {
    return read(fd, buf, len);
}

static int default_close(int fd) {
    return close(fd);
}

static const k_random_os_ops DEFAULT_OPS = {
    default_getrandom, default_open, default_read, default_close
};

static void wipe(uint8_t* out, size_t len) {
    volatile uint8_t* p = out;
    for (size_t i = 0; i < len; ++i) {
        p[i] = 0;
    }
}

static size_t chunk_of(size_t remaining) {
    return remaining < K_RANDOM_OS_CHUNK ? remaining : K_RANDOM_OS_CHUNK;
}

/* Returns 0, ENOSYS (getrandom unavailable, nothing usable consumed) or errno. */
static int fill_getrandom(const k_random_os_ops* ops, uint8_t* out, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t r = ops->getrandom_fn(out + done, chunk_of(len - done), 0);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return errno != 0 ? errno : EIO;
        }
        if (r == 0) {
            return EIO;
        }
        done += (size_t)r;
    }
    return 0;
}

static int fill_urandom(const k_random_os_ops* ops, uint8_t* out, size_t len) {
    int fd;
    do {
        fd = ops->open_fn("/dev/urandom", O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        return errno != 0 ? errno : EIO;
    }

    int status = 0;
    size_t done = 0;
    while (done < len) {
        ssize_t r = ops->read_fn(fd, out + done, chunk_of(len - done));
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            status = errno != 0 ? errno : EIO;
            break;
        }
        if (r == 0) {
            status = EIO;
            break;
        }
        done += (size_t)r;
    }
    ops->close_fn(fd);
    return status;
}

int __k_random_os_fill_with_ops(const k_random_os_ops* ops, uint8_t* out, uint64_t len) {
    if (len == 0) {
        return 0;
    }
    if (out == NULL || len > (uint64_t)SIZE_MAX) {
        return EINVAL;
    }
    if (ops == NULL) {
        ops = &DEFAULT_OPS;
    }

    int status = fill_getrandom(ops, out, (size_t)len);
    if (status == ENOSYS) {
        status = fill_urandom(ops, out, (size_t)len);
    }
    if (status != 0) {
        wipe(out, (size_t)len);
    }
    return status;
}

int __k_random_os_fill(uint8_t* out, uint64_t len) {
    return __k_random_os_fill_with_ops(&DEFAULT_OPS, out, len);
}
