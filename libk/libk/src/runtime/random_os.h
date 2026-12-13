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
 */

#ifndef K_RUNTIME_RANDOM_OS_H
#define K_RUNTIME_RANDOM_OS_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Injectable system-call table. Production code uses getrandom(2), then
 * /dev/urandom when getrandom is unavailable (ENOSYS). The table exists so
 * tests can inject short reads, EINTR and failures deterministically.
 */
typedef struct k_random_os_ops {
    ssize_t (*getrandom_fn)(void* buf, size_t len, unsigned int flags);
    int (*open_fn)(const char* path, int flags);
    ssize_t (*read_fn)(int fd, void* buf, size_t len);
    int (*close_fn)(int fd);
} k_random_os_ops;

/**
 * Fill exactly `len` bytes with operating-system CSPRNG output.
 *
 * Returns 0 on success, otherwise a positive errno value (EINVAL for a null
 * destination with a nonzero length, EIO for an end-of-file or zero-byte read).
 * On failure the whole requested range is zeroed. A zero length succeeds
 * without invoking any backend. There is no clock, pid or rand() fallback.
 */
int __k_random_os_fill(uint8_t* out, uint64_t len);

/** Same as __k_random_os_fill using a caller-provided system-call table. */
int __k_random_os_fill_with_ops(const k_random_os_ops* ops, uint8_t* out, uint64_t len);

#ifdef __cplusplus
}
#endif

#endif
