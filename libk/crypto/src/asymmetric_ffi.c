/*
 * K Language standard library -- private provider-aware asymmetric capability probes
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#include <stdlib.h>
#include <string.h>

#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/params.h>

enum { AK_RSA = 1, AK_EC = 2, AK_X25519 = 3, AK_X448 = 4, AK_ED25519 = 5, AK_ED448 = 6 };
enum { AKP_INTEGER = 1, AKP_UNSIGNED_INTEGER = 2, AKP_UTF8 = 3, AKP_OCTETS = 4 };
#define AK_GETTABLE 1u
#define AK_SETTABLE 2u
#define AK_SENSITIVE 4u

/* Secret key components: sensitive, and never readable through the generic accessors. */
static int ak_secret_param(const char *name) {
    return strcmp(name, "priv") == 0 || strcmp(name, "d") == 0 ||
           strncmp(name, "rsa-factor", 10) == 0 || strncmp(name, "rsa-exponent", 12) == 0 ||
           strncmp(name, "rsa-coefficient", 15) == 0;
}

static const struct {
    int kind;
    const char *name;
} ak_key_types[] = {
    {AK_RSA, "RSA"},       {AK_EC, "EC"},         {AK_X25519, "X25519"},
    {AK_X448, "X448"},     {AK_ED25519, "ED25519"}, {AK_ED448, "ED448"},
};

static const char *const ak_curves[] = {
    "P-256", "P-384", "P-521", "secp256k1", "brainpoolP256r1", "brainpoolP384r1",
    "brainpoolP512r1",
};

#define AK_KEY_TYPE_COUNT (sizeof(ak_key_types) / sizeof(ak_key_types[0]))
#define AK_CURVE_COUNT (sizeof(ak_curves) / sizeof(ak_curves[0]))

typedef struct {
    int kind;
    int type;
    unsigned int flags;
    char *name;
} ak_param;

typedef struct {
    unsigned int type_count;
    int types[AK_KEY_TYPE_COUNT];
    size_t param_count;
    size_t param_capacity;
    ak_param *params;
    unsigned int curve_count;
    char *curves[AK_CURVE_COUNT];
} ak_caps;

static char *ak_strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *copy = malloc(n);
    if (copy) memcpy(copy, s, n);
    return copy;
}

static void ak_free(ak_caps *c) {
    size_t i;
    unsigned int j;
    if (!c) return;
    for (i = 0; i < c->param_count; ++i) free(c->params[i].name);
    free(c->params);
    for (j = 0; j < c->curve_count; ++j) free(c->curves[j]);
    free(c);
}

void __k_cap_asym_free(void *handle) { ak_free(handle); }

/* Maps OSSL_PARAM data types to K categories; 0 marks unsupported types such as REAL. */
static int ak_param_type(unsigned int data_type) {
    switch (data_type) {
    case OSSL_PARAM_INTEGER: return AKP_INTEGER;
    case OSSL_PARAM_UNSIGNED_INTEGER: return AKP_UNSIGNED_INTEGER;
    case OSSL_PARAM_UTF8_STRING:
    case OSSL_PARAM_UTF8_PTR: return AKP_UTF8;
    case OSSL_PARAM_OCTET_STRING:
    case OSSL_PARAM_OCTET_PTR: return AKP_OCTETS;
    default: return 0;
    }
}

/* Returns 0 only on allocation failure. Duplicate names merge their flags. */
static int ak_add_param(ak_caps *c, int kind, const char *name, int type, unsigned int flag) {
    size_t i;
    size_t capacity;
    ak_param *grown;
    ak_param *p;

    for (i = 0; i < c->param_count; ++i) {
        if (c->params[i].kind == kind && strcmp(c->params[i].name, name) == 0) {
            c->params[i].flags |= flag;
            return 1;
        }
    }
    if (c->param_count == c->param_capacity) {
        capacity = c->param_capacity ? c->param_capacity * 2 : 16;
        grown = realloc(c->params, capacity * sizeof(*grown));
        if (!grown) return 0;
        c->params = grown;
        c->param_capacity = capacity;
    }
    p = &c->params[c->param_count];
    p->kind = kind;
    p->type = type;
    p->flags = flag | (ak_secret_param(name) ? AK_SENSITIVE : 0u);
    p->name = ak_strdup(name);
    if (!p->name) return 0;
    ++c->param_count;
    return 1;
}

static int ak_collect(ak_caps *c, int kind, const OSSL_PARAM *params, unsigned int flag) {
    const OSSL_PARAM *p;
    int type;
    if (!params) return 1;
    for (p = params; p->key != NULL; ++p) {
        type = ak_param_type(p->data_type);
        if (type == 0) continue;
        if (!ak_add_param(c, kind, p->key, type, flag)) return 0;
    }
    return 1;
}

/* Unavailable key types are skipped; only allocation failures return 0. */
static int ak_probe_key_type(ak_caps *c, int kind, const char *name) {
    EVP_KEYMGMT *keymgmt = EVP_KEYMGMT_fetch(NULL, name, NULL);
    int ok;
    if (!keymgmt) return 1;
    c->types[c->type_count++] = kind;
    ok = ak_collect(c, kind, EVP_KEYMGMT_gettable_params(keymgmt), AK_GETTABLE) &&
         ak_collect(c, kind, EVP_KEYMGMT_settable_params(keymgmt), AK_SETTABLE);
    EVP_KEYMGMT_free(keymgmt);
    return ok;
}

/* Curve witness: EC paramgen initialization and group selection, without any generation. */
static int ak_probe_curve(ak_caps *c, const char *name) {
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(NULL, "EC", NULL);
    int ok = 1;
    if (!ctx) return 1;
    if (EVP_PKEY_paramgen_init(ctx) == 1 && EVP_PKEY_CTX_set_group_name(ctx, name) == 1) {
        c->curves[c->curve_count] = ak_strdup(name);
        if (c->curves[c->curve_count])
            ++c->curve_count;
        else
            ok = 0;
    }
    EVP_PKEY_CTX_free(ctx);
    return ok;
}

void *__k_cap_asym_new(int *status) {
    ak_caps *c;
    size_t i;
    int marked;
    if (!status) return NULL;
    *status = -1;
    c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    marked = ERR_set_mark();
    for (i = 0; i < AK_KEY_TYPE_COUNT; ++i) {
        if (!ak_probe_key_type(c, ak_key_types[i].kind, ak_key_types[i].name)) goto fail;
    }
    for (i = 0; i < AK_CURVE_COUNT; ++i) {
        if (!ak_probe_curve(c, ak_curves[i])) goto fail;
    }
    if (marked) ERR_pop_to_mark();
    *status = 0;
    return c;
fail:
    if (marked) ERR_pop_to_mark();
    ak_free(c);
    return NULL;
}

unsigned int __k_cap_asym_type_count(const ak_caps *c) { return c->type_count; }
int __k_cap_asym_type_kind(const ak_caps *c, unsigned int i) { return c->types[i]; }

unsigned int __k_cap_asym_param_count(const ak_caps *c) { return (unsigned int)c->param_count; }
int __k_cap_asym_param_kind(const ak_caps *c, unsigned int i) { return c->params[i].kind; }
int __k_cap_asym_param_type(const ak_caps *c, unsigned int i) { return c->params[i].type; }
unsigned int __k_cap_asym_param_flags(const ak_caps *c, unsigned int i) {
    return c->params[i].flags;
}
unsigned int __k_cap_asym_param_name_size(const ak_caps *c, unsigned int i) {
    return (unsigned int)strlen(c->params[i].name);
}
void __k_cap_asym_param_name_copy(const ak_caps *c, unsigned int i, unsigned char *out) {
    memcpy(out, c->params[i].name, strlen(c->params[i].name) + 1);
}

unsigned int __k_cap_asym_curve_count(const ak_caps *c) { return c->curve_count; }
unsigned int __k_cap_asym_curve_size(const ak_caps *c, unsigned int i) {
    return (unsigned int)strlen(c->curves[i]);
}
void __k_cap_asym_curve_copy(const ak_caps *c, unsigned int i, unsigned char *out) {
    memcpy(out, c->curves[i], strlen(c->curves[i]) + 1);
}

/*
 * Owned asymmetric key handles (EVP_PKEY) and keypair generation.
 *
 * Generation relies on the provider's secure randomness only. A failed
 * operation leaves the provider errors on the caller's OpenSSL error queue;
 * on success or when a key type is merely unavailable, the queue is restored.
 */
#include <stdint.h>

#include <openssl/bn.h>
#include <openssl/rsa.h>

enum { AKS_OK = 0, AKS_UNAVAILABLE = 1, AKS_INVALID = -1, AKS_FAILURE = -2 };

#define AK_RSA_MIN_BITS 2048u
#define AK_RSA_MAX_BITS 16384u

static int ak_curve_allowed(const char *name) {
    size_t i;
    for (i = 0; i < AK_CURVE_COUNT; ++i) {
        if (strcmp(name, ak_curves[i]) == 0) return 1;
    }
    return 0;
}

static const char *ak_provider_name(int kind) {
    switch (kind) {
    case AK_RSA: return "RSA";
    case AK_EC: return "EC";
    case AK_X25519: return "X25519";
    case AK_X448: return "X448";
    case AK_ED25519: return "ED25519";
    case AK_ED448: return "ED448";
    default: return NULL;
    }
}

static void ak_end(int marked, int keep_errors) {
    if (!marked) return;
    if (keep_errors)
        ERR_clear_last_mark();
    else
        ERR_pop_to_mark();
}

/* Releases a key handle created by this bridge. */
void __k_asym_free(EVP_PKEY *pkey) { EVP_PKEY_free(pkey); }

/* Returns another owner of the same key, or NULL on failure. */
EVP_PKEY *__k_asym_share(EVP_PKEY *pkey) {
    if (!pkey || EVP_PKEY_up_ref(pkey) != 1) return NULL;
    return pkey;
}

/* The last provider error code of the calling thread; the queue is left untouched. */
unsigned long __k_asym_last_error(void) { return ERR_peek_last_error(); }

/*
 * Generates a keypair. bits is used by RSA only; curve (NUL-terminated) by EC only.
 * Status: 0 success, 1 provider cannot serve the key type, -1 unsupported or
 * invalid combination (nothing is attempted), -2 provider failure.
 */
EVP_PKEY *__k_asym_generate(int kind, unsigned int bits, const unsigned char *curve, int *status) {
    const char *name = ak_provider_name(kind);
    EVP_PKEY_CTX *ctx = NULL;
    EVP_PKEY *pkey = NULL;
    int marked;

    if (!status) return NULL;
    *status = AKS_INVALID;
    if (!name) return NULL;
    if (kind == AK_RSA && (bits < AK_RSA_MIN_BITS || bits > AK_RSA_MAX_BITS || bits % 8u != 0))
        return NULL;
    if (kind == AK_EC && (!curve || !ak_curve_allowed((const char *)curve))) return NULL;

    marked = ERR_set_mark();
    ctx = EVP_PKEY_CTX_new_from_name(NULL, name, NULL);
    if (!ctx) {
        *status = AKS_UNAVAILABLE;
        ak_end(marked, 0);
        return NULL;
    }
    *status = AKS_FAILURE;
    if (EVP_PKEY_keygen_init(ctx) != 1) goto fail;
    if (kind == AK_RSA && EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, (int)bits) <= 0) goto fail;
    if (kind == AK_EC && EVP_PKEY_CTX_set_group_name(ctx, (const char *)curve) != 1) {
        /* An advertised curve this provider does not serve is unavailable, not a failure. */
        EVP_PKEY_CTX_free(ctx);
        ak_end(marked, 0);
        *status = AKS_UNAVAILABLE;
        return NULL;
    }
    if (EVP_PKEY_generate(ctx, &pkey) != 1 || !pkey) {
        pkey = NULL;
        goto fail;
    }
    EVP_PKEY_CTX_free(ctx);
    ak_end(marked, 0);
    *status = AKS_OK;
    return pkey;
fail:
    EVP_PKEY_CTX_free(ctx);
    ak_end(marked, 1);
    return NULL;
}

/*
 * Creates a public-only key from the public components of pkey through the
 * provider export/import path. When the provider does not permit export, returns
 * NULL with status 1; the private handle is never reused as a public one.
 * Status -2 reports a provider failure.
 */
EVP_PKEY *__k_asym_public_new(EVP_PKEY *pkey, int *status) {
    OSSL_PARAM *params = NULL;
    EVP_PKEY_CTX *ctx = NULL;
    EVP_PKEY *pub = NULL;
    int marked;

    if (!status) return NULL;
    *status = AKS_FAILURE;
    if (!pkey) return NULL;
    marked = ERR_set_mark();
    if (EVP_PKEY_todata(pkey, EVP_PKEY_PUBLIC_KEY, &params) != 1) {
        ak_end(marked, 0);
        *status = AKS_UNAVAILABLE;
        return NULL;
    }
    ctx = EVP_PKEY_CTX_new_from_pkey(NULL, pkey, NULL);
    if (!ctx || EVP_PKEY_fromdata_init(ctx) != 1 ||
        EVP_PKEY_fromdata(ctx, &pub, EVP_PKEY_PUBLIC_KEY, params) != 1 || !pub) {
        pub = NULL;
        EVP_PKEY_CTX_free(ctx);
        OSSL_PARAM_free(params);
        ak_end(marked, 1);
        return NULL;
    }
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    ak_end(marked, 0);
    *status = AKS_OK;
    return pub;
}

/* Returns the AKP_* type of a gettable, non-secret parameter, or 0 when absent. */
static int ak_find_param(EVP_PKEY *pkey, const char *name) {
    const OSSL_PARAM *p;
    if (!pkey || !name || ak_secret_param(name)) return 0;
    p = EVP_PKEY_gettable_params(pkey);
    if (!p) return 0;
    for (; p->key != NULL; ++p) {
        if (strcmp(p->key, name) == 0) return ak_param_type(p->data_type);
    }
    return 0;
}

/*
 * Byte size of a parameter value of the given AKP_* type (UTF-8 sizes exclude
 * the terminator). Returns -1 when absent, secret or of another type, -2 on failure.
 */
int64_t __k_asym_param_size(EVP_PKEY *pkey, const unsigned char *name, int type) {
    const char *key = (const char *)name;
    size_t len = 0;
    BIGNUM *bn = NULL;
    int marked, found;

    marked = ERR_set_mark();
    found = ak_find_param(pkey, key);
    if (found == 0 || found != type || type == AKP_INTEGER) {
        ak_end(marked, 0);
        return -1;
    }
    if (type == AKP_UNSIGNED_INTEGER) {
        if (EVP_PKEY_get_bn_param(pkey, key, &bn) != 1 || !bn) {
            ak_end(marked, 1);
            return -2;
        }
        len = (size_t)BN_num_bytes(bn);
        BN_clear_free(bn);
    } else if (type == AKP_UTF8) {
        if (EVP_PKEY_get_utf8_string_param(pkey, key, NULL, 0, &len) != 1) {
            ak_end(marked, 1);
            return -2;
        }
    } else {
        if (EVP_PKEY_get_octet_string_param(pkey, key, NULL, 0, &len) != 1) {
            ak_end(marked, 1);
            return -2;
        }
    }
    ak_end(marked, 0);
    return (int64_t)len;
}

/* Copies a value sized by __k_asym_param_size; UTF-8 output is NUL-terminated (size + 1). */
int __k_asym_param_copy(EVP_PKEY *pkey, const unsigned char *name, int type, unsigned char *out,
                        unsigned int size) {
    const char *key = (const char *)name;
    size_t written = 0;
    BIGNUM *bn = NULL;
    int marked, ok = 0;

    marked = ERR_set_mark();
    if (ak_find_param(pkey, key) != type) {
        ak_end(marked, 0);
        return -1;
    }
    if (type == AKP_UNSIGNED_INTEGER) {
        if (EVP_PKEY_get_bn_param(pkey, key, &bn) == 1 && bn &&
            (size_t)BN_num_bytes(bn) == size) {
            if (size) BN_bn2bin(bn, out);
            ok = 1;
        }
        BN_clear_free(bn);
    } else if (type == AKP_UTF8) {
        ok = EVP_PKEY_get_utf8_string_param(pkey, key, (char *)out, (size_t)size + 1, &written) == 1 &&
             written == size;
    } else if (type == AKP_OCTETS) {
        ok = size == 0 ||
             (EVP_PKEY_get_octet_string_param(pkey, key, out, size, &written) == 1 && written == size);
    }
    ak_end(marked, ok ? 0 : 1);
    return ok ? 0 : -2;
}

/* Reads a signed integer parameter. Returns 0, -1 when absent or of another type, -2 on failure. */
int __k_asym_param_integer(EVP_PKEY *pkey, const unsigned char *name, int64_t *out) {
    const char *key = (const char *)name;
    OSSL_PARAM params[2];
    int64_t value = 0;
    int marked, found;

    marked = ERR_set_mark();
    found = ak_find_param(pkey, key);
    if (found != AKP_INTEGER) {
        ak_end(marked, 0);
        return -1;
    }
    params[0] = OSSL_PARAM_construct_int64(key, &value);
    params[1] = OSSL_PARAM_construct_end();
    if (EVP_PKEY_get_params(pkey, params) != 1 || !OSSL_PARAM_modified(&params[0])) {
        ak_end(marked, 1);
        return -2;
    }
    ak_end(marked, 0);
    *out = value;
    return 0;
}

/*
 * RSA-OAEP through EVP_PKEY_encrypt/decrypt only (no raw RSA, no PKCS#1 v1.5).
 * The OAEP digest and the MGF1 digest are explicitly SHA-256; no label is used.
 * Status: 0 success, -1 invalid input or key role (nothing is attempted),
 * -2 provider failure. Decryption failures are not distinguished further.
 */
#define AK_OAEP_DIGEST "SHA256"
#define AK_OAEP_HASH_SIZE 32u

static int ak_is_private(EVP_PKEY *pkey) {
    BIGNUM *d = NULL;
    int marked = ERR_set_mark();
    int has = EVP_PKEY_get_bn_param(pkey, "d", &d) == 1 && d != NULL;
    BN_clear_free(d);
    ak_end(marked, 0);
    return has;
}

/* Modulus size in bytes (the ciphertext size), or 0 when pkey is not an RSA key. */
unsigned int __k_asym_rsa_oaep_size(EVP_PKEY *pkey) {
    int marked, size;
    if (!pkey) return 0;
    marked = ERR_set_mark();
    size = EVP_PKEY_is_a(pkey, "RSA") == 1 ? EVP_PKEY_get_size(pkey) : 0;
    ak_end(marked, 0);
    return size > 0 ? (unsigned int)size : 0u;
}

/*
 * Encrypts with a public-only key or decrypts with a private key. out must hold
 * at least __k_asym_rsa_oaep_size bytes. Returns the output length, or -1/-2 via *status.
 */
unsigned int __k_asym_rsa_oaep(int encrypt, EVP_PKEY *pkey, const unsigned char *in,
                               unsigned int in_len, unsigned char *out, unsigned int out_cap,
                               int *status) {
    EVP_PKEY_CTX *ctx = NULL;
    size_t out_len = 0;
    unsigned int k;
    int marked, ok;

    if (!status) return 0;
    *status = AKS_INVALID;
    k = __k_asym_rsa_oaep_size(pkey);
    if (k == 0 || !out || out_cap < k) return 0;
    if (encrypt) {
        if (ak_is_private(pkey)) return 0;
        if (in_len > k - 2u * AK_OAEP_HASH_SIZE - 2u || (in_len && !in)) return 0;
    } else {
        if (!ak_is_private(pkey)) return 0;
        if (in_len != k || !in) return 0;
    }

    marked = ERR_set_mark();
    *status = AKS_FAILURE;
    ctx = EVP_PKEY_CTX_new_from_pkey(NULL, pkey, NULL);
    if (!ctx) goto fail;
    ok = encrypt ? EVP_PKEY_encrypt_init(ctx) : EVP_PKEY_decrypt_init(ctx);
    if (ok != 1) goto fail;
    if (EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_OAEP_PADDING) <= 0 ||
        EVP_PKEY_CTX_set_rsa_oaep_md_name(ctx, AK_OAEP_DIGEST, NULL) <= 0 ||
        EVP_PKEY_CTX_set_rsa_mgf1_md_name(ctx, AK_OAEP_DIGEST, NULL) <= 0)
        goto fail;
    out_len = out_cap;
    ok = encrypt ? EVP_PKEY_encrypt(ctx, out, &out_len, in, in_len)
                 : EVP_PKEY_decrypt(ctx, out, &out_len, in, in_len);
    if (ok != 1 || out_len > out_cap) goto fail;
    EVP_PKEY_CTX_free(ctx);
    ak_end(marked, 0);
    *status = AKS_OK;
    return (unsigned int)out_len;
fail:
    EVP_PKEY_CTX_free(ctx);
    /* Provider details of a failed decryption are dropped to avoid a padding oracle. */
    ak_end(marked, encrypt ? 1 : 0);
    return 0;
}

/*
 * One-shot digest signatures through the EVP provider API.
 * Modes: 1 EdDSA (no digest), 2 ECDSA (explicit digest, DER signature),
 * 3 RSA-PSS (explicit digest, MGF1 with the same digest, salt length = digest length),
 * 4 RSA PKCS#1 v1.5 (explicit SHA-224/256/384/512 digest only).
 * Signing expects a private key and verification a public one; the K layer enforces
 * the role through its key types.
 */
enum { AK_SIG_ED = 1, AK_SIG_EC = 2, AK_SIG_RSA_PSS = 3, AK_SIG_RSA_PKCS1 = 4 };

static int ak_sha2_digest(const EVP_MD *md) {
    return EVP_MD_is_a(md, "SHA2-224") || EVP_MD_is_a(md, "SHA2-256") ||
           EVP_MD_is_a(md, "SHA2-384") || EVP_MD_is_a(md, "SHA2-512");
}

static int ak_sig_key_matches(int mode, EVP_PKEY *pkey) {
    switch (mode) {
    case AK_SIG_ED: return EVP_PKEY_is_a(pkey, "ED25519") == 1 || EVP_PKEY_is_a(pkey, "ED448") == 1;
    case AK_SIG_EC: return EVP_PKEY_is_a(pkey, "EC") == 1;
    case AK_SIG_RSA_PSS:
    case AK_SIG_RSA_PKCS1: return EVP_PKEY_is_a(pkey, "RSA") == 1;
    default: return 0;
    }
}

/* Upper bound of the signature size in bytes, or 0 when the key does not fit the mode. */
unsigned int __k_asym_sig_size(int mode, EVP_PKEY *pkey) {
    int marked, size;
    if (!pkey) return 0;
    marked = ERR_set_mark();
    size = ak_sig_key_matches(mode, pkey) ? EVP_PKEY_get_size(pkey) : 0;
    ak_end(marked, 0);
    return size > 0 ? (unsigned int)size : 0u;
}

/*
 * Shared setup. Returns 1 on success, 0 on failure with *status set to AKS_INVALID
 * (bad mode, key or digest) or AKS_FAILURE (provider failure).
 */
static int ak_sig_setup(int sign, int mode, EVP_PKEY *pkey, const unsigned char *digest,
                        EVP_MD_CTX **mctx_out, EVP_MD **md_out, int *status) {
    EVP_MD_CTX *mctx = NULL;
    EVP_MD *md = NULL;
    EVP_PKEY_CTX *pctx = NULL;
    const char *name = (const char *)digest;
    int ok;

    *status = AKS_INVALID;
    if (!pkey || !ak_sig_key_matches(mode, pkey)) return 0;
    if (mode == AK_SIG_ED) {
        if (name) return 0;
    } else {
        if (!name) return 0;
        md = EVP_MD_fetch(NULL, name, NULL);
        if (!md || EVP_MD_get_size(md) <= 0) goto bad_digest;
        if (mode == AK_SIG_RSA_PKCS1 && !ak_sha2_digest(md)) goto bad_digest;
    }
    *status = AKS_FAILURE;
    mctx = EVP_MD_CTX_new();
    if (!mctx) goto fail;
    ok = sign ? EVP_DigestSignInit_ex(mctx, &pctx, mode == AK_SIG_ED ? NULL : name, NULL, NULL, pkey, NULL)
              : EVP_DigestVerifyInit_ex(mctx, &pctx, mode == AK_SIG_ED ? NULL : name, NULL, NULL, pkey, NULL);
    if (ok != 1 || !pctx) goto fail;
    if (mode == AK_SIG_RSA_PSS) {
        if (EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) <= 0 ||
            EVP_PKEY_CTX_set_rsa_mgf1_md_name(pctx, name, NULL) <= 0 ||
            EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, EVP_MD_get_size(md)) <= 0)
            goto fail;
    } else if (mode == AK_SIG_RSA_PKCS1) {
        if (EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PADDING) <= 0) goto fail;
    }
    *mctx_out = mctx;
    *md_out = md;
    return 1;
bad_digest:
    EVP_MD_free(md);
    return 0;
fail:
    EVP_MD_CTX_free(mctx);
    EVP_MD_free(md);
    return 0;
}

/* Signs in. out must hold at least __k_asym_sig_size bytes. Returns the signature length. */
unsigned int __k_asym_sign(int mode, EVP_PKEY *pkey, const unsigned char *digest,
                           const unsigned char *in, unsigned int in_len, unsigned char *out,
                           unsigned int out_cap, int *status) {
    EVP_MD_CTX *mctx = NULL;
    EVP_MD *md = NULL;
    size_t out_len;
    unsigned int cap;
    int marked;
    static const unsigned char empty[1] = {0};

    if (!status) return 0;
    *status = AKS_INVALID;
    cap = __k_asym_sig_size(mode, pkey);
    if (cap == 0 || !out || out_cap < cap || (in_len && !in)) return 0;
    marked = ERR_set_mark();
    if (!ak_sig_setup(1, mode, pkey, digest, &mctx, &md, status)) {
        ak_end(marked, *status == AKS_FAILURE);
        return 0;
    }
    out_len = out_cap;
    if (EVP_DigestSign(mctx, out, &out_len, in ? in : empty, in_len) != 1 || out_len > out_cap) {
        EVP_MD_CTX_free(mctx);
        EVP_MD_free(md);
        *status = AKS_FAILURE;
        ak_end(marked, 1);
        return 0;
    }
    EVP_MD_CTX_free(mctx);
    EVP_MD_free(md);
    ak_end(marked, 0);
    *status = AKS_OK;
    return (unsigned int)out_len;
}

/* A malformed or non-canonical DER ECDSA signature is simply invalid, not a backend error. */
static int ak_ecdsa_der_valid(const unsigned char *sig, unsigned int len) {
    const unsigned char *p = sig;
    unsigned char *re = NULL;
    ECDSA_SIG *parsed = d2i_ECDSA_SIG(NULL, &p, (long)len);
    int rlen, ok = 0;
    if (parsed) {
        rlen = i2d_ECDSA_SIG(parsed, &re);
        ok = p == sig + len && rlen == (int)len && re && memcmp(re, sig, len) == 0;
        OPENSSL_free(re);
        ECDSA_SIG_free(parsed);
    }
    return ok;
}

/*
 * Returns 1 for a valid signature and 0 for an invalid one (including malformed
 * or wrong-sized signatures). Setup problems are reported through *status, and a
 * negative EVP_DigestVerify result is a backend error (status -2, provider errors
 * kept on the queue), never an invalid signature.
 */
int __k_asym_verify(int mode, EVP_PKEY *pkey, const unsigned char *digest,
                    const unsigned char *in, unsigned int in_len, const unsigned char *sig,
                    unsigned int sig_len, int *status) {
    EVP_MD_CTX *mctx = NULL;
    EVP_MD *md = NULL;
    int marked, ret;
    static const unsigned char empty[1] = {0};

    if (!status) return 0;
    *status = AKS_INVALID;
    if (!pkey || (in_len && !in) || (sig_len && !sig)) return 0;
    marked = ERR_set_mark();
    if (!ak_sig_setup(0, mode, pkey, digest, &mctx, &md, status)) {
        ak_end(marked, *status == AKS_FAILURE);
        return 0;
    }
    if (mode == AK_SIG_EC && !ak_ecdsa_der_valid(sig ? sig : empty, sig_len)) {
        EVP_MD_CTX_free(mctx);
        EVP_MD_free(md);
        ak_end(marked, 0);
        *status = AKS_OK;
        return 0;
    }
    ret = EVP_DigestVerify(mctx, sig ? sig : empty, sig_len, in ? in : empty, in_len);
    EVP_MD_CTX_free(mctx);
    EVP_MD_free(md);
    if (ret < 0) {
        ak_end(marked, 1);
        *status = AKS_FAILURE;
        return 0;
    }
    ak_end(marked, 0);
    *status = AKS_OK;
    return ret == 1 ? 1 : 0;
}

/*
 * Key agreement (ECDH over named Weierstrass curves, X25519, X448) through
 * EVP_PKEY_derive with explicit peer validation. The raw shared secret only
 * exists in the caller-provided buffer, which the K layer wipes after use; every
 * failure path wipes it here. A shared secret that is all zero (low-order peer)
 * is rejected.
 * Status: 0 success, -1 invalid input (role, family or curve mismatch, invalid
 * or low-order peer; nothing leaks onto the error queue), -2 provider failure.
 * With out == NULL only the secret size is returned, after the same validation.
 */
void __k_asym_clear(unsigned char *data, unsigned int length) {
    if (data && length) OPENSSL_cleanse(data, length);
}

static int ak_agree_family(EVP_PKEY *pkey) {
    if (EVP_PKEY_is_a(pkey, "EC") == 1) return 1;
    if (EVP_PKEY_is_a(pkey, "X25519") == 1) return 2;
    if (EVP_PKEY_is_a(pkey, "X448") == 1) return 3;
    return 0;
}

static int ak_has_private_part(EVP_PKEY *pkey) {
    BIGNUM *bn = NULL;
    size_t len = 0;
    int marked = ERR_set_mark();
    int has = 0;
    if (EVP_PKEY_get_bn_param(pkey, "priv", &bn) == 1 && bn)
        has = 1;
    else
        has = EVP_PKEY_get_octet_string_param(pkey, "priv", NULL, 0, &len) == 1;
    BN_clear_free(bn);
    ak_end(marked, 0);
    return has;
}

static int ak_agree_curve_match(EVP_PKEY *a, EVP_PKEY *b) {
    char ca[64], cb[64];
    size_t la = 0, lb = 0;
    if (EVP_PKEY_get_group_name(a, ca, sizeof(ca), &la) != 1 ||
        EVP_PKEY_get_group_name(b, cb, sizeof(cb), &lb) != 1)
        return 0;
    /* EVP_PKEY_get_group_name reports OpenSSL names (prime256v1, secp384r1), not P-256. */
    if (la != lb || strcmp(ca, cb) != 0) return 0;
    return ak_curve_allowed(ca) || strcmp(ca, "prime256v1") == 0 ||
           strcmp(ca, "secp384r1") == 0 || strcmp(ca, "secp521r1") == 0;
}

unsigned int __k_asym_agree(EVP_PKEY *priv, EVP_PKEY *peer, unsigned char *out,
                            unsigned int out_cap, int *status) {
    EVP_PKEY_CTX *ctx = NULL;
    size_t len = 0, i;
    unsigned char acc = 0;
    int family, marked;

    if (!status) return 0;
    *status = AKS_INVALID;
    if (out && out_cap) OPENSSL_cleanse(out, out_cap);
    if (!priv || !peer) return 0;
    marked = ERR_set_mark();
    family = ak_agree_family(priv);
    if (family == 0 || family != ak_agree_family(peer) || !ak_has_private_part(priv) ||
        ak_has_private_part(peer) || (family == 1 && !ak_agree_curve_match(priv, peer))) {
        ak_end(marked, 0);
        return 0;
    }
    ctx = EVP_PKEY_CTX_new_from_pkey(NULL, priv, NULL);
    if (!ctx) { *status = AKS_FAILURE; ak_end(marked, 1); return 0; }
    if (EVP_PKEY_derive_init(ctx) != 1) goto fail;
    if (EVP_PKEY_derive_set_peer_ex(ctx, peer, 1) != 1) {
        EVP_PKEY_CTX_free(ctx);
        ak_end(marked, 0);
        return 0;
    }
    if (EVP_PKEY_derive(ctx, NULL, &len) != 1 || len == 0 || len > 0xffffu) goto fail;
    if (!out) {
        EVP_PKEY_CTX_free(ctx);
        ak_end(marked, 0);
        *status = AKS_OK;
        return (unsigned int)len;
    }
    if (out_cap < len) {
        EVP_PKEY_CTX_free(ctx);
        ak_end(marked, 0);
        return 0;
    }
    if (EVP_PKEY_derive(ctx, out, &len) != 1) {
        OPENSSL_cleanse(out, out_cap);
        EVP_PKEY_CTX_free(ctx);
        /* Low-order and invalid X25519/X448 peers fail here. */
        if (family != 1) { ak_end(marked, 0); return 0; }
        *status = AKS_FAILURE;
        ak_end(marked, 1);
        return 0;
    }
    EVP_PKEY_CTX_free(ctx);
    for (i = 0; i < len; ++i) acc |= out[i];
    if (acc == 0) {
        OPENSSL_cleanse(out, out_cap);
        ak_end(marked, 0);
        return 0;
    }
    ak_end(marked, 0);
    *status = AKS_OK;
    return (unsigned int)len;
fail:
    EVP_PKEY_CTX_free(ctx);
    *status = AKS_FAILURE;
    ak_end(marked, 1);
    return 0;
}

/*
 * X.509 signature configuration discovery with real operations.
 *
 * Per key family one representative keypair is generated (Ed25519, Ed448, the first
 * curve of ak_curves that the provider generates, RSA-2048) and a public key derived
 * with __k_asym_public_new. Every configuration of the implemented catalog (14 entries)
 * is recorded with two independent states, each backed by its own evidence:
 *
 *  - sign: __k_asym_sign signs a fixed message with the private key. This is the generic
 *    bridge that the K classes EdDsa, Ecdsa, RsaPss and RsaPkcs1 (hence the K certificate
 *    builder) use to sign; it is not a certificate. The K builder itself is not run.
 *  - verify: a minimal self-issued X.509 certificate signed by the probe with X509_sign_ctx
 *    (the OpenSSL certificate signer, not the K builder), with the same scheme and digest,
 *    is serialized to DER and the derived public key to SubjectPublicKeyInfo DER; both are
 *    then parsed again and checked by k_x509_verify_der, the core shared with
 *    __k_x509_verify, so the algorithm identifier, the signed bytes and the key go through
 *    the same DER round trip as a real verification. It runs even when the generic sign
 *    witness failed, so the two flags are independent.
 *
 * Error queue: the probe starts on an empty queue and every step that succeeds or reports
 * "not served" leaves it empty (OpenSSL marks cannot be set on an empty queue, so the
 * bridge calls do not clean up after themselves there); a failure drains it.
 *
 * States: XS_SUPPORTED when the operation really succeeded; XS_UNAVAILABLE when the
 * operation was exercised and every error says "not served"; XS_NOT_PROBED when it could
 * not be exercised (key family not generated, no public key, a prerequisite step of the
 * witness not served). Verification is never claimed from setup alone. Any other failure,
 * including a rejected own signature, aborts the discovery. The failure classification
 * drains the error queue, which is empty at that point (see __k_cap_xsig_new).
 */
#include <pthread.h>

#include <openssl/asn1err.h>
#include <openssl/ecerr.h>
#include <openssl/evperr.h>
#include <openssl/proverr.h>
#include <openssl/rsaerr.h>
#include <openssl/x509.h>
#include <openssl/x509err.h>

#include "x509_verify_core.h"

enum { XS_UNAVAILABLE = 0, XS_SUPPORTED = 1, XS_NOT_PROBED = 2 };
#define XS_MAX_ENTRIES 14u

typedef struct {
    int key_kind;
    int scheme;
    const char *digest;
    unsigned int sign_state;
    unsigned int verify_state;
} xs_entry;

typedef struct {
    size_t count;
    xs_entry entries[XS_MAX_ENTRIES];
} xs_caps;

static const int xs_families[] = {AK_ED25519, AK_ED448, AK_EC, AK_RSA};

static const struct {
    int key_kind;
    int scheme;
    int has_digest;
} xs_schemes[] = {
    {AK_ED25519, AK_SIG_ED, 0},      {AK_ED448, AK_SIG_ED, 0},
    {AK_EC, AK_SIG_EC, 1},           {AK_RSA, AK_SIG_RSA_PSS, 1},
    {AK_RSA, AK_SIG_RSA_PKCS1, 1},
};

static const char *const xs_digests[] = {"SHA-224", "SHA-256", "SHA-384", "SHA-512"};

static const unsigned char xs_message[] = "klang X.509 signature capability probe";

/* True for errors meaning that the algorithm, operation or properties are not served. */
int __k_cap_xsig_error_unavailable(unsigned long error) {
    int lib, reason;
    if (ERR_SYSTEM_ERROR(error)) return 0;
    lib = ERR_GET_LIB(error);
    reason = ERR_GET_REASON(error);
    if (reason == ERR_R_DISABLED) return 1;
    switch (lib) {
    case ERR_LIB_EVP:
        return reason == ERR_R_UNSUPPORTED || reason == EVP_R_UNSUPPORTED_ALGORITHM ||
               reason == ERR_R_FETCH_FAILED || reason == EVP_R_OPERATION_NOT_SUPPORTED_FOR_THIS_KEYTYPE;
    case ERR_LIB_PROV:
        return reason == PROV_R_DIGEST_NOT_ALLOWED || reason == PROV_R_INVALID_DIGEST ||
               reason == PROV_R_INVALID_MGF1_MD || reason == PROV_R_NOT_SUPPORTED ||
               reason == PROV_R_XOF_DIGESTS_NOT_ALLOWED;
    case ERR_LIB_RSA: return reason == RSA_R_DIGEST_NOT_ALLOWED || reason == RSA_R_UNKNOWN_DIGEST;
    case ERR_LIB_EC:
        return reason == EC_R_INVALID_DIGEST || reason == EC_R_CURVE_DOES_NOT_SUPPORT_SIGNING ||
               reason == EC_R_CURVE_DOES_NOT_SUPPORT_ECDSA;
    case ERR_LIB_ASN1:
        return reason == ASN1_R_DIGEST_AND_KEY_TYPE_NOT_SUPPORTED ||
               reason == ASN1_R_UNKNOWN_MESSAGE_DIGEST_ALGORITHM || reason == ASN1_R_UNKNOWN_SIGNATURE_ALGORITHM;
    case ERR_LIB_X509: return reason == X509_R_UNSUPPORTED_ALGORITHM || reason == X509_R_UNKNOWN_SIGID_ALGS;
    case ERR_LIB_OSSL_DECODER: return reason == ERR_R_UNSUPPORTED;
    default: return 0;
    }
}

/*
 * Drains the queue after a failed provider call. Returns 0 when it holds errors and every
 * one only says "not served", -1 otherwise (including an empty queue, which a failure
 * must not leave).
 */
int __k_cap_xsig_drain_queue(void) {
    unsigned long error;
    int unavailable = 0, other = 0;
    while ((error = ERR_get_error()) != 0) {
        if (__k_cap_xsig_error_unavailable(error))
            unavailable = 1;
        else
            other = 1;
    }
    return unavailable && !other ? 0 : -1;
}

/* 1 available, 0 unavailable, -1 failure. */
static int xs_digest_available(const char *name) {
    EVP_MD *md = EVP_MD_fetch(NULL, name, NULL);
    int ok;
    if (!md) return __k_cap_xsig_drain_queue();
    ok = EVP_MD_get_size(md) > 0 && ak_sha2_digest(md);
    EVP_MD_free(md);
    return ok;
}

/* 1 key generated, 0 family not served, -1 failure. */
static int xs_generate(int kind, EVP_PKEY **key) {
    int status = AKS_INVALID;
    size_t i;
    *key = NULL;
    if (kind == AK_EC) {
        for (i = 0; i < AK_CURVE_COUNT; ++i) {
            *key = __k_asym_generate(kind, 0u, (const unsigned char *)ak_curves[i], &status);
            if (status != AKS_UNAVAILABLE) break;
            ERR_clear_error();
        }
    } else {
        *key = __k_asym_generate(kind, kind == AK_RSA ? AK_RSA_MIN_BITS : 0u, NULL, &status);
    }
    if (status == AKS_OK && *key) return 1;
    if (status == AKS_UNAVAILABLE) return 0;
    if (status == AKS_FAILURE) return __k_cap_xsig_drain_queue();
    return -1;
}

/* 1 signed, 0 not served, -1 failure. The signature itself is not needed. */
static int xs_sign(int mode, EVP_PKEY *key, const char *digest) {
    unsigned int cap = __k_asym_sig_size(mode, key);
    unsigned char *buf;
    int status = AKS_INVALID;
    if (cap == 0) return -1;
    buf = malloc(cap);
    if (!buf) return -1;
    __k_asym_sign(mode, key, (const unsigned char *)(digest[0] ? digest : NULL), xs_message,
                  sizeof(xs_message) - 1, buf, cap, &status);
    free(buf);
    if (status == AKS_OK) return 1;
    return status == AKS_FAILURE ? __k_cap_xsig_drain_queue() : -1;
}

/*
 * Verification witness: a minimal self-issued certificate signed by X509_sign_ctx with the
 * same key, scheme and digest, serialized to DER together with the public key's
 * SubjectPublicKeyInfo, then checked by k_x509_verify_der (the core of __k_x509_verify).
 * Returns 0 or 1 with *state set (XS_SUPPORTED, XS_UNAVAILABLE when the parsing or checking
 * is only "not served", XS_NOT_PROBED when a step needed to build the certificate is not
 * served) or -1 on failure. The queue is empty on entry and is left empty unless -1.
 */
static int xs_certificate_witness(int mode, EVP_PKEY *key, EVP_PKEY *pub, const char *digest,
                                  unsigned int *state) {
    X509 *x = NULL;
    X509_NAME *name;
    EVP_MD_CTX *mctx = NULL;
    EVP_PKEY_CTX *pctx = NULL;
    EVP_MD *md = NULL;
    unsigned char *der = NULL, *spki = NULL;
    int der_len, spki_len, rc, r;

    *state = XS_NOT_PROBED;
    if (!pub) return 0;
    x = X509_new();
    mctx = EVP_MD_CTX_new();
    if (!x || !mctx) {
        rc = -1;
        goto done;
    }
    name = X509_get_subject_name(x);
    if (!X509_set_version(x, 2) || !ASN1_INTEGER_set(X509_get_serialNumber(x), 1) ||
        !X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char *)"klang probe", -1, -1, 0) ||
        !X509_set_issuer_name(x, name) || !X509_gmtime_adj(X509_getm_notBefore(x), 0) ||
        !X509_gmtime_adj(X509_getm_notAfter(x), 3600) || !X509_set_pubkey(x, pub))
        goto not_probed;
    ERR_clear_error();
    if (mode != AK_SIG_ED) {
        md = EVP_MD_fetch(NULL, digest, NULL);
        if (!md) goto not_probed;
        ERR_clear_error();
    }
    if (EVP_DigestSignInit_ex(mctx, &pctx, mode == AK_SIG_ED ? NULL : digest, NULL, NULL, key, NULL) != 1 || !pctx)
        goto not_probed;
    ERR_clear_error();
    if (mode == AK_SIG_RSA_PSS) {
        if (EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) <= 0 ||
            EVP_PKEY_CTX_set_rsa_mgf1_md_name(pctx, digest, NULL) <= 0 ||
            EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, EVP_MD_get_size(md)) <= 0)
            goto not_probed;
    } else if (mode == AK_SIG_RSA_PKCS1) {
        if (EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PADDING) <= 0) goto not_probed;
    }
    ERR_clear_error();
    if (X509_sign_ctx(x, mctx) <= 0) goto not_probed;
    ERR_clear_error();
    der_len = i2d_X509(x, &der);
    if (der_len <= 0) goto not_probed;
    spki_len = i2d_PUBKEY(pub, &spki);
    if (spki_len <= 0) goto not_probed;
    ERR_clear_error();
    r = k_x509_verify_der(der, (size_t)der_len, spki, (size_t)spki_len);
    if (r == 1) {
        *state = XS_SUPPORTED;
        rc = 1;
    } else if (r == 0 || r == K_X509_VERIFY_MALFORMED) {
        /* The probe's own certificate or signature was rejected. */
        ERR_clear_error();
        rc = -1;
    } else {
        rc = __k_cap_xsig_drain_queue();
        if (rc == 0) *state = XS_UNAVAILABLE;
    }
    goto done;
not_probed:
    rc = __k_cap_xsig_drain_queue();
done:
    if (rc >= 0) ERR_clear_error();
    OPENSSL_free(der);
    OPENSSL_free(spki);
    EVP_MD_free(md);
    EVP_MD_CTX_free(mctx);
    X509_free(x);
    return rc;
}

static void xs_record(xs_caps *c, int key_kind, int scheme, const char *digest, unsigned int sign_state,
                      unsigned int verify_state) {
    xs_entry *e = &c->entries[c->count++];
    e->key_kind = key_kind;
    e->scheme = scheme;
    e->digest = digest;
    e->sign_state = sign_state;
    e->verify_state = verify_state;
}

static xs_caps *xs_discover(int *status) {
    xs_caps *c = calloc(1, sizeof(*c));
    EVP_PKEY *key = NULL, *pub = NULL;
    size_t f, i, d;
    int r;

    *status = -1;
    if (!c) return NULL;
    if (ERR_peek_error() != 0) {
        free(c);
        return NULL;
    }
    for (f = 0; f < sizeof(xs_families) / sizeof(xs_families[0]); ++f) {
        int pub_status = AKS_INVALID;
        r = xs_generate(xs_families[f], &key);
        if (r < 0) goto fail;
        ERR_clear_error();
        if (r > 0) {
            pub = __k_asym_public_new(key, &pub_status);
            if (pub_status == AKS_FAILURE && __k_cap_xsig_drain_queue() < 0) goto fail;
            if (pub_status != AKS_OK && pub_status != AKS_UNAVAILABLE && pub_status != AKS_FAILURE) goto fail;
            if (pub_status != AKS_OK) pub = NULL;
            ERR_clear_error();
        }
        for (i = 0; i < sizeof(xs_schemes) / sizeof(xs_schemes[0]); ++i) {
            if (xs_schemes[i].key_kind != xs_families[f]) continue;
            for (d = 0; d < (xs_schemes[i].has_digest ? sizeof(xs_digests) / sizeof(xs_digests[0]) : 1u); ++d) {
                const char *digest = xs_schemes[i].has_digest ? xs_digests[d] : "";
                unsigned int sign_state = XS_NOT_PROBED, verify_state = XS_NOT_PROBED;
                if (key) {
                    r = xs_schemes[i].has_digest ? xs_digest_available(digest) : 1;
                    if (r < 0) goto fail;
                    ERR_clear_error();
                    if (r == 0) {
                        sign_state = XS_UNAVAILABLE;
                    } else {
                        r = xs_sign(xs_schemes[i].scheme, key, digest);
                        if (r < 0) goto fail;
                        ERR_clear_error();
                        sign_state = r ? XS_SUPPORTED : XS_UNAVAILABLE;
                        if (xs_certificate_witness(xs_schemes[i].scheme, key, pub, digest, &verify_state) < 0)
                            goto fail;
                    }
                }
                xs_record(c, xs_schemes[i].key_kind, xs_schemes[i].scheme, digest, sign_state, verify_state);
            }
        }
        __k_asym_free(pub);
        __k_asym_free(key);
        pub = NULL;
        key = NULL;
    }
    *status = 0;
    return c;
fail:
    __k_asym_free(pub);
    __k_asym_free(key);
    free(c);
    ERR_clear_error();
    return NULL;
}

typedef struct {
    OSSL_LIB_CTX *libctx;
    xs_caps *caps;
    int status;
} xs_job;

/* Probes on an isolated error queue with the caller's default library context. */
static void *xs_worker(void *arg) {
    xs_job *job = arg;
    OSSL_LIB_CTX *previous;
    if (pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL) != 0) return NULL;
    previous = OSSL_LIB_CTX_set0_default(job->libctx);
    if (previous != NULL) {
        job->caps = xs_discover(&job->status);
        if (OSSL_LIB_CTX_set0_default(previous) != job->libctx) {
            free(job->caps);
            job->caps = NULL;
            job->status = -1;
        }
    }
    OPENSSL_thread_stop_ex(job->libctx);
    OPENSSL_thread_stop();
    return NULL;
}

/*
 * The failure classification drains the error queue, which would destroy errors already
 * queued by the caller; a non-empty queue therefore runs the probe on a worker thread.
 * An inline run leaves the queue empty. Cancellation is deferred while it runs, up to the
 * RSA key generation time. Returns NULL with a nonzero status on failure.
 */
void *__k_cap_xsig_new(int *status) {
    xs_job job;
    pthread_t thread;
    int cancel_state;
    xs_caps *caps = NULL;
    if (!status) return NULL;
    *status = -1;
    if (pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cancel_state) != 0) return NULL;
    if (ERR_peek_last_error() == 0) {
        caps = xs_discover(status);
    } else {
        job.libctx = OSSL_LIB_CTX_set0_default(NULL);
        job.caps = NULL;
        job.status = -1;
        if (job.libctx && pthread_create(&thread, NULL, xs_worker, &job) == 0 &&
            pthread_join(thread, NULL) == 0) {
            caps = job.caps;
            *status = job.status;
        }
    }
    pthread_setcancelstate(cancel_state, NULL);
    return caps;
}

unsigned int __k_cap_xsig_count(const xs_caps *c) { return (unsigned int)c->count; }
int __k_cap_xsig_key_kind(const xs_caps *c, unsigned int i) { return c->entries[i].key_kind; }
int __k_cap_xsig_scheme(const xs_caps *c, unsigned int i) { return c->entries[i].scheme; }
unsigned int __k_cap_xsig_sign_state(const xs_caps *c, unsigned int i) {
    return c->entries[i].sign_state;
}
unsigned int __k_cap_xsig_verify_state(const xs_caps *c, unsigned int i) {
    return c->entries[i].verify_state;
}
unsigned int __k_cap_xsig_digest_size(const xs_caps *c, unsigned int i) {
    return (unsigned int)strlen(c->entries[i].digest);
}
void __k_cap_xsig_digest_copy(const xs_caps *c, unsigned int i, unsigned char *out) {
    memcpy(out, c->entries[i].digest, strlen(c->entries[i].digest) + 1);
}
void __k_cap_xsig_free(void *handle) { free(handle); }
