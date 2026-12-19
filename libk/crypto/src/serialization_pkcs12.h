/*
 * K Language standard library -- native PKCS#12 (PFX) private-key archive codec
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Contract (extends serialization_ffi.h, same KS_* status codes and KS_LIM_* limits):
 *   - Scope: key-only archives holding existing private keys (EVP_PKEY*) with the
 *     friendlyName and localKeyId bag attributes. Certificates, CRLs, secret bags and
 *     unknown bags are rejected (KS_UNSUPPORTED), never discarded. Other bag
 *     attributes are ignored. Indefinite-length BER is rejected (KS_MALFORMED).
 *   - Export: every private key goes in a pkcs8ShroudedKeyBag using PBES2 with
 *     PBKDF2-HMAC-SHA256 and AES-256-CBC; the integrity MAC is HMAC-SHA256 through
 *     the PKCS#12 KDF. The encryption and MAC credentials are independent.
 *   - Load is two-step so K can resolve credentials lazily:
 *       1. ks_p12_inspect(): bounded preflight of limits, ASN.1 shape, KDF costs and
 *          algorithms. It uses no secret and reports which credentials are needed.
 *       2. ks_p12_load(): verifies the MAC first, then decrypts and publishes the
 *          archive. Nothing is published unless the whole archive is accepted.
 *   - Credentials are borrowed (pointer + length + presence), never retained and never
 *     NUL-terminated by contract. They must be strict UTF-8 without NUL (KS_INVALID);
 *     empty is valid. Absent but required: KS_NEEDS_SECRET. Wrong credential or corrupt
 *     protected payload: one masked KS_AUTH (no diagnostic is queued).
 *   - Empty vs absent: `present == 0` is a missing credential (KS_NEEDS_SECRET) and is
 *     never turned into an empty one. An empty present credential is exported as ""
 *     (PKCS#12 KDF input 00 00); on load it is tried as "" then as NULL (zero-length
 *     KDF input), because archives from other writers use either, as OpenSSL's own
 *     PKCS12_parse does. Non-empty credentials have a single interpretation.
 *   - The caller's OpenSSL error queue is preserved except on KS_FAILURE: a non-empty
 *     queue is isolated by running the operation on the shared
 *     serialization_error_queue worker (an empty queue runs inline and is left clean);
 *     if that scheduler fails, outputs are discarded and KS_FAILURE is returned.
 *     Links need pthread and serialization_error_queue.c.
 *   - Limits: unsigned long[KS_LIM_COUNT] (NULL or 0 entries select defaults). Used:
 *     MAX_INPUT, MAX_DECODED (total protected payload), MAX_DEPTH, MAX_ENTRIES (keys,
 *     safes), MAX_PASSWORD, MAX_SALT, MAX_MEMORY (estimated parse footprint),
 *     MAX_CPU (summed KDF iterations of MAC and all encrypted payloads), RSA bounds,
 *     FLAGS (KS_LIMF_LEGACY_PRF also admits PBES2 HMAC-SHA-1 and the PKCS#12
 *     SHA1/3DES PBE of older OpenSSL archives).
 *   - A MAC-less archive is rejected (KS_UNSUPPORTED).
 *   - Native code never calls back into K. All plaintext and scratch secrets are
 *     cleansed. This module needs OpenSSL and serialization_error_queue.c only, no
 *     other serialization_ffi.c symbol.
 */
#ifndef LIBK_CRYPTO_SERIALIZATION_PKCS12_H
#define LIBK_CRYPTO_SERIALIZATION_PKCS12_H

#include <stddef.h>
#include <stdint.h>

#include <openssl/evp.h>

#include "serialization_ffi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const unsigned char *data; /* may be NULL when len == 0 */
    size_t len;
    int present;               /* 0 = credential not supplied */
} ks_p12_secret;

/* Metadata gathered without any secret. Encrypted safes are only described by their
 * envelope; the bags they contain are inspected by ks_p12_load(). */
typedef struct {
    int mac_present;
    int mac_digest;                  /* KS_PRF_* of the MAC digest */
    uint64_t mac_iterations;
    uint32_t mac_salt_len;
    int needs_mac_secret;            /* always 1 for an accepted archive */
    int needs_encryption_secret;     /* some payload is encrypted */
    uint32_t safe_count;
    uint32_t encrypted_safe_count;   /* PKCS#7 encryptedData contents */
    uint32_t shrouded_key_count;     /* visible pkcs8ShroudedKeyBag */
    uint32_t plain_key_count;        /* visible keyBag (unprotected) */
    int kdf;                         /* KS_KDF_* of the first protected payload, or NONE */
    int prf;                         /* KS_PRF_* of that payload, PBKDF2 only */
    int cipher;                      /* KS_CIPHER_* of that payload, or NONE (legacy PBE) */
    int legacy_pbe;                  /* PKCS#12 SHA1/3DES PBE seen */
    uint64_t max_iterations;         /* largest protected-payload iteration count */
    uint64_t total_iterations;       /* MAC + visible protected payloads */
} ks_p12_info;

typedef struct ks_p12_archive ks_p12_archive; /* opaque, owned */

typedef struct {
    EVP_PKEY *key;                     /* borrowed, must hold a private key */
    const char *friendly_name;         /* NUL-terminated strict UTF-8, or NULL */
    const unsigned char *local_id;     /* or NULL */
    size_t local_id_len;               /* 1..1024 when local_id != NULL */
} ks_p12_entry;

typedef struct {
    uint64_t enc_iterations;           /* PBKDF2 iterations, 0 = 600000 */
    uint64_t mac_iterations;           /* PKCS#12 KDF iterations, 0 = 600000 */
} ks_p12_export_params;

typedef struct {
    unsigned char *data;
    size_t len;
} ks_p12_bytes;

/* Bounded preflight; no secret involved. Returns a KS_* status. */
int ks_p12_inspect(const unsigned char *data, size_t len, const unsigned long *limits,
                   ks_p12_info *info);

/* Verifies, decrypts and publishes. On KS_OK *out is a new archive (release with
 * ks_p12_archive_free); otherwise *out is NULL. */
int ks_p12_load(const unsigned char *data, size_t len, const ks_p12_secret *encryption,
                const ks_p12_secret *mac, const unsigned long *limits, ks_p12_archive **out);

size_t ks_p12_archive_count(const ks_p12_archive *archive);
/* New reference; the caller releases it with EVP_PKEY_free. NULL if out of range. */
EVP_PKEY *ks_p12_archive_key(const ks_p12_archive *archive, size_t index);
/* Borrowed from the archive; NULL when the attribute is absent. */
const char *ks_p12_archive_friendly_name(const ks_p12_archive *archive, size_t index);
const unsigned char *ks_p12_archive_local_id(const ks_p12_archive *archive, size_t index,
                                             size_t *len);
void ks_p12_archive_free(ks_p12_archive *archive); /* cleanses and frees; NULL-safe */

/* Serializes the entries (1..MAX_ENTRIES) into a key-only PFX. params may be NULL. */
int ks_p12_export(const ks_p12_entry *entries, size_t count,
                  const ks_p12_export_params *params, const ks_p12_secret *encryption,
                  const ks_p12_secret *mac, const unsigned long *limits, ks_p12_bytes *out);

void ks_p12_bytes_free(ks_p12_bytes *bytes); /* cleanses and frees; NULL-safe */

#ifdef __cplusplus
}
#endif

#endif
