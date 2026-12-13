/*
 * K Language standard library -- private OpenSSL random backend
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#ifndef K_CRYPTO_SECURE_RANDOM_FFI_H
#define K_CRYPTO_SECURE_RANDOM_FFI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { K_SECURE_RANDOM_OK = 0, K_SECURE_RANDOM_INVALID = -1, K_SECURE_RANDOM_OPERATION = -3 };

/* purpose: 0 = public bytes (RAND_bytes_ex), 1 = private bytes (RAND_priv_bytes_ex). */
int __k_secure_random_fill(unsigned char *out, uint64_t length, int purpose);

/* Test seam: replaces the OpenSSL call (NULL restores it). Returns 1 on success. */
typedef int (*k_secure_random_backend)(unsigned char *out, size_t length, int purpose);
void __k_secure_random_set_backend(k_secure_random_backend backend);
/* Test seam: maximum bytes per backend call (0 restores the default). */
void __k_secure_random_set_chunk(size_t chunk);

#ifdef __cplusplus
}
#endif

#endif
