/*
 * K Language standard library -- native PKCS#12 (PFX) private-key archive codec
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#include "serialization_pkcs12.h"

#include "serialization_error_queue.h"

#include <string.h>

#include <openssl/asn1.h>
#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/pkcs12.h>
#include <openssl/pkcs7.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#define P12_DEFAULT_ITERATIONS 600000u
#define P12_MAX_ATTR 1024u
#define P12_SALT_LEN 16

typedef struct {
    uint64_t max_input, max_decoded, max_depth, max_entries, max_password, max_salt;
    uint64_t max_memory, max_cpu, min_rsa, max_rsa, flags;
} p12_limits;

static uint64_t pick(const unsigned long *a, int idx, uint64_t def) {
    return (a && a[idx]) ? (uint64_t)a[idx] : def;
}

static void limits_init(p12_limits *l, const unsigned long *a) {
    l->max_input = pick(a, KS_LIM_MAX_INPUT, 1u << 20);
    l->max_decoded = pick(a, KS_LIM_MAX_DECODED, 1u << 20);
    l->max_depth = pick(a, KS_LIM_MAX_DEPTH, 16);
    if (l->max_depth > 64) l->max_depth = 64;
    l->max_entries = pick(a, KS_LIM_MAX_ENTRIES, 64);
    l->max_password = pick(a, KS_LIM_MAX_PASSWORD, 1u << 20);
    l->max_salt = pick(a, KS_LIM_MAX_SALT, 1024);
    l->max_memory = pick(a, KS_LIM_MAX_MEMORY, (uint64_t)256 << 20);
    l->max_cpu = pick(a, KS_LIM_MAX_CPU, 20000000);
    l->min_rsa = pick(a, KS_LIM_MIN_RSA_BITS, 2048);
    l->max_rsa = pick(a, KS_LIM_MAX_RSA_BITS, 16384);
    l->flags = a ? (uint64_t)a[KS_LIM_FLAGS] : 0;
}

/* ---- strict UTF-8 -------------------------------------------------------------- */

static int utf8_strict(const unsigned char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned c = s[i];
        uint32_t cp;
        size_t extra;
        if (c == 0) return 0;
        if (c < 0x80) { i++; continue; }
        if (c >= 0xC2 && c <= 0xDF) { extra = 1; cp = c & 0x1F; }
        else if (c >= 0xE0 && c <= 0xEF) { extra = 2; cp = c & 0x0F; }
        else if (c >= 0xF0 && c <= 0xF4) { extra = 3; cp = c & 0x07; }
        else return 0;
        if (n - i - 1 < extra) return 0;
        for (size_t k = 1; k <= extra; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if ((extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000)) return 0;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
        i += extra + 1;
    }
    return 1;
}

/* ---- credentials ---------------------------------------------------------------- */

typedef struct {
    unsigned char *buf; /* NUL-terminated scratch copy, never NULL once present */
    size_t len;
    int present;
} p12_cred;

static void cred_clear(p12_cred *c) {
    if (c->buf) OPENSSL_clear_free(c->buf, c->len + 1);
    c->buf = NULL;
    c->len = 0;
    c->present = 0;
}

static int cred_init(p12_cred *c, const ks_p12_secret *s, const p12_limits *lim) {
    memset(c, 0, sizeof(*c));
    if (!s || !s->present) return KS_OK;
    if (s->len > lim->max_password || (s->len && !s->data)) return KS_INVALID;
    if (s->len && !utf8_strict(s->data, s->len)) return KS_INVALID;
    if (s->len > (size_t)INT32_MAX) return KS_INVALID;
    c->buf = OPENSSL_zalloc(s->len + 1);
    if (!c->buf) return KS_FAILURE;
    if (s->len) memcpy(c->buf, s->data, s->len);
    c->len = s->len;
    c->present = 1;
    return KS_OK;
}

/* Attempt 0 uses the empty string; attempt 1 (empty credentials only) uses NULL, which
 * the PKCS#12 KDF treats as a zero-length BMP password. */
static const char *cred_arg(const p12_cred *c, int attempt) {
    return attempt == 0 ? (const char *)c->buf : NULL;
}

static int cred_attempts(const p12_cred *c) { return c->len == 0 ? 2 : 1; }

/* ---- DER shape preflight -------------------------------------------------------- */

static int der_walk(const unsigned char *p, size_t len, uint64_t depth, uint64_t max_depth) {
    while (len > 0) {
        unsigned char b = *p++;
        len--;
        if ((b & 0x1F) == 0x1F) {
            int n = 0;
            for (;;) {
                if (len == 0 || ++n > 4) return KS_MALFORMED;
                unsigned char t = *p++;
                len--;
                if (!(t & 0x80)) break;
            }
        }
        if (len == 0) return KS_MALFORMED;
        unsigned char l = *p++;
        len--;
        size_t clen;
        if (l < 0x80) {
            clen = l;
        } else {
            unsigned n = l & 0x7F;
            if (n == 0 || n > 4 || n > len) return KS_MALFORMED;
            clen = 0;
            for (unsigned i = 0; i < n; i++) clen = (clen << 8) | *p++;
            len -= n;
        }
        if (clen > len) return KS_MALFORMED;
        if (b & 0x20) {
            if (depth + 1 > max_depth) return KS_LIMIT;
            int rc = der_walk(p, clen, depth + 1, max_depth);
            if (rc != KS_OK) return rc;
        }
        p += clen;
        len -= clen;
    }
    return KS_OK;
}

/* ---- archive -------------------------------------------------------------------- */

typedef struct {
    EVP_PKEY *key;
    char *friendly;
    unsigned char *id;
    size_t id_len;
} p12_item;

struct ks_p12_archive {
    p12_item *items;
    size_t count, cap;
};

void ks_p12_archive_free(ks_p12_archive *a) {
    if (!a) return;
    for (size_t i = 0; i < a->count; i++) {
        EVP_PKEY_free(a->items[i].key);
        if (a->items[i].friendly) OPENSSL_clear_free(a->items[i].friendly, strlen(a->items[i].friendly) + 1);
        if (a->items[i].id) OPENSSL_clear_free(a->items[i].id, a->items[i].id_len);
    }
    OPENSSL_free(a->items);
    OPENSSL_free(a);
}

size_t ks_p12_archive_count(const ks_p12_archive *a) { return a ? a->count : 0; }

EVP_PKEY *ks_p12_archive_key(const ks_p12_archive *a, size_t i) {
    if (!a || i >= a->count || !EVP_PKEY_up_ref(a->items[i].key)) return NULL;
    return a->items[i].key;
}

const char *ks_p12_archive_friendly_name(const ks_p12_archive *a, size_t i) {
    return (a && i < a->count) ? a->items[i].friendly : NULL;
}

const unsigned char *ks_p12_archive_local_id(const ks_p12_archive *a, size_t i, size_t *len) {
    if (len) *len = 0;
    if (!a || i >= a->count || !a->items[i].id) return NULL;
    if (len) *len = a->items[i].id_len;
    return a->items[i].id;
}

void ks_p12_bytes_free(ks_p12_bytes *b) {
    if (!b) return;
    if (b->data) OPENSSL_clear_free(b->data, b->len);
    b->data = NULL;
    b->len = 0;
}

/* ---- key validation -------------------------------------------------------------- */

static int key_allowed(EVP_PKEY *pkey, const p12_limits *lim) {
    switch (EVP_PKEY_get_base_id(pkey)) {
    case EVP_PKEY_RSA: {
        int bits = EVP_PKEY_get_bits(pkey);
        return bits > 0 && (uint64_t)bits >= lim->min_rsa && (uint64_t)bits <= lim->max_rsa;
    }
    case EVP_PKEY_EC:
    case EVP_PKEY_X25519:
    case EVP_PKEY_X448:
    case EVP_PKEY_ED25519:
    case EVP_PKEY_ED448:
        return 1;
    default:
        return 0;
    }
}

/* ---- scan context --------------------------------------------------------------- */

typedef struct {
    const p12_limits *lim;
    ks_p12_info *info;
    int load;
    const p12_cred *enc;
    ks_p12_archive *archive;
    uint64_t cost;
    uint64_t decoded;
    uint64_t bags;
    uint64_t keys;
    int protected_seen;
} p12_ctx;

static int digest_to_prf(int nid) {
    switch (nid) {
    case NID_hmacWithSHA1: case NID_sha1: return KS_PRF_SHA1;
    case NID_hmacWithSHA224: case NID_sha224: return KS_PRF_SHA224;
    case NID_hmacWithSHA256: case NID_sha256: return KS_PRF_SHA256;
    case NID_hmacWithSHA384: case NID_sha384: return KS_PRF_SHA384;
    case NID_hmacWithSHA512: case NID_sha512: return KS_PRF_SHA512;
    default: return KS_PRF_NONE;
    }
}

static int charge(p12_ctx *c, uint64_t iterations) {
    if (iterations == 0) return KS_MALFORMED;
    if (iterations > c->lim->max_cpu || c->cost > c->lim->max_cpu - iterations) return KS_LIMIT;
    c->cost += iterations;
    if (iterations > c->info->max_iterations) c->info->max_iterations = iterations;
    c->info->total_iterations = c->cost;
    return KS_OK;
}

static int int_to_u64(const ASN1_INTEGER *i, uint64_t *out) {
    if (!i || ASN1_INTEGER_get_uint64(out, i) != 1) return 0;
    return 1;
}

static void note_protection(p12_ctx *c, int kdf, int prf, int cipher) {
    if (c->protected_seen) return;
    c->protected_seen = 1;
    c->info->kdf = kdf;
    c->info->prf = prf;
    c->info->cipher = cipher;
}

/* Validates a protected-payload algorithm and charges its KDF cost. */
static int check_alg(p12_ctx *c, const X509_ALGOR *alg) {
    const ASN1_OBJECT *oid;
    int ptype;
    const void *pval;
    X509_ALGOR_get0(&oid, &ptype, &pval, alg);
    int nid = OBJ_obj2nid(oid);
    int rc;

    if (nid == NID_pbes2) {
        if (ptype != V_ASN1_SEQUENCE) return KS_MALFORMED;
        const ASN1_STRING *s = pval;
        const unsigned char *p = ASN1_STRING_get0_data(s);
        PBE2PARAM *pp = d2i_PBE2PARAM(NULL, &p, ASN1_STRING_length(s));
        if (!pp) return KS_MALFORMED;
        rc = KS_MALFORMED;
        PBKDF2PARAM *kp = NULL;
        do {
            if (OBJ_obj2nid(pp->keyfunc->algorithm) != NID_id_pbkdf2) { rc = KS_UNSUPPORTED; break; }
            if (!pp->keyfunc->parameter || pp->keyfunc->parameter->type != V_ASN1_SEQUENCE) break;
            const unsigned char *q = pp->keyfunc->parameter->value.sequence->data;
            kp = d2i_PBKDF2PARAM(NULL, &q, pp->keyfunc->parameter->value.sequence->length);
            if (!kp) break;
            if (!kp->salt || kp->salt->type != V_ASN1_OCTET_STRING) break;
            int salt_len = ASN1_STRING_length(kp->salt->value.octet_string);
            if (salt_len < 8) break;
            if ((uint64_t)salt_len > c->lim->max_salt) { rc = KS_LIMIT; break; }
            uint64_t iter;
            if (!int_to_u64(kp->iter, &iter)) break;
            int prf = KS_PRF_SHA1;
            if (kp->prf) {
                prf = digest_to_prf(OBJ_obj2nid(kp->prf->algorithm));
                if (prf == KS_PRF_NONE) { rc = KS_UNSUPPORTED; break; }
            }
            if (prf == KS_PRF_SHA1 && !(c->lim->flags & KS_LIMF_LEGACY_PRF)) { rc = KS_UNSUPPORTED; break; }
            int cipher, keylen;
            switch (OBJ_obj2nid(pp->encryption->algorithm)) {
            case NID_aes_128_cbc: cipher = KS_CIPHER_AES128_CBC; keylen = 16; break;
            case NID_aes_192_cbc: cipher = KS_CIPHER_AES192_CBC; keylen = 24; break;
            case NID_aes_256_cbc: cipher = KS_CIPHER_AES256_CBC; keylen = 32; break;
            default: rc = KS_UNSUPPORTED; goto done;
            }
            if (!pp->encryption->parameter || pp->encryption->parameter->type != V_ASN1_OCTET_STRING ||
                ASN1_STRING_length(pp->encryption->parameter->value.octet_string) != 16) break;
            if (kp->keylength) {
                uint64_t kl;
                if (!int_to_u64(kp->keylength, &kl) || kl != (uint64_t)keylen) break;
            }
            rc = charge(c, iter);
            if (rc == KS_OK) note_protection(c, KS_KDF_PBKDF2, prf, cipher);
        } while (0);
    done:
        PBKDF2PARAM_free(kp);
        PBE2PARAM_free(pp);
        return rc;
    }

    if (nid == NID_pbe_WithSHA1And3_Key_TripleDES_CBC || nid == NID_pbe_WithSHA1And2_Key_TripleDES_CBC) {
        if (!(c->lim->flags & KS_LIMF_LEGACY_PRF)) return KS_UNSUPPORTED;
        if (ptype != V_ASN1_SEQUENCE) return KS_MALFORMED;
        const ASN1_STRING *s = pval;
        const unsigned char *p = ASN1_STRING_get0_data(s);
        PBEPARAM *pp = d2i_PBEPARAM(NULL, &p, ASN1_STRING_length(s));
        if (!pp) return KS_MALFORMED;
        uint64_t iter = 0;
        if (!pp->salt || (uint64_t)ASN1_STRING_length(pp->salt) > c->lim->max_salt) rc = KS_LIMIT;
        else if (!int_to_u64(pp->iter, &iter)) rc = KS_MALFORMED;
        else {
            rc = charge(c, iter);
            if (rc == KS_OK) {
                c->info->legacy_pbe = 1;
                note_protection(c, KS_KDF_NONE, KS_PRF_NONE, KS_CIPHER_NONE);
            }
        }
        PBEPARAM_free(pp);
        return rc;
    }
    return KS_UNSUPPORTED;
}

static int load_p8(p12_ctx *c, const PKCS12_SAFEBAG *bag, const PKCS8_PRIV_KEY_INFO *p8) {
    ks_p12_archive *a = c->archive;
    EVP_PKEY *pkey = EVP_PKCS82PKEY(p8);
    if (!pkey) return KS_MALFORMED;
    if (!key_allowed(pkey, c->lim)) {
        EVP_PKEY_free(pkey);
        return KS_MISMATCH;
    }
    p12_item it = {pkey, NULL, NULL, 0};
    int rc = KS_OK;

    const ASN1_TYPE *fa = PKCS12_SAFEBAG_get0_attr(bag, NID_friendlyName);
    if (fa) {
        it.friendly = PKCS12_get_friendlyname((PKCS12_SAFEBAG *)bag);
        if (!it.friendly) { rc = KS_MALFORMED; goto fail; }
        size_t n = strlen(it.friendly);
        if (n > P12_MAX_ATTR || !utf8_strict((unsigned char *)it.friendly, n)) { rc = KS_MALFORMED; goto fail; }
    }
    const ASN1_TYPE *ia = PKCS12_SAFEBAG_get0_attr(bag, NID_localKeyID);
    if (ia) {
        if (ia->type != V_ASN1_OCTET_STRING) { rc = KS_MALFORMED; goto fail; }
        int n = ASN1_STRING_length(ia->value.octet_string);
        if (n <= 0 || (size_t)n > P12_MAX_ATTR) { rc = KS_MALFORMED; goto fail; }
        it.id = OPENSSL_malloc((size_t)n);
        if (!it.id) { rc = KS_FAILURE; goto fail; }
        memcpy(it.id, ASN1_STRING_get0_data(ia->value.octet_string), (size_t)n);
        it.id_len = (size_t)n;
    }
    if (a->count == a->cap) {
        size_t ncap = a->cap ? a->cap * 2 : 4;
        p12_item *ni = OPENSSL_realloc(a->items, ncap * sizeof(*ni));
        if (!ni) { rc = KS_FAILURE; goto fail; }
        a->items = ni;
        a->cap = ncap;
    }
    a->items[a->count++] = it;
    return KS_OK;
fail:
    EVP_PKEY_free(it.key);
    if (it.friendly) OPENSSL_clear_free(it.friendly, strlen(it.friendly) + 1);
    if (it.id) OPENSSL_clear_free(it.id, it.id_len);
    return rc;
}

static int scan_bags(p12_ctx *c, const STACK_OF(PKCS12_SAFEBAG) *bags, uint64_t depth) {
    if (depth > c->lim->max_depth) return KS_LIMIT;
    for (int i = 0; i < sk_PKCS12_SAFEBAG_num(bags); i++) {
        const PKCS12_SAFEBAG *bag = sk_PKCS12_SAFEBAG_value(bags, i);
        if (++c->bags > c->lim->max_entries * 4) return KS_LIMIT;
        int rc;
        switch (PKCS12_SAFEBAG_get_nid(bag)) {
        case NID_keyBag:
            if (++c->keys > c->lim->max_entries) return KS_LIMIT;
            c->info->plain_key_count++;
            if (c->load) {
                rc = load_p8(c, bag, PKCS12_SAFEBAG_get0_p8inf(bag));
                if (rc != KS_OK) return rc;
            }
            break;
        case NID_pkcs8ShroudedKeyBag: {
            if (++c->keys > c->lim->max_entries) return KS_LIMIT;
            const X509_SIG *sig = PKCS12_SAFEBAG_get0_pkcs8(bag);
            const X509_ALGOR *alg;
            const ASN1_OCTET_STRING *oct;
            if (!sig) return KS_MALFORMED;
            X509_SIG_get0(sig, &alg, &oct);
            c->info->shrouded_key_count++;
            c->info->needs_encryption_secret = 1;
            rc = check_alg(c, alg);
            if (rc != KS_OK) return rc;
            if (!c->load) break;
            if (!c->enc->present) return KS_NEEDS_SECRET;
            c->decoded += (uint64_t)ASN1_STRING_length(oct);
            if (c->decoded > c->lim->max_decoded) return KS_LIMIT;
            PKCS8_PRIV_KEY_INFO *p8 = NULL;
            for (int at = 0; at < cred_attempts(c->enc) && !p8; at++)
                p8 = PKCS12_decrypt_skey_ex(bag, cred_arg(c->enc, at), (int)c->enc->len, NULL, NULL);
            if (!p8) return KS_AUTH;
            rc = load_p8(c, bag, p8);
            PKCS8_PRIV_KEY_INFO_free(p8);
            if (rc != KS_OK) return rc;
            break;
        }
        case NID_safeContentsBag: {
            const STACK_OF(PKCS12_SAFEBAG) *inner = PKCS12_SAFEBAG_get0_safes(bag);
            if (!inner) return KS_MALFORMED;
            rc = scan_bags(c, inner, depth + 1);
            if (rc != KS_OK) return rc;
            break;
        }
        default: /* certificate, CRL, secret, SDSI or unknown bag */
            return KS_UNSUPPORTED;
        }
    }
    return KS_OK;
}

static int scan_safes(p12_ctx *c, PKCS12 *p12) {
    STACK_OF(PKCS7) *safes = PKCS12_unpack_authsafes(p12);
    if (!safes) return KS_MALFORMED;
    int rc = KS_OK;
    int n = sk_PKCS7_num(safes);
    if (n <= 0) rc = KS_MALFORMED;
    else if ((uint64_t)n > c->lim->max_entries) rc = KS_LIMIT;
    c->info->safe_count = n > 0 ? (uint32_t)n : 0;

    for (int i = 0; rc == KS_OK && i < n; i++) {
        PKCS7 *p7 = sk_PKCS7_value(safes, i);
        STACK_OF(PKCS12_SAFEBAG) *bags = NULL;
        int nid = OBJ_obj2nid(p7->type);
        if (nid == NID_pkcs7_data) {
            const ASN1_OCTET_STRING *o = p7->d.data;
            if (!o) { rc = KS_MALFORMED; break; }
            c->decoded += (uint64_t)o->length;
            if (c->decoded > c->lim->max_decoded) { rc = KS_LIMIT; break; }
            rc = der_walk(o->data, (size_t)o->length, 0, c->lim->max_depth);
            if (rc != KS_OK) break;
            bags = PKCS12_unpack_p7data(p7);
            if (!bags) { rc = KS_MALFORMED; break; }
        } else if (nid == NID_pkcs7_encrypted) {
            PKCS7_ENC_CONTENT *ec = p7->d.encrypted ? p7->d.encrypted->enc_data : NULL;
            if (!ec || !ec->algorithm || !ec->enc_data) { rc = KS_MALFORMED; break; }
            c->info->encrypted_safe_count++;
            c->info->needs_encryption_secret = 1;
            rc = check_alg(c, ec->algorithm);
            if (rc != KS_OK) break;
            if (!c->load) continue;
            if (!c->enc->present) { rc = KS_NEEDS_SECRET; break; }
            c->decoded += (uint64_t)ec->enc_data->length;
            if (c->decoded > c->lim->max_decoded) { rc = KS_LIMIT; break; }
            for (int at = 0; at < cred_attempts(c->enc) && !bags; at++)
                bags = PKCS12_unpack_p7encdata(p7, cred_arg(c->enc, at), (int)c->enc->len);
            if (!bags) { rc = KS_AUTH; break; }
        } else {
            rc = KS_UNSUPPORTED;
            break;
        }
        rc = scan_bags(c, bags, 1);
        sk_PKCS12_SAFEBAG_pop_free(bags, PKCS12_SAFEBAG_free);
    }
    sk_PKCS7_pop_free(safes, PKCS7_free);
    return rc;
}

/* Parses and preflights the envelope; returns the parsed PFX on KS_OK. */
static int preflight(const unsigned char *data, size_t len, const p12_limits *lim,
                     ks_p12_info *info, PKCS12 **out) {
    *out = NULL;
    memset(info, 0, sizeof(*info));
    if (!data || len == 0) return KS_MALFORMED;
    if (len > lim->max_input) return KS_LIMIT;
    if (len > lim->max_memory / 8 || len > (size_t)INT32_MAX) return KS_LIMIT;
    int rc = der_walk(data, len, 0, lim->max_depth);
    if (rc != KS_OK) return rc;
    const unsigned char *p = data;
    PKCS12 *p12 = d2i_PKCS12(NULL, &p, (long)len);
    if (!p12) return KS_MALFORMED;
    if (p != data + len) { PKCS12_free(p12); return KS_MALFORMED; }

    if (!PKCS12_mac_present(p12)) { PKCS12_free(p12); return KS_UNSUPPORTED; }
    info->mac_present = 1;
    info->needs_mac_secret = 1;
    const ASN1_OCTET_STRING *mac, *salt;
    const X509_ALGOR *malg;
    const ASN1_INTEGER *miter;
    PKCS12_get0_mac(&mac, &malg, &salt, &miter, p12);
    uint64_t iter = 1;
    if (!malg || !salt) rc = KS_MALFORMED;
    else if (miter && !int_to_u64(miter, &iter)) rc = KS_MALFORMED;
    else if ((info->mac_digest = digest_to_prf(OBJ_obj2nid(malg->algorithm))) == KS_PRF_NONE) rc = KS_UNSUPPORTED;
    else if ((uint64_t)ASN1_STRING_length(salt) > lim->max_salt) rc = KS_LIMIT;
    else if (iter == 0) rc = KS_MALFORMED;
    else if (iter > lim->max_cpu) rc = KS_LIMIT;
    if (rc != KS_OK) { PKCS12_free(p12); return rc; }
    info->mac_iterations = iter;
    info->mac_salt_len = (uint32_t)ASN1_STRING_length(salt);
    info->total_iterations = iter;
    *out = p12;
    return KS_OK;
}

static int finish(int rc) {
    if (rc == KS_FAILURE) ERR_clear_last_mark();
    else ERR_pop_to_mark();
    return rc;
}

static int p12_inspect_impl(const unsigned char *data, size_t len, const unsigned long *limits,
                            ks_p12_info *info) {
    if (!info) return KS_INVALID;
    p12_limits lim;
    limits_init(&lim, limits);
    ERR_set_mark();
    PKCS12 *p12;
    int rc = preflight(data, len, &lim, info, &p12);
    if (rc == KS_OK) {
        p12_ctx c = {&lim, info, 0, NULL, NULL, info->mac_iterations, 0, 0, 0, 0};
        rc = scan_safes(&c, p12);
        PKCS12_free(p12);
    }
    return finish(rc);
}

static int p12_load_impl(const unsigned char *data, size_t len, const ks_p12_secret *encryption,
                         const ks_p12_secret *mac, const unsigned long *limits,
                         ks_p12_archive **out) {
    if (!out) return KS_INVALID;
    *out = NULL;
    p12_limits lim;
    limits_init(&lim, limits);
    ERR_set_mark();

    p12_cred enc, mc;
    PKCS12 *p12 = NULL;
    ks_p12_archive *archive = NULL;
    ks_p12_info info;
    int rc = cred_init(&enc, encryption, &lim);
    if (rc == KS_OK) rc = cred_init(&mc, mac, &lim);
    else memset(&mc, 0, sizeof(mc));
    if (rc != KS_OK) goto end;

    rc = preflight(data, len, &lim, &info, &p12);
    if (rc != KS_OK) goto end;
    if (!mc.present) { rc = KS_NEEDS_SECRET; goto end; }

    rc = KS_AUTH;
    for (int at = 0; at < cred_attempts(&mc); at++) {
        if (PKCS12_verify_mac(p12, cred_arg(&mc, at), (int)mc.len) == 1) { rc = KS_OK; break; }
    }
    if (rc != KS_OK) goto end;

    archive = OPENSSL_zalloc(sizeof(*archive));
    if (!archive) { rc = KS_FAILURE; goto end; }
    p12_ctx c = {&lim, &info, 1, &enc, archive, info.mac_iterations, 0, 0, 0, 0};
    rc = scan_safes(&c, p12);
    if (rc == KS_OK && archive->count == 0) rc = KS_UNSUPPORTED;
    if (rc == KS_OK) { *out = archive; archive = NULL; }
end:
    ks_p12_archive_free(archive);
    PKCS12_free(p12);
    cred_clear(&enc);
    cred_clear(&mc);
    return finish(rc);
}

/* ---- export --------------------------------------------------------------------- */

static int build_bag(const ks_p12_entry *e, const p12_cred *enc, uint64_t iter,
                     const p12_limits *lim, PKCS12_SAFEBAG **out) {
    *out = NULL;
    if (!e->key || !key_allowed(e->key, lim)) return KS_MISMATCH;
    if (e->friendly_name) {
        size_t n = strlen(e->friendly_name);
        if (n == 0 || n > P12_MAX_ATTR || !utf8_strict((const unsigned char *)e->friendly_name, n))
            return KS_INVALID;
    }
    if (e->local_id && (e->local_id_len == 0 || e->local_id_len > P12_MAX_ATTR)) return KS_INVALID;
    if (!e->local_id && e->local_id_len) return KS_INVALID;

    PKCS8_PRIV_KEY_INFO *p8 = EVP_PKEY2PKCS8(e->key); /* fails for public-only keys */
    if (!p8) return KS_MISMATCH;

    unsigned char salt[P12_SALT_LEN];
    int rc = KS_FAILURE;
    X509_SIG *sig = NULL;
    X509_ALGOR *pbe = NULL;
    PKCS12_SAFEBAG *bag = NULL;
    if (RAND_bytes(salt, sizeof(salt)) != 1) goto end;
    pbe = PKCS5_pbe2_set_iv_ex(EVP_aes_256_cbc(), (int)iter, salt, sizeof(salt), NULL,
                               NID_hmacWithSHA256, NULL);
    if (!pbe) goto end;
    /* OpenSSL 3.0 contract: on success sig owns pbe; on failure pbe stays ours. */
    sig = PKCS8_set0_pbe_ex((const char *)enc->buf, (int)enc->len, p8, pbe, NULL, NULL);
    if (!sig) goto end;
    pbe = NULL;
    bag = PKCS12_SAFEBAG_create0_pkcs8(sig);
    if (!bag) goto end;
    sig = NULL;
    if (e->friendly_name && !PKCS12_add_friendlyname_utf8(bag, e->friendly_name, -1)) goto end;
    if (e->local_id && !PKCS12_add_localkeyid(bag, (unsigned char *)e->local_id, (int)e->local_id_len)) goto end;
    *out = bag;
    bag = NULL;
    rc = KS_OK;
end:
    X509_ALGOR_free(pbe);
    X509_SIG_free(sig); /* also frees pbe when sig took it; create0_pkcs8 failure leaves sig ours */
    PKCS12_SAFEBAG_free(bag);
    const unsigned char *pk;
    int pklen;
    if (PKCS8_pkey_get0(NULL, &pk, &pklen, NULL, p8) && pk && pklen > 0)
        OPENSSL_cleanse((void *)pk, (size_t)pklen);
    PKCS8_PRIV_KEY_INFO_free(p8);
    return rc;
}

static int p12_export_impl(const ks_p12_entry *entries, size_t count,
                           const ks_p12_export_params *params, const ks_p12_secret *encryption,
                           const ks_p12_secret *mac, const unsigned long *limits,
                           ks_p12_bytes *out) {
    if (!out) return KS_INVALID;
    out->data = NULL;
    out->len = 0;
    p12_limits lim;
    limits_init(&lim, limits);
    if (!entries || count == 0 || count > lim.max_entries) return KS_INVALID;
    if (!encryption || !encryption->present || !mac || !mac->present) return KS_NEEDS_SECRET;
    uint64_t enc_iter = (params && params->enc_iterations) ? params->enc_iterations : P12_DEFAULT_ITERATIONS;
    uint64_t mac_iter = (params && params->mac_iterations) ? params->mac_iterations : P12_DEFAULT_ITERATIONS;
    if (enc_iter > INT32_MAX || mac_iter > INT32_MAX || enc_iter > lim.max_cpu || mac_iter > lim.max_cpu ||
        mac_iter + enc_iter * count > lim.max_cpu)
        return KS_LIMIT;

    ERR_set_mark();
    p12_cred enc, mc;
    int rc = cred_init(&enc, encryption, &lim);
    if (rc == KS_OK) rc = cred_init(&mc, mac, &lim);
    else memset(&mc, 0, sizeof(mc));

    STACK_OF(PKCS12_SAFEBAG) *bags = NULL;
    STACK_OF(PKCS7) *safes = NULL;
    PKCS12 *p12 = NULL;
    unsigned char *der = NULL;
    if (rc != KS_OK) goto end;

    rc = KS_FAILURE;
    bags = sk_PKCS12_SAFEBAG_new_null();
    if (!bags) goto end;
    for (size_t i = 0; i < count; i++) {
        PKCS12_SAFEBAG *bag;
        rc = build_bag(&entries[i], &enc, enc_iter, &lim, &bag);
        if (rc != KS_OK) goto end;
        if (!sk_PKCS12_SAFEBAG_push(bags, bag)) {
            PKCS12_SAFEBAG_free(bag);
            rc = KS_FAILURE;
            goto end;
        }
    }
    rc = KS_FAILURE;
    if (!PKCS12_add_safe_ex(&safes, bags, -1, 0, NULL, NULL, NULL)) goto end;
    p12 = PKCS12_add_safes_ex(safes, 0, NULL, NULL);
    if (!p12) goto end;
    unsigned char msalt[P12_SALT_LEN];
    if (RAND_bytes(msalt, sizeof(msalt)) != 1) goto end;
    if (!PKCS12_set_mac(p12, (const char *)mc.buf, (int)mc.len, msalt, sizeof(msalt), (int)mac_iter, EVP_sha256()))
        goto end;
    int dlen = i2d_PKCS12(p12, &der);
    if (dlen <= 0 || !der) goto end;
    out->data = der;
    out->len = (size_t)dlen;
    der = NULL;
    rc = KS_OK;
end:
    sk_PKCS12_SAFEBAG_pop_free(bags, PKCS12_SAFEBAG_free);
    sk_PKCS7_pop_free(safes, PKCS7_free);
    PKCS12_free(p12);
    if (der) OPENSSL_free(der);
    cred_clear(&enc);
    cred_clear(&mc);
    return finish(rc);
}

/* ---- caller error-queue isolation ----------------------------------------------- */

/* A non-empty caller queue runs the operation on an isolated worker queue. When the
 * scheduler fails, rollback discards whatever the operation produced and reports
 * KS_FAILURE; the operation's own status otherwise stands. */

typedef struct {
    const unsigned char *data;
    size_t len;
    const unsigned long *limits;
    ks_p12_info *info;
    int rc;
} inspect_args;

static void inspect_call(void *p) {
    inspect_args *a = p;
    a->rc = p12_inspect_impl(a->data, a->len, a->limits, a->info);
}

static void inspect_rollback(void *p) {
    inspect_args *a = p;
    if (a->info) memset(a->info, 0, sizeof(*a->info));
    a->rc = KS_FAILURE;
}

int ks_p12_inspect(const unsigned char *data, size_t len, const unsigned long *limits,
                   ks_p12_info *info) {
    inspect_args a = {data, len, limits, info, KS_FAILURE};
    if (k_serialization_error_queue_run(inspect_call, inspect_rollback, &a) != K_ERRQ_STARTED)
        return KS_FAILURE;
    return a.rc;
}

typedef struct {
    const unsigned char *data;
    size_t len;
    const ks_p12_secret *encryption;
    const ks_p12_secret *mac;
    const unsigned long *limits;
    ks_p12_archive **out;
    int rc;
} load_args;

static void load_call(void *p) {
    load_args *a = p;
    a->rc = p12_load_impl(a->data, a->len, a->encryption, a->mac, a->limits, a->out);
}

static void load_rollback(void *p) {
    load_args *a = p;
    if (a->out) {
        ks_p12_archive_free(*a->out);
        *a->out = NULL;
    }
    a->rc = KS_FAILURE;
}

int ks_p12_load(const unsigned char *data, size_t len, const ks_p12_secret *encryption,
                const ks_p12_secret *mac, const unsigned long *limits, ks_p12_archive **out) {
    if (!out) return KS_INVALID;
    load_args a = {data, len, encryption, mac, limits, out, KS_FAILURE};
    *out = NULL;
    if (k_serialization_error_queue_run(load_call, load_rollback, &a) != K_ERRQ_STARTED) {
        load_rollback(&a);
        return KS_FAILURE;
    }
    return a.rc;
}

typedef struct {
    const ks_p12_entry *entries;
    size_t count;
    const ks_p12_export_params *params;
    const ks_p12_secret *encryption;
    const ks_p12_secret *mac;
    const unsigned long *limits;
    ks_p12_bytes *out;
    int rc;
} export_args;

static void export_call(void *p) {
    export_args *a = p;
    a->rc = p12_export_impl(a->entries, a->count, a->params, a->encryption, a->mac, a->limits, a->out);
}

static void export_rollback(void *p) {
    export_args *a = p;
    ks_p12_bytes_free(a->out);
    a->rc = KS_FAILURE;
}

int ks_p12_export(const ks_p12_entry *entries, size_t count, const ks_p12_export_params *params,
                  const ks_p12_secret *encryption, const ks_p12_secret *mac,
                  const unsigned long *limits, ks_p12_bytes *out) {
    if (!out) return KS_INVALID;
    export_args a = {entries, count, params, encryption, mac, limits, out, KS_FAILURE};
    out->data = NULL;
    out->len = 0;
    if (k_serialization_error_queue_run(export_call, export_rollback, &a) != K_ERRQ_STARTED) {
        export_rollback(&a);
        return KS_FAILURE;
    }
    return a.rc;
}
