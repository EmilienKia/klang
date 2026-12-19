/*
 * K Language standard library -- OpenSSH key serialization native helper
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Supported: RSA, NIST P-256/P-384/P-521 ECDSA and Ed25519.
 *   - authorized_keys public text lines ("type base64 [comment]")
 *   - RFC 4253 public key blobs
 *   - openssh-key-v1 private files (armored), cleartext ("none") or
 *     protected with bcrypt KDF + aes256-ctr; exactly one key per file.
 *
 * Contract:
 *   - No native prompts: passwords, salts and rounds are explicit inputs.
 *     Passwords are arbitrary bytes (embedded NUL allowed), length > 0.
 *   - All functions return a klang_ssh_status. The caller's OpenSSL error
 *     queue is never altered or evicted (see serialization_error_queue.h; a
 *     non-empty queue is handled on an isolated worker). With an empty queue,
 *     KLANG_SSH_OPENSSL and KLANG_SSH_KEY_REJECTED leave their OpenSSL
 *     diagnostics queued and every other status leaves it empty. In all cases
 *     the last provider error code is available from
 *     klang_ssh_last_openssl_error().
 *   - On failure every output pointer is set to NULL / zero.
 *   - Returned EVP_PKEY* are owned by the caller (EVP_PKEY_free).
 *   - Returned byte buffers are allocated by this library and MUST be
 *     released with klang_ssh_free(buf, len), which cleanses before freeing.
 *     Private-key outputs are secrets.
 *   - Public inputs never yield private material; public outputs never
 *     contain private material. The "pub" output of the private decoder is an
 *     independent public-only key rebuilt from the public blob.
 *   - Inspect functions only read public metadata; they never need a
 *     password, so cost (rounds, salt) can be checked before asking for one.
 *   - Zero fields of klang_ssh_limits (or a NULL pointer) select defaults.
 */
#ifndef KLANG_SERIALIZATION_SSH_H
#define KLANG_SERIALIZATION_SSH_H

#include <stddef.h>
#include <stdint.h>

#include <openssl/evp.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum klang_ssh_status {
    KLANG_SSH_OK = 0,
    KLANG_SSH_INVALID = -1,       /* malformed encoding, lengths or padding */
    KLANG_SSH_UNSUPPORTED = -2,   /* key family, curve, cipher or KDF */
    KLANG_SSH_LIMIT = -3,         /* size, rounds, salt or key-size bound */
    KLANG_SSH_AUTH = -4,          /* wrong password or corrupt encrypted payload */
    KLANG_SSH_NEED_PASSWORD = -5, /* encrypted file, no password supplied */
    KLANG_SSH_MISMATCH = -6,      /* private part does not match public blob */
    KLANG_SSH_OPENSSL = -7,       /* OpenSSL operation failed (queue kept) */
    KLANG_SSH_MEMORY = -8,
    KLANG_SSH_ARGUMENT = -9,      /* invalid caller argument */
    KLANG_SSH_NOT_PRIVATE = -10,  /* key has no private part to export */
    KLANG_SSH_KEY_REJECTED = -11, /* OpenSSL rejected key material (queue kept) */
    KLANG_SSH_KDF = -12,          /* bcrypt_pbkdf failed */
    KLANG_SSH_QUEUE = -13         /* caller error queue could not be isolated; nothing produced */
} klang_ssh_status;

enum { KLANG_SSH_RSA = 1, KLANG_SSH_ECDSA = 2, KLANG_SSH_ED25519 = 3 };
enum { KLANG_SSH_CIPHER_NONE = 0, KLANG_SSH_CIPHER_AES256_CTR = 1 };
enum { KLANG_SSH_KDF_NONE = 0, KLANG_SSH_KDF_BCRYPT = 1 };

typedef struct klang_ssh_limits {
    size_t max_input;          /* default 1 MiB */
    uint32_t max_rounds;       /* default 1024 (accepted KDF rounds) */
    uint32_t max_salt;         /* default 256 */
    size_t max_password;       /* default 4096 */
    uint32_t min_rsa_bits;     /* default 2048 */
    uint32_t max_rsa_bits;     /* default 16384 */
} klang_ssh_limits;

/* Public metadata; fields not applicable are zero. */
typedef struct klang_ssh_info {
    int key_type;              /* KLANG_SSH_RSA / ECDSA / ED25519 */
    unsigned int bits;         /* RSA modulus bits; 256/384/521; 256 for Ed25519 */
    int encrypted;             /* private files only */
    int cipher;                /* KLANG_SSH_CIPHER_* */
    int kdf;                   /* KLANG_SSH_KDF_* */
    uint32_t rounds;           /* bcrypt rounds (0 when not encrypted) */
    uint32_t salt_len;         /* bcrypt salt length (0 when not encrypted) */
} klang_ssh_info;

/* Last OpenSSL error code of the calling thread's latest failed call (0 if none). */
unsigned long klang_ssh_last_openssl_error(void);

/* Releases a buffer returned by this library, cleansing len bytes first. */
void klang_ssh_free(void *buf, size_t len);

/*
 * Parses an authorized_keys-style line: "<type> <base64> [comment]", one key,
 * optional trailing newline. Key options are not supported. The text type must
 * equal the blob type. pkey/info/comment may each be NULL; *comment is
 * allocated (not NUL-terminated), may be NULL with *comment_len == 0.
 */
int klang_ssh_public_parse_text(const uint8_t *in, size_t len,
                                const klang_ssh_limits *limits,
                                EVP_PKEY **pkey, klang_ssh_info *info,
                                uint8_t **comment, size_t *comment_len);

/* Parses an RFC 4253 public key blob (strict canonical encoding). */
int klang_ssh_public_parse_blob(const uint8_t *in, size_t len,
                                const klang_ssh_limits *limits,
                                EVP_PKEY **pkey, klang_ssh_info *info);

/*
 * Encodes the public part of pkey (public or private key) as an RFC 4253
 * blob (text == 0) or as "<type> <base64>[ comment]" without trailing newline
 * (text != 0). The comment must not contain NUL, CR or LF.
 */
int klang_ssh_public_encode(EVP_PKEY *pkey, int text,
                            const uint8_t *comment, size_t comment_len,
                            const klang_ssh_limits *limits,
                            uint8_t **out, size_t *out_len);

/*
 * Reads only public/cost metadata of an armored openssh-key-v1 file (no
 * password needed) and optionally returns the public-only key.
 */
int klang_ssh_private_inspect(const uint8_t *in, size_t len,
                              const klang_ssh_limits *limits,
                              klang_ssh_info *info, EVP_PKEY **pub);

/*
 * Decodes an openssh-key-v1 file. password is only used (and required) when
 * the file is encrypted; it is ignored otherwise. Outputs: priv (private key),
 * pub (independent public-only key), comment (allocated), info. Any of them
 * may be NULL. For encrypted files every failure after the KDF parameters were
 * validated, except OpenSSL/memory/KDF faults, is reported as KLANG_SSH_AUTH
 * (wrong password and corruption are not distinguished).
 */
int klang_ssh_private_decode(const uint8_t *in, size_t len,
                             const uint8_t *password, size_t password_len,
                             const klang_ssh_limits *limits,
                             EVP_PKEY **priv, EVP_PKEY **pub,
                             uint8_t **comment, size_t *comment_len,
                             klang_ssh_info *info);

/*
 * Encodes pkey (must hold the private part) as an armored openssh-key-v1
 * file (70-column base64, trailing newline). password == NULL produces a
 * cleartext file (cipher/kdf "none"); otherwise password_len > 0 and salt
 * (salt_len within [8, max_salt]) and rounds (1..max_rounds) are required and
 * aes256-ctr + bcrypt are used. The check integers are random (RAND_bytes).
 */
int klang_ssh_private_encode(EVP_PKEY *pkey,
                             const uint8_t *comment, size_t comment_len,
                             const uint8_t *password, size_t password_len,
                             const uint8_t *salt, size_t salt_len,
                             uint32_t rounds,
                             const klang_ssh_limits *limits,
                             uint8_t **out, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* KLANG_SERIALIZATION_SSH_H */
