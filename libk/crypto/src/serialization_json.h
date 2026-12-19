/*
 * K Language standard library -- private native JSON/JOSE serialization core
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Independent of the K runtime: every function is a plain C ABI over OpenSSL 3
 * EVP keys or raw bytes. Rules shared by all entry points:
 *  - Output buffers (k_ser_buffer) are zeroed on entry, allocated on success
 *    only, and released (with wiping) by k_ser_buffer_free().
 *  - Caller OpenSSL error-queue entries are preserved; entries added by a
 *    call are removed before it returns.
 *  - Inputs are never modified. Sensitive temporaries are wiped.
 *  - Limits are checked before any expensive work (KDF, key checks).
 *  - A NULL limits pointer means k_ser_limits_default().
 *  - Duplicate JSON members, unknown members and trailing data are rejected.
 */
#ifndef K_CRYPTO_SERIALIZATION_JSON_H
#define K_CRYPTO_SERIALIZATION_JSON_H

#include <stddef.h>
#include <stdint.h>

#include <openssl/evp.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    K_SER_OK = 0,
    K_SER_INVALID = -1,     /* malformed or inconsistent input / arguments */
    K_SER_UNSUPPORTED = -2, /* well-formed but outside the supported profile */
    K_SER_OPERATION = -3,   /* provider / internal failure */
    K_SER_AUTH = -4,        /* wrong key/password or tampered data (one status) */
    K_SER_LIMIT = -5,       /* bound exceeded (size, depth, cost, count) */
    K_SER_NOMEM = -6
};

typedef struct k_ser_buffer {
    unsigned char *data; /* NULL when size == 0 */
    size_t size;
} k_ser_buffer;

void k_ser_buffer_free(k_ser_buffer *buffer); /* wipes, frees and zeroes; NULL-safe */

typedef struct k_ser_limits {
    size_t max_input;       /* any JSON/JWE input text, default 1 MiB */
    size_t max_plaintext;   /* JWE payload / wrapped key data, default 1 MiB */
    size_t max_depth;       /* JSON nesting, default 8 */
    size_t max_members;     /* total JSON object members, default 4096 */
    size_t max_entries;     /* JWK Set keys, default 64 */
    size_t max_secret;      /* oct key / secret record material bytes, default 4096 */
    size_t max_password;    /* PBES2 password bytes, default 1024 */
    uint32_t min_rsa_bits;  /* default 2048 */
    uint32_t max_rsa_bits;  /* default 16384 */
    uint32_t min_p2c;       /* PBES2 iteration count, default 1000 */
    uint32_t max_p2c;       /* default 1000000 */
    uint32_t min_p2s;       /* PBES2 salt input bytes, default 8 */
    uint32_t max_p2s;       /* default 64 */
} k_ser_limits;

void k_ser_limits_default(k_ser_limits *limits);
const char *k_ser_status_name(int status);

/* ---- JWK (RFC 7517/7518/8037/8812) ---------------------------------------- */

enum { K_JWK_KTY_RSA = 1, K_JWK_KTY_EC = 2, K_JWK_KTY_OKP = 3, K_JWK_KTY_OCT = 4 };

/* RSA (2 primes), EC P-256/P-384/P-521/secp256k1, OKP Ed25519/Ed448/X25519/X448.
 * include_private != 0 requires a private key. kid may be NULL (printable ASCII,
 * at most 256 bytes). */
int k_jwk_export_pkey(EVP_PKEY *key, int include_private, const char *kid, k_ser_buffer *out);
int k_jwk_export_oct(const unsigned char *key, size_t key_len, const char *kid, k_ser_buffer *out);

/* Validates the key (public/pairwise check). *has_private reports the role. */
int k_jwk_import_pkey(const unsigned char *json, size_t len, const k_ser_limits *limits,
                      EVP_PKEY **out, int *has_private);
int k_jwk_import_oct(const unsigned char *json, size_t len, const k_ser_limits *limits,
                     k_ser_buffer *out);
/* Reports the key type (K_JWK_KTY_*) and optional kid (kid may be NULL). */
int k_jwk_peek(const unsigned char *json, size_t len, const k_ser_limits *limits, int *kty,
               k_ser_buffer *kid);

/* JWK Set {"keys":[...]}: items are complete JWK documents. */
int k_jwks_build(const k_ser_buffer *items, size_t count, const k_ser_limits *limits,
                 k_ser_buffer *out);
/* Returns the canonical text of item `index`; *count (optional) receives the key count. */
int k_jwks_get(const unsigned char *json, size_t len, const k_ser_limits *limits, size_t index,
               size_t *count, k_ser_buffer *item);

/* Owned multi-key view of a JWK Set. Import: every entry is validated; an EVP_PKEY
 * (RSA/EC/OKP, owned) or, for kty "oct", secret bytes in `oct` (owned); `kid` is
 * NUL-terminated text or empty. Export: the same struct is only borrowed; an entry
 * with `key` != NULL is an asymmetric key, otherwise `oct` must be non-empty.
 * Free imported arrays with k_jwks_entries_free() (wipes secrets). An empty set
 * yields *entries == NULL and *count == 0. */
typedef struct k_jwks_entry {
    int kty;         /* K_JWK_KTY_*, set on import, ignored on export */
    int has_private; /* set on import, ignored on export */
    EVP_PKEY *key;
    k_ser_buffer oct;
    k_ser_buffer kid;
} k_jwks_entry;

int k_jwks_import(const unsigned char *json, size_t len, const k_ser_limits *limits,
                  k_jwks_entry **entries, size_t *count);
void k_jwks_entries_free(k_jwks_entry *entries, size_t count);
int k_jwks_export(const k_jwks_entry *entries, size_t count, int include_private,
                  const k_ser_limits *limits, k_ser_buffer *out);

/* ---- Library records (secret material / configuration) ------------------- */

/* kind: "symmetric-key", "hmac-key" or "hkdf-prk". parameters_json: JSON object text
 * or NULL for {}. */
int k_secret_record_encode(const char *kind, const char *parameters_json,
                           const unsigned char *material, size_t material_len,
                           const k_ser_limits *limits, k_ser_buffer *out);
/* Outputs are NUL-terminated texts (size excludes the NUL) and raw material. Each
 * output pointer may be NULL to skip it. */
int k_secret_record_decode(const unsigned char *json, size_t len, const k_ser_limits *limits,
                           k_ser_buffer *kind, k_ser_buffer *parameters_json,
                           k_ser_buffer *material);

/* kind: "hkdf", "password-kdf" or "symmetric-cipher". Parameters must not carry
 * secret-looking members (material/key/password/secret/k). */
int k_config_record_encode(const char *kind, const char *parameters_json,
                           const k_ser_limits *limits, k_ser_buffer *out);
int k_config_record_decode(const unsigned char *json, size_t len, const k_ser_limits *limits,
                           k_ser_buffer *kind, k_ser_buffer *parameters_json);

/* ---- AES key wrap (RFC 3394 / RFC 5649); KEK 16, 24 or 32 bytes ---------- */

/* KW: input multiple of 8, >= 16. KWP: any length >= 1. Unwrap integrity failure is
 * K_SER_AUTH. */
int k_aes_kw_wrap(const k_ser_limits *limits, const unsigned char *kek, size_t kek_len,
                  const unsigned char *in, size_t in_len, int padded, k_ser_buffer *out);
int k_aes_kw_unwrap(const k_ser_limits *limits, const unsigned char *kek, size_t kek_len,
                    const unsigned char *in, size_t in_len, int padded, k_ser_buffer *out);

/* ---- JWE (RFC 7516), single recipient, enc = A256GCM only ----------------- */

enum {
    K_JWE_ALG_DIR = 1,               /* key = 32-byte CEK */
    K_JWE_ALG_A256KW = 2,            /* key = 32-byte KEK */
    K_JWE_ALG_PBES2_HS512_A256KW = 3 /* key = password bytes (any length <= max_password) */
};

typedef struct k_jwe_encrypt_params {
    int alg;
    int flattened;           /* 0 = compact, 1 = flattened JSON */
    const char *kid;         /* optional, protected header */
    const char *cty;         /* optional, protected header */
    const char *typ;         /* optional, protected header */
    uint32_t p2c;            /* PBES2 only: required, within limits */
    const unsigned char *p2s; /* PBES2 only: optional salt input (NULL = 16 random bytes) */
    size_t p2s_len;
    const unsigned char *iv; /* optional 12-byte nonce (expert; caller guarantees uniqueness) */
    size_t iv_len;
    const unsigned char *cek; /* optional 32-byte CEK for A256KW/PBES2 (expert) */
    size_t cek_len;
} k_jwe_encrypt_params;

int k_jwe_encrypt(const k_jwe_encrypt_params *params, const unsigned char *key, size_t key_len,
                  const unsigned char *plaintext, size_t plaintext_len,
                  const k_ser_limits *limits, k_ser_buffer *out);

/* Public protected-header metadata, validated without any key, KDF or callback:
 * algorithm, enc, p2c/p2s bounds and all input sizes are checked first, so callers
 * can request a password only for a JWE that passed k_jwe_inspect(). */
typedef struct k_jwe_info {
    int alg;
    int flattened;
    uint32_t p2c;
    size_t p2s_len;
    k_ser_buffer kid; /* NUL-terminated text or empty */
    k_ser_buffer cty;
    k_ser_buffer typ;
} k_jwe_info;

void k_jwe_info_free(k_jwe_info *info);
int k_jwe_inspect(const unsigned char *jwe, size_t len, const k_ser_limits *limits,
                  k_jwe_info *info);
/* expected_alg != 0 rejects any other algorithm (no downgrade). Plaintext is only
 * released after authentication. info may be NULL. */
int k_jwe_decrypt(const unsigned char *jwe, size_t len, const k_ser_limits *limits,
                  int expected_alg, const unsigned char *key, size_t key_len,
                  k_ser_buffer *plaintext, k_jwe_info *info);

#ifdef __cplusplus
}
#endif

#endif
