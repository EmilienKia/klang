/*
 * K Language standard library -- shared native contract of crypto serialization
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Dispatch contract shared by every native serialization codec (core
 * PEM/DER/PKCS#1/SEC1/raw and the later JWK/JWE, OpenSSH, PKCS#12 codecs).
 *   - Keys cross this API as EVP_PKEY* and are never wrapped natively. K owner
 *     classes are built only by the K core (AsymmetricKeySerialization).
 *   - Variable-size outputs go in a ks_buf, cleansed by ks_buf_free.
 *   - Secrets are borrowed (pointer + length), never retained, never
 *     NUL-terminated by contract; zero length is valid.
 *   - Public ks_* helpers may leave OpenSSL errors queued; entry points bracket
 *     them with ks_err_begin/ks_err_end, which keeps the caller's queue intact
 *     except on KS_FAILURE (provider errors stay queued).
 *   - Native code never calls back into K.
 * Enumerator values are shared with K (serialization.k): append only.
 */
#ifndef LIBK_CRYPTO_SERIALIZATION_FFI_H
#define LIBK_CRYPTO_SERIALIZATION_FFI_H

#include <stddef.h>
#include <stdint.h>

#include <openssl/evp.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    KS_OK = 0,
    KS_UNAVAILABLE = 1,  /* provider lacks the algorithm / encoder */
    KS_INVALID = -1,     /* invalid argument or option combination */
    KS_FAILURE = -2,     /* provider or allocation failure */
    KS_MALFORMED = -3,   /* syntactically invalid input */
    KS_AUTH = -4,        /* wrong credential or corrupt protected payload (one contract) */
    KS_LIMIT = -5,       /* a load policy limit is exceeded */
    KS_MISMATCH = -6,    /* family, curve, role or key-pair mismatch */
    KS_UNSUPPORTED = -7, /* recognized but unsupported content */
    KS_NEEDS_SECRET = -8 /* protected input and no secret supplied */
};

enum {
    KS_ENC_AUTO = 0, KS_ENC_DER = 1, KS_ENC_PEM = 2, KS_ENC_RAW = 3,
    KS_ENC_JSON = 4, KS_ENC_BASE64 = 5, KS_ENC_HEX = 6,
    KS_ENC_SSH_TEXT = 7, KS_ENC_SSH_BINARY = 8
};

enum {
    KS_FMT_AUTO = 0, KS_FMT_SPKI = 1, KS_FMT_PKCS8 = 2, KS_FMT_PKCS1 = 3,
    KS_FMT_SEC1 = 4, KS_FMT_RAW = 5,
    /* Reserved, not implemented by the core. */
    KS_FMT_JWK = 6, KS_FMT_JWK_SET = 7, KS_FMT_OPENSSH_PUBLIC = 8,
    KS_FMT_OPENSSH_PRIVATE = 9, KS_FMT_PKCS12 = 10, KS_FMT_SECRET_RECORD = 11,
    KS_FMT_CONFIGURATION = 12
};

enum {
    KS_PROT_NONE = 0, KS_PROT_PBES2 = 1,
    /* Reserved. */
    KS_PROT_JWE = 2, KS_PROT_OPENSSH = 3, KS_PROT_PKCS12 = 4, KS_PROT_AES_KW = 5,
    KS_PROT_AES_KWP = 6
};

enum { KS_ROLE_NONE = 0, KS_ROLE_PUBLIC = 1, KS_ROLE_PRIVATE = 2 };

/* Same values as the AsymmetricKeyType kinds of asymmetric_ffi.c. */
enum {
    KS_KIND_ANY = 0, KS_KIND_RSA = 1, KS_KIND_EC = 2, KS_KIND_X25519 = 3,
    KS_KIND_X448 = 4, KS_KIND_ED25519 = 5, KS_KIND_ED448 = 6
};

enum { KS_KDF_NONE = 0, KS_KDF_PBKDF2 = 1, KS_KDF_SCRYPT = 2 };
enum {
    KS_PRF_NONE = 0, KS_PRF_SHA1 = 1, KS_PRF_SHA224 = 2, KS_PRF_SHA256 = 3,
    KS_PRF_SHA384 = 4, KS_PRF_SHA512 = 5
};
enum { KS_CIPHER_NONE = 0, KS_CIPHER_AES128_CBC = 1, KS_CIPHER_AES192_CBC = 2,
       KS_CIPHER_AES256_CBC = 3 };

/* Limits array passed from K (unsigned long[KS_LIM_COUNT]); 0 selects the default. */
enum {
    KS_LIM_MAX_INPUT = 0,    /* default 1 MiB */
    KS_LIM_MAX_DECODED = 1,  /* default 1 MiB */
    KS_LIM_MAX_DEPTH = 2,    /* ASN.1 nesting, default 16 */
    KS_LIM_MAX_ENTRIES = 3,  /* archives, default 64 (later phases) */
    KS_LIM_MAX_PASSWORD = 4, /* default 1 MiB */
    KS_LIM_MAX_SALT = 5,     /* default 1 KiB */
    KS_LIM_MAX_MEMORY = 6,   /* default 256 MiB */
    KS_LIM_MAX_CPU = 7,      /* default 20000000 */
    KS_LIM_MIN_RSA_BITS = 8, /* default 2048 */
    KS_LIM_MAX_RSA_BITS = 9, /* default 16384 */
    KS_LIM_FLAGS = 10,
    KS_LIM_COUNT = 11
};
#define KS_LIMF_LEGACY_PRF 1u /* accept PBES2 with HMAC-SHA-1 */

typedef struct {
    uint64_t v[KS_LIM_COUNT];
} ks_limits;

void ks_limits_from_array(ks_limits *lim, const unsigned long *array);

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} ks_buf;

void ks_buf_init(ks_buf *b);
int ks_buf_append(ks_buf *b, const void *data, size_t len); /* 1 on success */
void ks_buf_free(ks_buf *b);                                /* cleanses and frees storage */
void ks_cleanse(void *data, size_t len);
int ks_err_begin(void);
void ks_err_end(int marked, int status);

typedef struct {
    int kdf;             /* KS_KDF_* */
    int prf;             /* KS_PRF_*, PBKDF2 only */
    int cipher;          /* KS_CIPHER_* */
    uint64_t iterations; /* PBKDF2 iterations, or scrypt N */
    uint32_t r, p;       /* scrypt */
    uint32_t salt_len;
    const unsigned char *salt; /* NULL = generate (export) */
    const unsigned char *iv;   /* NULL = generate (export) */
} ks_pbes2;

/* Extension helpers for later codecs: all take EVP_PKEY* and bounded bytes. */
int ks_check_kdf(const ks_pbes2 *params, const ks_limits *lim, size_t password_len);
int ks_pkey_kind(EVP_PKEY *pkey);
int ks_pkey_role(EVP_PKEY *pkey);
/* Canonical name (P-256, P-384, P-521, secp256k1, brainpool*) or "" when not EC. */
int ks_pkey_curve(EVP_PKEY *pkey, char *out, size_t cap);
/* Allowlist (family, curve, RSA size) plus structural validity for the role. */
int ks_pkey_validate(EVP_PKEY *pkey, int role, const ks_limits *lim);
int ks_pkey_public_only(EVP_PKEY *pkey, EVP_PKEY **out);
int ks_pkey_from_raw(int kind, const char *curve, int role, const unsigned char *data,
                     size_t len, EVP_PKEY **out);

int ks_der_check(const unsigned char *data, size_t len, uint64_t max_depth);
int ks_pem_encode(const char *label, const unsigned char *der, size_t len, ks_buf *out);
int ks_pem_decode(const unsigned char *pem, size_t len, uint64_t max_decoded, char *label,
                  size_t label_cap, ks_buf *der);

int ks_pkey_encode(EVP_PKEY *pkey, int role, int encoding, int format, ks_buf *out);
int ks_pkey_decode(const unsigned char *data, size_t len, int role, int encoding, int format,
                   int kind, const char *curve, const ks_limits *lim, EVP_PKEY **out);
int ks_pkcs8_encrypt(const unsigned char *pkcs8_der, size_t len, const ks_pbes2 *params,
                     const unsigned char *password, size_t password_len, ks_buf *out);
/* Fills params; salt and iv point inside epki_der. No cryptographic work. */
int ks_pkcs8_inspect(const unsigned char *epki_der, size_t len, ks_pbes2 *params);
int ks_pkcs8_decrypt(const unsigned char *epki_der, size_t len, const unsigned char *password,
                     size_t password_len, const ks_limits *lim, ks_buf *pkcs8_der);

enum {
    KS_INFO_ENCODING = 0, KS_INFO_FORMAT = 1, KS_INFO_ENCRYPTED = 2, KS_INFO_KDF = 3,
    KS_INFO_PRF = 4, KS_INFO_CIPHER = 5, KS_INFO_ITERATIONS = 6, KS_INFO_R = 7,
    KS_INFO_P = 8, KS_INFO_SALT_LEN = 9, KS_INFO_ROLE = 10, KS_INFO_COUNT = 12
};

/* Entry points called from K. */
size_t __k_ser_buf_size(const ks_buf *b);
void __k_ser_buf_copy(const ks_buf *b, unsigned char *out);
void __k_ser_buf_release(ks_buf *b);
void __k_ser_clear(unsigned char *data, unsigned long length);

int __k_ser_inspect(const unsigned char *data, unsigned long len, int encoding, int format,
                    const unsigned long *limits, unsigned long *info);
EVP_PKEY *__k_ser_load_public(const unsigned char *data, unsigned long len, int encoding,
                              int format, int kind, const unsigned char *curve,
                              const unsigned long *limits, int *status);
EVP_PKEY *__k_ser_load_private(const unsigned char *data, unsigned long len, int encoding,
                               int format, int kind, const unsigned char *curve,
                               const unsigned char *password, unsigned long password_len,
                               const unsigned long *limits, int *status);
/* As __k_ser_load_private with an explicit has_password: an empty password (NULL, 0 or a
 * non-NULL pointer with length 0) is a valid value distinct from an absent one. */
EVP_PKEY *__k_ser_load_private_ex(const unsigned char *data, unsigned long len, int encoding,
                                  int format, int kind, const unsigned char *curve,
                                  const unsigned char *password, unsigned long password_len,
                                  int has_password, const unsigned long *limits, int *status);

/* Traditional PEM encryption (Proc-Type/DEK-Info, MD5 EVP_BytesToKey, AES-CBC) for RSA
 * (PKCS#1) and EC (SEC1) keys. Opt-in only: the generic loaders keep rejecting it.
 * Cipher IDs are KS_CIPHER_AES*_CBC; the IV is the only random input (salt = IV[0..8]).
 * __k_ser_legacy_inspect fills the same info array (ENCRYPTED, CIPHER, FORMAT, ROLE). */
int __k_ser_legacy_inspect(const unsigned char *data, unsigned long len,
                           const unsigned long *limits, unsigned long *info);
EVP_PKEY *__k_ser_legacy_load_private(const unsigned char *data, unsigned long len, int kind,
                                      const unsigned char *password, unsigned long password_len,
                                      int has_password, const unsigned long *limits, int *status);
int __k_ser_legacy_check_export(EVP_PKEY *pkey, int cipher, const unsigned long *limits);
ks_buf *__k_ser_legacy_export_private(EVP_PKEY *pkey, int cipher, const unsigned char *password,
                                      unsigned long password_len, const unsigned char *iv,
                                      const unsigned long *limits, int *status);

EVP_PKEY *__k_ser_public_of(EVP_PKEY *pkey, int *status);
int __k_ser_kind(EVP_PKEY *pkey);
int __k_ser_role(EVP_PKEY *pkey);

/* Validates an export combination (role, format, encoding, protection, parameters,
 * limits) before any secret is resolved. params as for __k_ser_export_private. */
int __k_ser_check_export(EVP_PKEY *pkey, int role, int encoding, int format, int protection,
                         const unsigned long *params, const unsigned long *limits);

/* params (PBES2): unsigned long[7] = kdf, prf, cipher, iterations_or_N, r, p, salt_len. */
ks_buf *__k_ser_export_public(EVP_PKEY *pkey, int encoding, int format, int *status);
ks_buf *__k_ser_export_private(EVP_PKEY *pkey, int encoding, int format, int protection,
                               const unsigned long *params, const unsigned char *password,
                               unsigned long password_len, const unsigned char *salt,
                               const unsigned char *iv, const unsigned long *limits,
                               int *status);

#ifdef __cplusplus
}
#endif

#endif
