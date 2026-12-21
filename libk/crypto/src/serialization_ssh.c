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
 * See serialization_ssh.h for the contract.
 */
#define _GNU_SOURCE
#include "serialization_ssh.h"

#include <string.h>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>

#include "serialization_error_queue.h"

/* Vendored OpenBSD bcrypt_pbkdf (src/compat), symbol namespaced by the glue. */
int klang_bcrypt_pbkdf(const char *pass, size_t passlen, const uint8_t *salt,
                       size_t saltlen, uint8_t *key, size_t keylen,
                       unsigned int rounds);

#define ARMOR_BEGIN "-----BEGIN OPENSSH PRIVATE KEY-----"
#define ARMOR_END "-----END OPENSSH PRIVATE KEY-----"
#define AUTH_MAGIC "openssh-key-v1"
#define OUT_MAX ((size_t)16 << 20)
#define BCRYPT_KEY_IV 48u

/* ---------- limits ---------- */

static klang_ssh_limits resolve_limits(const klang_ssh_limits *in)
{
    klang_ssh_limits l = { (size_t)1 << 20, 1024, 256, 4096, 2048, 16384 };
    if (in) {
        if (in->max_input) l.max_input = in->max_input;
        if (in->max_rounds) l.max_rounds = in->max_rounds;
        if (in->max_salt) l.max_salt = in->max_salt;
        if (in->max_password) l.max_password = in->max_password;
        if (in->min_rsa_bits) l.min_rsa_bits = in->min_rsa_bits;
        if (in->max_rsa_bits) l.max_rsa_bits = in->max_rsa_bits;
    }
    return l;
}

void klang_ssh_free(void *buf, size_t len)
{
    if (buf) OPENSSL_clear_free(buf, len);
}

/* ---------- curves ---------- */

typedef struct curve_def {
    const char *ssh_type;
    const char *id;
    const char *ossl;
    const char *alt;
    unsigned int bits;
    size_t point;
} curve_def;

static const curve_def curves[] = {
    { "ecdsa-sha2-nistp256", "nistp256", "prime256v1", "P-256", 256, 65 },
    { "ecdsa-sha2-nistp384", "nistp384", "secp384r1", "P-384", 384, 97 },
    { "ecdsa-sha2-nistp521", "nistp521", "secp521r1", "P-521", 521, 133 },
};
#define CURVE_COUNT (sizeof(curves) / sizeof(curves[0]))

static const char *const RSA_TYPE = "ssh-rsa";
static const char *const ED_TYPE = "ssh-ed25519";

static int str_is(const uint8_t *d, size_t n, const char *s)
{
    return strlen(s) == n && memcmp(d, s, n) == 0;
}

static const curve_def *curve_by_type(const uint8_t *d, size_t n)
{
    size_t i;
    for (i = 0; i < CURVE_COUNT; ++i)
        if (str_is(d, n, curves[i].ssh_type)) return &curves[i];
    return NULL;
}

static const curve_def *curve_by_ossl(const char *name)
{
    size_t i;
    for (i = 0; i < CURVE_COUNT; ++i)
        if (strcmp(name, curves[i].ossl) == 0 || strcmp(name, curves[i].alt) == 0)
            return &curves[i];
    return NULL;
}

/* ---------- writer ---------- */

typedef struct wbuf {
    uint8_t *p;
    size_t len, cap;
    int err;
} wbuf;

static void w_free(wbuf *w)
{
    if (w->p) OPENSSL_clear_free(w->p, w->cap);
    w->p = NULL;
    w->len = w->cap = 0;
}

static void w_put(wbuf *w, const void *d, size_t n)
{
    if (w->err) return;
    if (n > OUT_MAX - w->len) {
        w->err = 1;
        return;
    }
    if (w->len + n > w->cap) {
        size_t nc = w->cap ? w->cap : 256;
        uint8_t *np;
        while (nc < w->len + n) nc *= 2;
        np = OPENSSL_malloc(nc);
        if (!np) {
            w->err = 1;
            return;
        }
        if (w->p) {
            memcpy(np, w->p, w->len);
            OPENSSL_clear_free(w->p, w->cap);
        }
        w->p = np;
        w->cap = nc;
    }
    if (n) memcpy(w->p + w->len, d, n);
    w->len += n;
}

static void w_u32(wbuf *w, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    w_put(w, b, 4);
}

static void w_str(wbuf *w, const void *d, size_t n)
{
    if (n > UINT32_MAX) {
        w->err = 1;
        return;
    }
    w_u32(w, (uint32_t)n);
    w_put(w, d, n);
}

static void w_cstr(wbuf *w, const char *s) { w_str(w, s, strlen(s)); }

static void w_bn(wbuf *w, const BIGNUM *bn)
{
    int len = BN_num_bytes(bn);
    uint8_t *tmp = OPENSSL_malloc((size_t)len + 1);
    if (!tmp) {
        w->err = 1;
        return;
    }
    tmp[0] = 0;
    BN_bn2bin(bn, tmp + 1);
    if (len > 0 && (tmp[1] & 0x80))
        w_str(w, tmp, (size_t)len + 1);
    else
        w_str(w, tmp + 1, (size_t)len);
    OPENSSL_clear_free(tmp, (size_t)len + 1);
}

/* ---------- reader ---------- */

typedef struct rbuf {
    const uint8_t *p;
    size_t len, pos;
} rbuf;

static int r_u32(rbuf *r, uint32_t *v)
{
    if (r->len - r->pos < 4) return -1;
    *v = ((uint32_t)r->p[r->pos] << 24) | ((uint32_t)r->p[r->pos + 1] << 16) |
         ((uint32_t)r->p[r->pos + 2] << 8) | (uint32_t)r->p[r->pos + 3];
    r->pos += 4;
    return 0;
}

static int r_str(rbuf *r, const uint8_t **d, size_t *n)
{
    uint32_t l;
    if (r_u32(r, &l) != 0 || r->len - r->pos < l) return -1;
    *d = r->p + r->pos;
    *n = l;
    r->pos += l;
    return 0;
}

/* Strict non-negative canonical mpint. */
static int r_mpint(rbuf *r, BIGNUM **bn)
{
    const uint8_t *d;
    size_t n;
    if (r_str(r, &d, &n) != 0) return -1;
    if (n > 0) {
        if (d[0] & 0x80) return -1;
        if (d[0] == 0 && (n == 1 || !(d[1] & 0x80))) return -1;
    }
    *bn = BN_bin2bn(d, (int)n, NULL);
    return *bn ? 0 : -2;
}

static int r_done(const rbuf *r) { return r->pos == r->len; }

/* ---------- base64 ---------- */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_val(uint8_t c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static void b64_enc(const uint8_t *in, size_t n, char *out)
{
    size_t i;
    for (i = 0; i + 2 < n; i += 3) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        *out++ = B64[v >> 18];
        *out++ = B64[(v >> 12) & 63];
        *out++ = B64[(v >> 6) & 63];
        *out++ = B64[v & 63];
    }
    if (n - i == 1) {
        uint32_t v = (uint32_t)in[i] << 16;
        *out++ = B64[v >> 18];
        *out++ = B64[(v >> 12) & 63];
        *out++ = '=';
        *out++ = '=';
    } else if (n - i == 2) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        *out++ = B64[v >> 18];
        *out++ = B64[(v >> 12) & 63];
        *out++ = B64[(v >> 6) & 63];
        *out++ = '=';
    }
}

/* Strict decoder: canonical padding and zero trailing bits; optional CR/LF skipping. */
static int b64_dec(const uint8_t *in, size_t n, int skip_nl, uint8_t **out, size_t *outn)
{
    uint8_t *buf = OPENSSL_malloc(n / 4 * 3 + 4);
    size_t i, data = 0, pad = 0, o = 0;
    uint32_t acc = 0;
    unsigned int bits = 0;
    if (!buf) return KLANG_SSH_MEMORY;
    for (i = 0; i < n; ++i) {
        int v;
        if (skip_nl && (in[i] == '\n' || in[i] == '\r')) continue;
        if (in[i] == '=') {
            ++pad;
            continue;
        }
        v = b64_val(in[i]);
        if (v < 0 || pad) goto bad;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        ++data;
        if (bits >= 8) {
            bits -= 8;
            buf[o++] = (uint8_t)(acc >> bits);
            acc &= (1u << bits) - 1u;
        }
    }
    if (data % 4 == 1 || pad != (4 - data % 4) % 4 || acc != 0) goto bad;
    *out = buf;
    *outn = o;
    return KLANG_SSH_OK;
bad:
    OPENSSL_clear_free(buf, n / 4 * 3 + 4);
    return KLANG_SSH_INVALID;
}

/* ---------- OpenSSL helpers ---------- */

static int pkey_build(const char *name, int selection, OSSL_PARAM_BLD *bld, EVP_PKEY **out)
{
    OSSL_PARAM *params = OSSL_PARAM_BLD_to_param(bld);
    EVP_PKEY_CTX *ctx;
    EVP_PKEY *k = NULL;
    int rc = KLANG_SSH_KEY_REJECTED;
    if (!params) return KLANG_SSH_OPENSSL;
    ctx = EVP_PKEY_CTX_new_from_name(NULL, name, NULL);
    if (!ctx) {
        OSSL_PARAM_free(params);
        return KLANG_SSH_OPENSSL;
    }
    if (EVP_PKEY_fromdata_init(ctx) == 1 && EVP_PKEY_fromdata(ctx, &k, selection, params) == 1) {
        EVP_PKEY_CTX *chk = EVP_PKEY_CTX_new_from_pkey(NULL, k, NULL);
        int ok = 0;
        if (chk) {
            ok = (selection == EVP_PKEY_KEYPAIR) ? EVP_PKEY_check(chk) : EVP_PKEY_public_check(chk);
            EVP_PKEY_CTX_free(chk);
        }
        if (ok == 1) {
            *out = k;
            k = NULL;
            rc = KLANG_SSH_OK;
        }
    }
    EVP_PKEY_free(k);
    EVP_PKEY_CTX_free(ctx);
    OSSL_PARAM_free(params);
    return rc;
}

static int get_bn(EVP_PKEY *k, const char *name, BIGNUM **bn)
{
    *bn = NULL;
    return EVP_PKEY_get_bn_param(k, name, bn) == 1 && *bn ? 0 : -1;
}

static int rsa_bits_ok(const BIGNUM *n, const klang_ssh_limits *L)
{
    int b = BN_num_bits(n);
    return b >= (int)L->min_rsa_bits && b <= (int)L->max_rsa_bits;
}

/* ---------- public blob -> key ---------- */

static int pub_from_blob(const uint8_t *b, size_t n, const klang_ssh_limits *L,
                         EVP_PKEY **out, klang_ssh_info *info)
{
    rbuf r = { b, n, 0 };
    const uint8_t *t;
    size_t tn;
    EVP_PKEY *k = NULL;
    klang_ssh_info inf;
    int rc;

    memset(&inf, 0, sizeof inf);
    if (r_str(&r, &t, &tn) != 0) return KLANG_SSH_INVALID;

    if (str_is(t, tn, RSA_TYPE)) {
        BIGNUM *e = NULL, *m = NULL;
        OSSL_PARAM_BLD *bld = NULL;
        int a = r_mpint(&r, &e);
        int c = a == 0 ? r_mpint(&r, &m) : a;
        if (c != 0 || !r_done(&r)) {
            rc = c == -2 ? KLANG_SSH_MEMORY : KLANG_SSH_INVALID;
        } else if (!rsa_bits_ok(m, L)) {
            rc = KLANG_SSH_LIMIT;
        } else if (!BN_is_odd(e) || BN_num_bits(e) < 2 || BN_cmp(e, m) >= 0 || !BN_is_odd(m)) {
            rc = KLANG_SSH_INVALID;
        } else if (!(bld = OSSL_PARAM_BLD_new()) ||
                   !OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_N, m) ||
                   !OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_E, e)) {
            rc = KLANG_SSH_OPENSSL;
        } else {
            rc = pkey_build("RSA", EVP_PKEY_PUBLIC_KEY, bld, &k);
            inf.key_type = KLANG_SSH_RSA;
            inf.bits = (unsigned int)BN_num_bits(m);
        }
        OSSL_PARAM_BLD_free(bld);
        BN_free(e);
        BN_free(m);
    } else if (str_is(t, tn, ED_TYPE)) {
        const uint8_t *pk;
        size_t pn;
        if (r_str(&r, &pk, &pn) != 0 || pn != 32 || !r_done(&r)) {
            rc = KLANG_SSH_INVALID;
        } else {
            k = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pk, pn);
            rc = k ? KLANG_SSH_OK : KLANG_SSH_KEY_REJECTED;
            inf.key_type = KLANG_SSH_ED25519;
            inf.bits = 256;
        }
    } else if (curve_by_type(t, tn)) {
        const curve_def *cv = curve_by_type(t, tn);
        const uint8_t *id, *q;
        size_t idn, qn;
        OSSL_PARAM_BLD *bld = NULL;
        if (r_str(&r, &id, &idn) != 0 || r_str(&r, &q, &qn) != 0 || !r_done(&r) ||
            !str_is(id, idn, cv->id) || qn != cv->point || q[0] != 4) {
            rc = KLANG_SSH_INVALID;
        } else if (!(bld = OSSL_PARAM_BLD_new()) ||
                   !OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, cv->ossl, 0) ||
                   !OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, q, qn)) {
            rc = KLANG_SSH_OPENSSL;
        } else {
            rc = pkey_build("EC", EVP_PKEY_PUBLIC_KEY, bld, &k);
            inf.key_type = KLANG_SSH_ECDSA;
            inf.bits = cv->bits;
        }
        OSSL_PARAM_BLD_free(bld);
    } else {
        return KLANG_SSH_UNSUPPORTED;
    }

    if (rc != KLANG_SSH_OK) {
        EVP_PKEY_free(k);
        return rc;
    }
    if (info) *info = inf;
    if (out)
        *out = k;
    else
        EVP_PKEY_free(k);
    return KLANG_SSH_OK;
}

/* ---------- key -> public blob ---------- */

static int pkey_kind(EVP_PKEY *k)
{
    if (EVP_PKEY_is_a(k, "RSA")) return KLANG_SSH_RSA;
    if (EVP_PKEY_is_a(k, "EC")) return KLANG_SSH_ECDSA;
    if (EVP_PKEY_is_a(k, "ED25519")) return KLANG_SSH_ED25519;
    return 0;
}

static int blob_from_pkey(EVP_PKEY *k, const klang_ssh_limits *L, wbuf *w, int *kind,
                          const curve_def **cvout)
{
    int kd = pkey_kind(k);
    if (!kd) return KLANG_SSH_UNSUPPORTED;
    *kind = kd;
    *cvout = NULL;
    if (kd == KLANG_SSH_RSA) {
        BIGNUM *n = NULL, *e = NULL;
        int rc = KLANG_SSH_OK;
        if (get_bn(k, OSSL_PKEY_PARAM_RSA_N, &n) != 0 || get_bn(k, OSSL_PKEY_PARAM_RSA_E, &e) != 0)
            rc = KLANG_SSH_OPENSSL;
        else if (!rsa_bits_ok(n, L))
            rc = KLANG_SSH_LIMIT;
        else {
            w_cstr(w, RSA_TYPE);
            w_bn(w, e);
            w_bn(w, n);
        }
        BN_free(n);
        BN_free(e);
        return rc;
    }
    if (kd == KLANG_SSH_ED25519) {
        uint8_t pk[32];
        size_t pn = sizeof pk;
        if (EVP_PKEY_get_raw_public_key(k, pk, &pn) != 1 || pn != 32) return KLANG_SSH_OPENSSL;
        w_cstr(w, ED_TYPE);
        w_str(w, pk, pn);
        return KLANG_SSH_OK;
    } else {
        char name[64];
        uint8_t q[160];
        size_t nl = 0, ql = 0;
        const curve_def *cv;
        if (EVP_PKEY_get_utf8_string_param(k, OSSL_PKEY_PARAM_GROUP_NAME, name, sizeof name, &nl) != 1)
            return KLANG_SSH_UNSUPPORTED;
        cv = curve_by_ossl(name);
        if (!cv) return KLANG_SSH_UNSUPPORTED;
        if (EVP_PKEY_get_octet_string_param(k, OSSL_PKEY_PARAM_PUB_KEY, q, sizeof q, &ql) != 1)
            return KLANG_SSH_OPENSSL;
        if (ql != cv->point || q[0] != 4) return KLANG_SSH_UNSUPPORTED;
        w_cstr(w, cv->ssh_type);
        w_cstr(w, cv->id);
        w_str(w, q, ql);
        *cvout = cv;
        return KLANG_SSH_OK;
    }
}

static const char *type_name(int kind, const curve_def *cv)
{
    if (kind == KLANG_SSH_RSA) return RSA_TYPE;
    if (kind == KLANG_SSH_ED25519) return ED_TYPE;
    return cv->ssh_type;
}

/* ---------- private section: reading ---------- */

static int rsa_read_priv(rbuf *r, const klang_ssh_limits *L, EVP_PKEY **out)
{
    BIGNUM *n = NULL, *e = NULL, *d = NULL, *iqmp = NULL, *p = NULL, *q = NULL;
    BIGNUM *p1 = NULL, *q1 = NULL, *dmp1 = NULL, *dq1 = NULL, *prod = NULL;
    BN_CTX *bc = NULL;
    OSSL_PARAM_BLD *bld = NULL;
    int rc = KLANG_SSH_INVALID;
    int rd;

    if ((rd = r_mpint(r, &n)) != 0 || (rd = r_mpint(r, &e)) != 0 || (rd = r_mpint(r, &d)) != 0 ||
        (rd = r_mpint(r, &iqmp)) != 0 || (rd = r_mpint(r, &p)) != 0 || (rd = r_mpint(r, &q)) != 0) {
        rc = rd == -2 ? KLANG_SSH_MEMORY : KLANG_SSH_INVALID;
        goto done;
    }
    if (!rsa_bits_ok(n, L)) {
        rc = KLANG_SSH_LIMIT;
        goto done;
    }
    bc = BN_CTX_secure_new();
    p1 = BN_secure_new();
    q1 = BN_secure_new();
    dmp1 = BN_secure_new();
    dq1 = BN_secure_new();
    prod = BN_new();
    if (!bc || !p1 || !q1 || !dmp1 || !dq1 || !prod) {
        rc = KLANG_SSH_OPENSSL;
        goto done;
    }
    if (BN_is_zero(p) || BN_is_zero(q) || BN_is_one(p) || BN_is_one(q) || !BN_mul(prod, p, q, bc) ||
        BN_cmp(prod, n) != 0 || BN_cmp(d, n) >= 0 || BN_cmp(iqmp, p) >= 0) {
        rc = KLANG_SSH_MISMATCH;
        goto done;
    }
    if (!BN_sub(p1, p, BN_value_one()) || !BN_sub(q1, q, BN_value_one()) ||
        !BN_mod(dmp1, d, p1, bc) || !BN_mod(dq1, d, q1, bc)) {
        rc = KLANG_SSH_OPENSSL;
        goto done;
    }
    if (!(bld = OSSL_PARAM_BLD_new()) || !OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_N, n) ||
        !OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_E, e) ||
        !OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_D, d) ||
        !OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_FACTOR1, p) ||
        !OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_FACTOR2, q) ||
        !OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_EXPONENT1, dmp1) ||
        !OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_EXPONENT2, dq1) ||
        !OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_COEFFICIENT1, iqmp)) {
        rc = KLANG_SSH_OPENSSL;
        goto done;
    }
    rc = pkey_build("RSA", EVP_PKEY_KEYPAIR, bld, out);
done:
    OSSL_PARAM_BLD_free(bld);
    BN_clear_free(n);
    BN_clear_free(e);
    BN_clear_free(d);
    BN_clear_free(iqmp);
    BN_clear_free(p);
    BN_clear_free(q);
    BN_clear_free(p1);
    BN_clear_free(q1);
    BN_clear_free(dmp1);
    BN_clear_free(dq1);
    BN_clear_free(prod);
    BN_CTX_free(bc);
    return rc;
}

static int ec_read_priv(rbuf *r, const curve_def *cv, EVP_PKEY **out)
{
    const uint8_t *id, *q;
    size_t idn, qn;
    BIGNUM *d = NULL;
    OSSL_PARAM_BLD *bld = NULL;
    int rc, rd;

    if (r_str(r, &id, &idn) != 0 || r_str(r, &q, &qn) != 0) return KLANG_SSH_INVALID;
    if (!str_is(id, idn, cv->id) || qn != cv->point || q[0] != 4) return KLANG_SSH_INVALID;
    if ((rd = r_mpint(r, &d)) != 0) return rd == -2 ? KLANG_SSH_MEMORY : KLANG_SSH_INVALID;
    if (!(bld = OSSL_PARAM_BLD_new()) ||
        !OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, cv->ossl, 0) ||
        !OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, q, qn) ||
        !OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_PRIV_KEY, d))
        rc = KLANG_SSH_OPENSSL;
    else
        rc = pkey_build("EC", EVP_PKEY_KEYPAIR, bld, out);
    OSSL_PARAM_BLD_free(bld);
    BN_clear_free(d);
    return rc;
}

static int ed_read_priv(rbuf *r, EVP_PKEY **out)
{
    const uint8_t *pk, *sk;
    size_t pn, sn;
    uint8_t derived[32];
    size_t dn = sizeof derived;
    EVP_PKEY *k;

    if (r_str(r, &pk, &pn) != 0 || r_str(r, &sk, &sn) != 0 || pn != 32 || sn != 64)
        return KLANG_SSH_INVALID;
    if (memcmp(sk + 32, pk, 32) != 0) return KLANG_SSH_MISMATCH;
    k = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, sk, 32);
    if (!k) return KLANG_SSH_KEY_REJECTED;
    if (EVP_PKEY_get_raw_public_key(k, derived, &dn) != 1 || dn != 32) {
        EVP_PKEY_free(k);
        return KLANG_SSH_OPENSSL;
    }
    if (CRYPTO_memcmp(derived, pk, 32) != 0) {
        EVP_PKEY_free(k);
        return KLANG_SSH_MISMATCH;
    }
    *out = k;
    return KLANG_SSH_OK;
}

static int parse_private_section(const uint8_t *s, size_t n, const klang_ssh_limits *L,
                                 const uint8_t *pubblob, size_t publen, size_t block,
                                 EVP_PKEY **priv, uint8_t **comment, size_t *comment_len)
{
    rbuf r = { s, n, 0 };
    rbuf pr = { pubblob, publen, 0 };
    uint32_t c1, c2;
    const uint8_t *t, *pt, *cm;
    size_t tn, ptn, cn, i, pad;
    EVP_PKEY *k = NULL;
    wbuf w = { NULL, 0, 0, 0 };
    int rc, kind;
    const curve_def *cv, *cv2;

    if (r_u32(&r, &c1) != 0 || r_u32(&r, &c2) != 0 || c1 != c2) return KLANG_SSH_INVALID;
    if (r_str(&r, &t, &tn) != 0 || r_str(&pr, &pt, &ptn) != 0 || tn != ptn || memcmp(t, pt, tn) != 0)
        return KLANG_SSH_MISMATCH;

    if (str_is(t, tn, RSA_TYPE))
        rc = rsa_read_priv(&r, L, &k);
    else if (str_is(t, tn, ED_TYPE))
        rc = ed_read_priv(&r, &k);
    else if ((cv = curve_by_type(t, tn)) != NULL)
        rc = ec_read_priv(&r, cv, &k);
    else
        return KLANG_SSH_UNSUPPORTED;
    if (rc != KLANG_SSH_OK) return rc;

    if (r_str(&r, &cm, &cn) != 0) {
        rc = KLANG_SSH_INVALID;
        goto fail;
    }
    pad = n - r.pos;
    if (pad >= block) {
        rc = KLANG_SSH_INVALID;
        goto fail;
    }
    for (i = 0; i < pad; ++i)
        if (s[r.pos + i] != (uint8_t)(i + 1)) {
            rc = KLANG_SSH_INVALID;
            goto fail;
        }

    /* The private key must reproduce exactly the advertised public blob. */
    rc = blob_from_pkey(k, L, &w, &kind, &cv2);
    if (rc == KLANG_SSH_OK && (w.err || w.len != publen || memcmp(w.p, pubblob, publen) != 0))
        rc = w.err ? KLANG_SSH_MEMORY : KLANG_SSH_MISMATCH;
    w_free(&w);
    if (rc != KLANG_SSH_OK) goto fail;

    if (comment) {
        *comment = cn ? OPENSSL_memdup(cm, cn) : NULL;
        if (cn && !*comment) {
            rc = KLANG_SSH_MEMORY;
            goto fail;
        }
        *comment_len = cn;
    }
    *priv = k;
    return KLANG_SSH_OK;
fail:
    EVP_PKEY_free(k);
    return rc;
}

/* ---------- container ---------- */

typedef struct cont {
    int cipher, kdf;
    uint32_t rounds, salt_len;
    const uint8_t *salt;
    const uint8_t *pub;
    size_t publen;
    const uint8_t *sec;
    size_t seclen;
} cont;

static int parse_container(const uint8_t *b, size_t n, const klang_ssh_limits *L, cont *c)
{
    rbuf r = { b, n, 0 };
    const uint8_t *cn, *kn, *ko;
    size_t cnl, knl, kol;
    uint32_t nkeys;
    size_t block;

    memset(c, 0, sizeof *c);
    if (n < sizeof AUTH_MAGIC || memcmp(b, AUTH_MAGIC, sizeof AUTH_MAGIC) != 0) return KLANG_SSH_INVALID;
    r.pos = sizeof AUTH_MAGIC;
    if (r_str(&r, &cn, &cnl) != 0 || r_str(&r, &kn, &knl) != 0 || r_str(&r, &ko, &kol) != 0 ||
        r_u32(&r, &nkeys) != 0)
        return KLANG_SSH_INVALID;

    if (str_is(cn, cnl, "none"))
        c->cipher = KLANG_SSH_CIPHER_NONE;
    else if (str_is(cn, cnl, "aes256-ctr"))
        c->cipher = KLANG_SSH_CIPHER_AES256_CTR;
    else
        return KLANG_SSH_UNSUPPORTED;

    if (str_is(kn, knl, "none")) {
        if (kol != 0) return KLANG_SSH_INVALID;
        c->kdf = KLANG_SSH_KDF_NONE;
    } else if (str_is(kn, knl, "bcrypt")) {
        rbuf o = { ko, kol, 0 };
        size_t sl;
        c->kdf = KLANG_SSH_KDF_BCRYPT;
        if (r_str(&o, &c->salt, &sl) != 0 || r_u32(&o, &c->rounds) != 0 || !r_done(&o))
            return KLANG_SSH_INVALID;
        if (sl < 8 || sl > L->max_salt || c->rounds < 1 || c->rounds > L->max_rounds)
            return KLANG_SSH_LIMIT;
        c->salt_len = (uint32_t)sl;
    } else {
        return KLANG_SSH_UNSUPPORTED;
    }
    if ((c->cipher == KLANG_SSH_CIPHER_NONE) != (c->kdf == KLANG_SSH_KDF_NONE))
        return KLANG_SSH_UNSUPPORTED;

    if (nkeys != 1) return nkeys == 0 ? KLANG_SSH_INVALID : KLANG_SSH_UNSUPPORTED;
    if (r_str(&r, &c->pub, &c->publen) != 0 || r_str(&r, &c->sec, &c->seclen) != 0 || !r_done(&r))
        return KLANG_SSH_INVALID;
    block = c->cipher == KLANG_SSH_CIPHER_NONE ? 8 : 16;
    if (c->seclen == 0 || c->seclen % block != 0) return KLANG_SSH_INVALID;
    return KLANG_SSH_OK;
}

static int unarmor(const uint8_t *in, size_t n, const klang_ssh_limits *L, uint8_t **bin, size_t *binn)
{
    const uint8_t *p = in, *end = in + n, *footer, *body;
    size_t bl = sizeof ARMOR_BEGIN - 1, el = sizeof ARMOR_END - 1;
    if (n > L->max_input) return KLANG_SSH_LIMIT;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
    if ((size_t)(end - p) < bl || memcmp(p, ARMOR_BEGIN, bl) != 0) return KLANG_SSH_INVALID;
    body = p + bl;
    footer = memmem(body, (size_t)(end - body), ARMOR_END, el);
    if (!footer) return KLANG_SSH_INVALID;
    for (p = footer + el; p < end; ++p)
        if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') return KLANG_SSH_INVALID;
    return b64_dec(body, (size_t)(footer - body), 1, bin, binn);
}

/* ---------- cipher ---------- */

static int derive_and_decrypt(const cont *c, const uint8_t *pw, size_t pwl, uint8_t *out)
{
    uint8_t kiv[BCRYPT_KEY_IV];
    EVP_CIPHER_CTX *ctx;
    int outl = 0, finl = 0, rc = KLANG_SSH_OPENSSL;

    if (klang_bcrypt_pbkdf((const char *)pw, pwl, c->salt, c->salt_len, kiv, sizeof kiv, c->rounds) != 0)
        return KLANG_SSH_KDF;
    ctx = EVP_CIPHER_CTX_new();
    if (ctx && EVP_DecryptInit_ex(ctx, EVP_aes_256_ctr(), NULL, kiv, kiv + 32) == 1 &&
        EVP_DecryptUpdate(ctx, out, &outl, c->sec, (int)c->seclen) == 1 &&
        EVP_DecryptFinal_ex(ctx, out + outl, &finl) == 1 && (size_t)(outl + finl) == c->seclen)
        rc = KLANG_SSH_OK;
    EVP_CIPHER_CTX_free(ctx);
    OPENSSL_cleanse(kiv, sizeof kiv);
    return rc;
}

/* ---------- public API: public keys ---------- */

static int is_ws(uint8_t c) { return c == ' ' || c == '\t'; }

static int public_parse_text_impl(const uint8_t *in, size_t len, const klang_ssh_limits *L,
                                  EVP_PKEY **pkey, klang_ssh_info *info, uint8_t **comment,
                                  size_t *comment_len)
{
    const uint8_t *p = in, *end, *line_end, *t, *tok, *b64, *cm;
    size_t tn, bn, cn;
    uint8_t *blob = NULL;
    size_t blobn = 0;
    rbuf r;
    const uint8_t *bt;
    size_t btn;
    EVP_PKEY *k = NULL;
    int rc;

    if (!in || len == 0) return KLANG_SSH_ARGUMENT;
    if (len > L->max_input) return KLANG_SSH_LIMIT;
    end = in + len;
    while (p < end && is_ws(*p)) ++p;
    line_end = memchr(p, '\n', (size_t)(end - p));
    if (!line_end) line_end = end;
    {
        const uint8_t *q;
        for (q = line_end; q < end; ++q)
            if (!is_ws(*q) && *q != '\n' && *q != '\r') return KLANG_SSH_INVALID;
    }
    end = line_end;
    while (end > p && (end[-1] == '\r' || is_ws(end[-1]))) --end;
    if (memchr(p, 0, (size_t)(end - p))) return KLANG_SSH_INVALID;

    t = p;
    while (p < end && !is_ws(*p)) ++p;
    tn = (size_t)(p - t);
    while (p < end && is_ws(*p)) ++p;
    b64 = p;
    while (p < end && !is_ws(*p)) ++p;
    bn = (size_t)(p - b64);
    while (p < end && is_ws(*p)) ++p;
    cm = p;
    cn = (size_t)(end - p);
    tok = t;
    if (tn == 0 || bn == 0) return KLANG_SSH_INVALID;
    if (!str_is(tok, tn, RSA_TYPE) && !str_is(tok, tn, ED_TYPE) && !curve_by_type(tok, tn))
        return KLANG_SSH_UNSUPPORTED;

    rc = b64_dec(b64, bn, 0, &blob, &blobn);
    if (rc != KLANG_SSH_OK) return rc;
    r.p = blob;
    r.len = blobn;
    r.pos = 0;
    if (r_str(&r, &bt, &btn) != 0 || btn != tn || memcmp(bt, tok, tn) != 0) {
        rc = KLANG_SSH_INVALID;
        goto done;
    }
    rc = pub_from_blob(blob, blobn, L, &k, info);
    if (rc != KLANG_SSH_OK) goto done;
    if (comment) {
        *comment = cn ? OPENSSL_memdup(cm, cn) : NULL;
        if (cn && !*comment) {
            rc = KLANG_SSH_MEMORY;
            goto done;
        }
        *comment_len = cn;
    }
    if (pkey) {
        *pkey = k;
        k = NULL;
    }
done:
    EVP_PKEY_free(k);
    OPENSSL_clear_free(blob, blobn);
    return rc;
}

static int public_parse_text_entry(const uint8_t *in, size_t len, const klang_ssh_limits *limits,
                                EVP_PKEY **pkey, klang_ssh_info *info, uint8_t **comment,
                                size_t *comment_len)
{
    klang_ssh_limits L = resolve_limits(limits);
    int rc;
    if (pkey) *pkey = NULL;
    if (info) memset(info, 0, sizeof *info);
    if (comment) *comment = NULL;
    if (comment_len) *comment_len = 0;
    if (comment && !comment_len) return KLANG_SSH_ARGUMENT;
    rc = public_parse_text_impl(in, len, &L, pkey, info, comment, comment_len);
    if (rc != KLANG_SSH_OK && info) memset(info, 0, sizeof *info);
    return rc;
}

static int public_parse_blob_entry(const uint8_t *in, size_t len, const klang_ssh_limits *limits,
                                EVP_PKEY **pkey, klang_ssh_info *info)
{
    klang_ssh_limits L = resolve_limits(limits);
    int rc;
    if (pkey) *pkey = NULL;
    if (info) memset(info, 0, sizeof *info);
    if (!in || len == 0) return KLANG_SSH_ARGUMENT;
    if (len > L.max_input) return KLANG_SSH_LIMIT;
    rc = pub_from_blob(in, len, &L, pkey, info);
    if (rc != KLANG_SSH_OK && info) memset(info, 0, sizeof *info);
    return rc;
}

static int public_encode_entry(EVP_PKEY *pkey, int text, const uint8_t *comment, size_t comment_len,
                            const klang_ssh_limits *limits, uint8_t **out, size_t *out_len)
{
    klang_ssh_limits L = resolve_limits(limits);
    wbuf w = { NULL, 0, 0, 0 };
    uint8_t *res = NULL;
    size_t reslen = 0, i;
    int rc, kind = 0;
    const curve_def *cv = NULL;

    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!pkey || !out || !out_len || (comment_len && !comment)) return KLANG_SSH_ARGUMENT;
    for (i = 0; i < comment_len; ++i)
        if (comment[i] == 0 || comment[i] == '\r' || comment[i] == '\n') return KLANG_SSH_ARGUMENT;

    rc = blob_from_pkey(pkey, &L, &w, &kind, &cv);
    if (rc == KLANG_SSH_OK && w.err) rc = KLANG_SSH_MEMORY;
    if (rc == KLANG_SSH_OK) {
        if (!text) {
            res = w.p;
            reslen = w.len;
            w.p = NULL;
            w.cap = 0;
        } else {
            const char *tn = type_name(kind, cv);
            size_t tl = strlen(tn), b64l = (w.len + 2) / 3 * 4;
            reslen = tl + 1 + b64l + (comment_len ? 1 + comment_len : 0);
            res = OPENSSL_malloc(reslen);
            if (!res) {
                rc = KLANG_SSH_MEMORY;
            } else {
                memcpy(res, tn, tl);
                res[tl] = ' ';
                b64_enc(w.p, w.len, (char *)res + tl + 1);
                if (comment_len) {
                    res[tl + 1 + b64l] = ' ';
                    memcpy(res + tl + 2 + b64l, comment, comment_len);
                }
            }
        }
    }
    w_free(&w);
    if (rc == KLANG_SSH_OK) {
        *out = res;
        *out_len = reslen;
    }
    return rc;
}

/* ---------- public API: private files ---------- */

static void fill_info(klang_ssh_info *info, const cont *c)
{
    info->encrypted = c->cipher != KLANG_SSH_CIPHER_NONE;
    info->cipher = c->cipher;
    info->kdf = c->kdf;
    info->rounds = c->rounds;
    info->salt_len = c->salt_len;
}

static int private_inspect_entry(const uint8_t *in, size_t len, const klang_ssh_limits *limits,
                              klang_ssh_info *info, EVP_PKEY **pub)
{
    klang_ssh_limits L = resolve_limits(limits);
    uint8_t *bin = NULL;
    size_t binn = 0;
    cont c;
    klang_ssh_info inf;
    int rc;

    if (info) memset(info, 0, sizeof *info);
    if (pub) *pub = NULL;
    if (!in || len == 0) return KLANG_SSH_ARGUMENT;
    rc = unarmor(in, len, &L, &bin, &binn);
    if (rc == KLANG_SSH_OK) rc = parse_container(bin, binn, &L, &c);
    if (rc == KLANG_SSH_OK) rc = pub_from_blob(c.pub, c.publen, &L, pub, &inf);
    if (rc == KLANG_SSH_OK && info) {
        *info = inf;
        fill_info(info, &c);
    }
    OPENSSL_clear_free(bin, binn);
    return rc;
}

static int private_decode_entry(const uint8_t *in, size_t len, const uint8_t *password,
                             size_t password_len, const klang_ssh_limits *limits, EVP_PKEY **priv,
                             EVP_PKEY **pub, uint8_t **comment, size_t *comment_len,
                             klang_ssh_info *info)
{
    klang_ssh_limits L = resolve_limits(limits);
    uint8_t *bin = NULL, *sec = NULL;
    size_t binn = 0, secn = 0;
    cont c;
    klang_ssh_info inf;
    EVP_PKEY *pk = NULL, *pb = NULL;
    uint8_t *cm = NULL;
    size_t cml = 0;
    int rc;

    if (priv) *priv = NULL;
    if (pub) *pub = NULL;
    if (comment) *comment = NULL;
    if (comment_len) *comment_len = 0;
    if (info) memset(info, 0, sizeof *info);
    if (!in || len == 0 || (comment && !comment_len) || !priv) return KLANG_SSH_ARGUMENT;

    rc = unarmor(in, len, &L, &bin, &binn);
    if (rc == KLANG_SSH_OK) rc = parse_container(bin, binn, &L, &c);
    if (rc == KLANG_SSH_OK) rc = pub_from_blob(c.pub, c.publen, &L, &pb, &inf);
    if (rc != KLANG_SSH_OK) goto done;

    secn = c.seclen;
    sec = OPENSSL_malloc(secn);
    if (!sec) {
        rc = KLANG_SSH_MEMORY;
        goto done;
    }
    if (c.cipher == KLANG_SSH_CIPHER_NONE) {
        memcpy(sec, c.sec, secn);
    } else {
        if (!password) {
            rc = KLANG_SSH_NEED_PASSWORD;
            goto done;
        }
        if (password_len == 0) {
            rc = KLANG_SSH_ARGUMENT;
            goto done;
        }
        if (password_len > L.max_password) {
            rc = KLANG_SSH_LIMIT;
            goto done;
        }
        rc = derive_and_decrypt(&c, password, password_len, sec);
        if (rc != KLANG_SSH_OK) goto done;
    }
    rc = parse_private_section(sec, secn, &L, c.pub, c.publen,
                               c.cipher == KLANG_SSH_CIPHER_NONE ? 8 : 16, &pk, &cm, &cml);
    if (rc != KLANG_SSH_OK && c.cipher != KLANG_SSH_CIPHER_NONE && rc != KLANG_SSH_OPENSSL &&
        rc != KLANG_SSH_MEMORY)
        rc = KLANG_SSH_AUTH;
done:
    OPENSSL_clear_free(sec, secn);
    OPENSSL_clear_free(bin, binn);
    if (rc == KLANG_SSH_OK) {
        *priv = pk;
        if (pub)
            *pub = pb;
        else
            EVP_PKEY_free(pb);
        if (comment) {
            *comment = cm;
            *comment_len = cml;
        } else {
            klang_ssh_free(cm, cml);
        }
        if (info) {
            *info = inf;
            fill_info(info, &c);
        }
    } else {
        EVP_PKEY_free(pk);
        EVP_PKEY_free(pb);
        klang_ssh_free(cm, cml);
    }
    return rc;
}

/* ---------- private section: writing ---------- */

static int write_private_fields(EVP_PKEY *k, int kind, const curve_def *cv, wbuf *w)
{
    if (kind == KLANG_SSH_RSA) {
        static const char *const names[] = { OSSL_PKEY_PARAM_RSA_N, OSSL_PKEY_PARAM_RSA_E,
                                             OSSL_PKEY_PARAM_RSA_D, OSSL_PKEY_PARAM_RSA_COEFFICIENT1,
                                             OSSL_PKEY_PARAM_RSA_FACTOR1, OSSL_PKEY_PARAM_RSA_FACTOR2 };
        size_t i;
        for (i = 0; i < 6; ++i) {
            BIGNUM *bn;
            if (get_bn(k, names[i], &bn) != 0) return i >= 2 ? KLANG_SSH_NOT_PRIVATE : KLANG_SSH_OPENSSL;
            w_bn(w, bn);
            BN_clear_free(bn);
        }
        return KLANG_SSH_OK;
    }
    if (kind == KLANG_SSH_ED25519) {
        uint8_t pk[32], sk[64];
        size_t pn = sizeof pk, sn = 32;
        if (EVP_PKEY_get_raw_public_key(k, pk, &pn) != 1 || pn != 32) return KLANG_SSH_OPENSSL;
        if (EVP_PKEY_get_raw_private_key(k, sk, &sn) != 1 || sn != 32) return KLANG_SSH_NOT_PRIVATE;
        memcpy(sk + 32, pk, 32);
        w_str(w, pk, 32);
        w_str(w, sk, 64);
        OPENSSL_cleanse(sk, sizeof sk);
        return KLANG_SSH_OK;
    } else {
        uint8_t q[160];
        size_t ql = 0;
        BIGNUM *d;
        if (EVP_PKEY_get_octet_string_param(k, OSSL_PKEY_PARAM_PUB_KEY, q, sizeof q, &ql) != 1)
            return KLANG_SSH_OPENSSL;
        if (get_bn(k, OSSL_PKEY_PARAM_PRIV_KEY, &d) != 0) return KLANG_SSH_NOT_PRIVATE;
        w_cstr(w, cv->id);
        w_str(w, q, ql);
        w_bn(w, d);
        BN_clear_free(d);
        return KLANG_SSH_OK;
    }
}

static int encode_private_impl(EVP_PKEY *pkey, const uint8_t *comment, size_t comment_len,
                               const uint8_t *password, size_t password_len, const uint8_t *salt,
                               size_t salt_len, uint32_t rounds, const klang_ssh_limits *L,
                               uint8_t **out, size_t *out_len)
{
    wbuf blob = { NULL, 0, 0, 0 }, sec = { NULL, 0, 0, 0 }, opts = { NULL, 0, 0, 0 };
    wbuf file = { NULL, 0, 0, 0 };
    uint8_t chk[4], *enc = NULL, *res = NULL;
    size_t block, i, b64l, lines, reslen = 0;
    int rc, kind = 0;
    const curve_def *cv = NULL;
    int encrypted = password != NULL;

    if (encrypted) {
        if (password_len == 0 || password_len > L->max_password) return KLANG_SSH_ARGUMENT;
        if (!salt || salt_len < 8 || salt_len > L->max_salt) return KLANG_SSH_ARGUMENT;
        if (rounds < 1 || rounds > L->max_rounds) return KLANG_SSH_LIMIT;
    }
    block = encrypted ? 16 : 8;

    rc = blob_from_pkey(pkey, L, &blob, &kind, &cv);
    if (rc != KLANG_SSH_OK) goto done;
    if (RAND_bytes(chk, sizeof chk) != 1) {
        rc = KLANG_SSH_OPENSSL;
        goto done;
    }
    w_put(&sec, chk, 4);
    w_put(&sec, chk, 4);
    w_cstr(&sec, type_name(kind, cv));
    rc = write_private_fields(pkey, kind, cv, &sec);
    if (rc != KLANG_SSH_OK) goto done;
    w_str(&sec, comment, comment_len);
    for (i = 1; sec.len % block != 0; ++i) {
        uint8_t pb = (uint8_t)i;
        w_put(&sec, &pb, 1);
    }

    if (encrypted) {
        uint8_t kiv[BCRYPT_KEY_IV];
        EVP_CIPHER_CTX *ctx;
        int ol = 0, fl = 0;
        if (klang_bcrypt_pbkdf((const char *)password, password_len, salt, salt_len, kiv, sizeof kiv,
                               rounds) != 0) {
            rc = KLANG_SSH_KDF;
            goto done;
        }
        enc = OPENSSL_malloc(sec.len);
        ctx = EVP_CIPHER_CTX_new();
        rc = KLANG_SSH_OPENSSL;
        if (!enc) {
            rc = KLANG_SSH_MEMORY;
        } else if (ctx && EVP_EncryptInit_ex(ctx, EVP_aes_256_ctr(), NULL, kiv, kiv + 32) == 1 &&
                   EVP_EncryptUpdate(ctx, enc, &ol, sec.p, (int)sec.len) == 1 &&
                   EVP_EncryptFinal_ex(ctx, enc + ol, &fl) == 1 && (size_t)(ol + fl) == sec.len) {
            rc = KLANG_SSH_OK;
        }
        EVP_CIPHER_CTX_free(ctx);
        OPENSSL_cleanse(kiv, sizeof kiv);
        if (rc != KLANG_SSH_OK) goto done;
        w_str(&opts, salt, salt_len);
        w_u32(&opts, rounds);
    }

    w_put(&file, AUTH_MAGIC, sizeof AUTH_MAGIC);
    w_cstr(&file, encrypted ? "aes256-ctr" : "none");
    w_cstr(&file, encrypted ? "bcrypt" : "none");
    w_str(&file, opts.p, opts.len);
    w_u32(&file, 1);
    w_str(&file, blob.p, blob.len);
    w_str(&file, enc ? enc : sec.p, sec.len);
    if (blob.err || sec.err || opts.err || file.err) {
        rc = KLANG_SSH_MEMORY;
        goto done;
    }

    b64l = (file.len + 2) / 3 * 4;
    lines = (b64l + 69) / 70;
    reslen = sizeof ARMOR_BEGIN - 1 + 1 + b64l + lines + sizeof ARMOR_END - 1 + 1;
    res = OPENSSL_malloc(reslen);
    if (!res) {
        rc = KLANG_SSH_MEMORY;
        goto done;
    }
    {
        char *tmp = OPENSSL_malloc(b64l + 1);
        char *o = (char *)res;
        size_t pos;
        if (!tmp) {
            rc = KLANG_SSH_MEMORY;
            goto done;
        }
        b64_enc(file.p, file.len, tmp);
        memcpy(o, ARMOR_BEGIN "\n", sizeof ARMOR_BEGIN);
        o += sizeof ARMOR_BEGIN;
        for (pos = 0; pos < b64l; pos += 70) {
            size_t l = b64l - pos < 70 ? b64l - pos : 70;
            memcpy(o, tmp + pos, l);
            o += l;
            *o++ = '\n';
        }
        memcpy(o, ARMOR_END "\n", sizeof ARMOR_END);
        OPENSSL_clear_free(tmp, b64l + 1);
    }
    *out = res;
    *out_len = reslen;
    res = NULL;
    rc = KLANG_SSH_OK;
done:
    OPENSSL_clear_free(res, reslen);
    OPENSSL_clear_free(enc, sec.len);
    w_free(&blob);
    w_free(&sec);
    w_free(&opts);
    w_free(&file);
    OPENSSL_cleanse(chk, sizeof chk);
    return rc;
}

static int private_encode_entry(EVP_PKEY *pkey, const uint8_t *comment, size_t comment_len,
                             const uint8_t *password, size_t password_len, const uint8_t *salt,
                             size_t salt_len, uint32_t rounds, const klang_ssh_limits *limits,
                             uint8_t **out, size_t *out_len)
{
    klang_ssh_limits L = resolve_limits(limits);
    int rc;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!pkey || !out || !out_len || (comment_len && !comment)) return KLANG_SSH_ARGUMENT;
    rc = encode_private_impl(pkey, comment, comment_len, password, password_len, salt, salt_len,
                             rounds, &L, out, out_len);
    return rc;
}

/* ---------- entry points: caller error-queue isolation ---------- */

enum { OP_TEXT, OP_BLOB, OP_PUBENC, OP_INSPECT, OP_DECODE, OP_PRIVENC };

typedef struct op_args {
    int op, rc;
    unsigned long err;
    const uint8_t *in;
    size_t len;
    const klang_ssh_limits *limits;
    EVP_PKEY *key_in;
    int text;
    const uint8_t *comment_in;
    size_t comment_in_len;
    const uint8_t *password;
    size_t password_len;
    const uint8_t *salt;
    size_t salt_len;
    uint32_t rounds;
    EVP_PKEY *pkey, *pub;
    uint8_t *buf;
    size_t buf_len;
    uint8_t *comment;
    size_t comment_len;
    klang_ssh_info info;
} op_args;

static _Thread_local unsigned long last_openssl_error;

unsigned long klang_ssh_last_openssl_error(void) { return last_openssl_error; }

static void op_discard(op_args *a)
{
    EVP_PKEY_free(a->pkey);
    EVP_PKEY_free(a->pub);
    klang_ssh_free(a->buf, a->buf_len);
    klang_ssh_free(a->comment, a->comment_len);
    a->pkey = a->pub = NULL;
    a->buf = a->comment = NULL;
    a->buf_len = a->comment_len = 0;
}

static void op_call(void *p)
{
    op_args *a = p;
    int rc = KLANG_SSH_ARGUMENT;
    ERR_set_mark();
    switch (a->op) {
    case OP_TEXT:
        rc = public_parse_text_entry(a->in, a->len, a->limits, &a->pkey, &a->info, &a->comment,
                                     &a->comment_len);
        break;
    case OP_BLOB:
        rc = public_parse_blob_entry(a->in, a->len, a->limits, &a->pkey, &a->info);
        break;
    case OP_PUBENC:
        rc = public_encode_entry(a->key_in, a->text, a->comment_in, a->comment_in_len, a->limits, &a->buf,
                                 &a->buf_len);
        break;
    case OP_INSPECT:
        rc = private_inspect_entry(a->in, a->len, a->limits, &a->info, &a->pub);
        break;
    case OP_DECODE:
        rc = private_decode_entry(a->in, a->len, a->password, a->password_len, a->limits, &a->pkey,
                                  &a->pub, &a->comment, &a->comment_len, &a->info);
        break;
    case OP_PRIVENC:
        rc = private_encode_entry(a->key_in, a->comment_in, a->comment_in_len, a->password,
                                  a->password_len, a->salt, a->salt_len, a->rounds, a->limits, &a->buf,
                                  &a->buf_len);
        break;
    }
    a->rc = rc;
    if (rc == KLANG_SSH_OPENSSL || rc == KLANG_SSH_KEY_REJECTED) {
        /* Provider failures keep their diagnostics when the caller's queue was empty. */
        a->err = ERR_peek_last_error();
        ERR_clear_last_mark();
    } else {
        a->err = 0;
        ERR_pop_to_mark();
    }
}

static void op_rollback(void *p) { op_discard(p); }

/*
 * Runs the operation without ever touching the caller's OpenSSL error queue; the last
 * OpenSSL error of a failed operation is kept in klang_ssh_last_openssl_error().
 * With an empty caller queue the call runs inline: non-provider outcomes leave the queue
 * empty and provider failures (OPENSSL/KEY_REJECTED) retain their diagnostics.
 * Outputs a caller does not want (NULL) are released.
 */
static int op_run(op_args *a, EVP_PKEY **pkey, EVP_PKEY **pub, uint8_t **buf, size_t *buf_len,
                  uint8_t **comment, size_t *comment_len, klang_ssh_info *info)
{
    int rc;
    last_openssl_error = 0;
    if (k_serialization_error_queue_run(op_call, op_rollback, a) != K_ERRQ_STARTED)
        return KLANG_SSH_QUEUE;
    rc = a->rc;
    last_openssl_error = a->err;
    if (rc != KLANG_SSH_OK) {
        op_discard(a);
        return rc;
    }
    if (pkey) *pkey = a->pkey; else EVP_PKEY_free(a->pkey);
    if (pub) *pub = a->pub; else EVP_PKEY_free(a->pub);
    if (buf) {
        *buf = a->buf;
        *buf_len = a->buf_len;
    } else {
        klang_ssh_free(a->buf, a->buf_len);
    }
    if (comment) {
        *comment = a->comment;
        *comment_len = a->comment_len;
    } else {
        klang_ssh_free(a->comment, a->comment_len);
    }
    if (info) *info = a->info;
    return rc;
}

int klang_ssh_public_parse_text(const uint8_t *in, size_t len, const klang_ssh_limits *limits,
                                EVP_PKEY **pkey, klang_ssh_info *info, uint8_t **comment,
                                size_t *comment_len)
{
    op_args a;
    if (pkey) *pkey = NULL;
    if (info) memset(info, 0, sizeof *info);
    if (comment) *comment = NULL;
    if (comment_len) *comment_len = 0;
    if (comment && !comment_len) return KLANG_SSH_ARGUMENT;
    memset(&a, 0, sizeof a);
    a.op = OP_TEXT;
    a.in = in;
    a.len = len;
    a.limits = limits;
    return op_run(&a, pkey, NULL, NULL, NULL, comment, comment_len, info);
}

int klang_ssh_public_parse_blob(const uint8_t *in, size_t len, const klang_ssh_limits *limits,
                                EVP_PKEY **pkey, klang_ssh_info *info)
{
    op_args a;
    if (pkey) *pkey = NULL;
    if (info) memset(info, 0, sizeof *info);
    memset(&a, 0, sizeof a);
    a.op = OP_BLOB;
    a.in = in;
    a.len = len;
    a.limits = limits;
    return op_run(&a, pkey, NULL, NULL, NULL, NULL, NULL, info);
}

int klang_ssh_public_encode(EVP_PKEY *pkey, int text, const uint8_t *comment, size_t comment_len,
                            const klang_ssh_limits *limits, uint8_t **out, size_t *out_len)
{
    op_args a;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!pkey || !out || !out_len) return KLANG_SSH_ARGUMENT;
    memset(&a, 0, sizeof a);
    a.op = OP_PUBENC;
    a.key_in = pkey;
    a.text = text;
    a.comment_in = comment;
    a.comment_in_len = comment_len;
    a.limits = limits;
    return op_run(&a, NULL, NULL, out, out_len, NULL, NULL, NULL);
}

int klang_ssh_private_inspect(const uint8_t *in, size_t len, const klang_ssh_limits *limits,
                              klang_ssh_info *info, EVP_PKEY **pub)
{
    op_args a;
    if (info) memset(info, 0, sizeof *info);
    if (pub) *pub = NULL;
    memset(&a, 0, sizeof a);
    a.op = OP_INSPECT;
    a.in = in;
    a.len = len;
    a.limits = limits;
    return op_run(&a, NULL, pub, NULL, NULL, NULL, NULL, info);
}

int klang_ssh_private_decode(const uint8_t *in, size_t len, const uint8_t *password,
                             size_t password_len, const klang_ssh_limits *limits, EVP_PKEY **priv,
                             EVP_PKEY **pub, uint8_t **comment, size_t *comment_len,
                             klang_ssh_info *info)
{
    op_args a;
    if (priv) *priv = NULL;
    if (pub) *pub = NULL;
    if (comment) *comment = NULL;
    if (comment_len) *comment_len = 0;
    if (info) memset(info, 0, sizeof *info);
    if (!priv || (comment && !comment_len)) return KLANG_SSH_ARGUMENT;
    memset(&a, 0, sizeof a);
    a.op = OP_DECODE;
    a.in = in;
    a.len = len;
    a.password = password;
    a.password_len = password_len;
    a.limits = limits;
    return op_run(&a, priv, pub, NULL, NULL, comment, comment_len, info);
}

int klang_ssh_private_encode(EVP_PKEY *pkey, const uint8_t *comment, size_t comment_len,
                             const uint8_t *password, size_t password_len, const uint8_t *salt,
                             size_t salt_len, uint32_t rounds, const klang_ssh_limits *limits,
                             uint8_t **out, size_t *out_len)
{
    op_args a;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!pkey || !out || !out_len) return KLANG_SSH_ARGUMENT;
    memset(&a, 0, sizeof a);
    a.op = OP_PRIVENC;
    a.key_in = pkey;
    a.comment_in = comment;
    a.comment_in_len = comment_len;
    a.password = password;
    a.password_len = password_len;
    a.salt = salt;
    a.salt_len = salt_len;
    a.rounds = rounds;
    a.limits = limits;
    return op_run(&a, NULL, NULL, out, out_len, NULL, NULL, NULL);
}
