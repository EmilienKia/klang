/*
 * K Language standard library -- native core of crypto key serialization
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * SPKI / PKCS#8 / PKCS#1 / SEC1 / raw key codecs in DER and PEM, with explicit
 * PBES2 (PBKDF2 or scrypt, AES-CBC) protection of PKCS#8. See serialization_ffi.h.
 */
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/decoder.h>
#include <openssl/encoder.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/rand.h>

#include "serialization_error_queue.h"
#include "serialization_ffi.h"

EVP_PKEY *__k_asym_public_new(EVP_PKEY *pkey, int *status);

#define KS_DEF_MAX_INPUT (1024u * 1024u)
#define KS_DEF_MAX_DEPTH 16u
#define KS_DEF_MAX_PASSWORD (1024u * 1024u)
#define KS_DEF_MAX_SALT 1024u
#define KS_DEF_MAX_MEMORY (256ull * 1024ull * 1024ull)
#define KS_DEF_MAX_CPU 20000000ull
#define KS_DEF_MIN_RSA 2048u
#define KS_DEF_MAX_RSA 16384u
#define KS_MIN_LOAD_SALT 8u
#define KS_MIN_EXPORT_SALT 16u
#define KS_MIN_LOAD_ITERATIONS 1000u

/* ------------------------------------------------------------------ utilities */

void ks_cleanse(void *data, size_t len) {
    if (data && len) OPENSSL_cleanse(data, len);
}

int ks_err_begin(void) { return ERR_set_mark(); }

void ks_err_end(int marked, int status) {
    if (!marked) return;
    if (status == KS_FAILURE)
        ERR_clear_last_mark();
    else
        ERR_pop_to_mark();
}

void ks_limits_from_array(ks_limits *lim, const unsigned long *a) {
    static const uint64_t defaults[KS_LIM_COUNT] = {
        KS_DEF_MAX_INPUT, KS_DEF_MAX_INPUT, KS_DEF_MAX_DEPTH, 64u, KS_DEF_MAX_PASSWORD,
        KS_DEF_MAX_SALT, KS_DEF_MAX_MEMORY, KS_DEF_MAX_CPU, KS_DEF_MIN_RSA, KS_DEF_MAX_RSA, 0u};
    int i;
    for (i = 0; i < KS_LIM_COUNT; ++i) {
        lim->v[i] = defaults[i];
        /* The flags entry is taken as given (0 is meaningful); other zeros mean default. */
        if (a && (a[i] != 0 || i == KS_LIM_FLAGS)) lim->v[i] = (uint64_t)a[i];
    }
}

void ks_buf_init(ks_buf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void ks_buf_free(ks_buf *b) {
    if (!b) return;
    if (b->data) {
        OPENSSL_cleanse(b->data, b->cap);
        free(b->data);
    }
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int ks_buf_reserve(ks_buf *b, size_t extra) {
    size_t need, cap;
    unsigned char *grown;
    if (extra > SIZE_MAX - b->len) return 0;
    need = b->len + extra;
    if (need <= b->cap) return 1;
    cap = b->cap ? b->cap : 64;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) return 0;
        cap *= 2;
    }
    grown = malloc(cap);
    if (!grown) return 0;
    if (b->data) {
        memcpy(grown, b->data, b->len);
        OPENSSL_cleanse(b->data, b->cap);
        free(b->data);
    }
    b->data = grown;
    b->cap = cap;
    return 1;
}

int ks_buf_append(ks_buf *b, const void *data, size_t len) {
    if (len == 0) return 1;
    if (!data || !ks_buf_reserve(b, len)) return 0;
    memcpy(b->data + b->len, data, len);
    b->len += len;
    return 1;
}

/* ---------------------------------------------------------------------- base64 */

static const char b64_alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_value(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* Strict canonical base64 (RFC 4648): padding mandatory, zero padding bits. */
static int b64_decode(const unsigned char *s, size_t n, ks_buf *out) {
    size_t i;
    if (n % 4 != 0) return 0;
    for (i = 0; i < n; i += 4) {
        int v0 = b64_value(s[i]), v1 = b64_value(s[i + 1]);
        int v2, v3;
        int last = i + 4 == n;
        unsigned char o[3];
        size_t count = 3;
        if (v0 < 0 || v1 < 0) return 0;
        if (s[i + 2] == '=') {
            if (!last || s[i + 3] != '=' || (v1 & 0x0f) != 0) return 0;
            o[0] = (unsigned char)((v0 << 2) | (v1 >> 4));
            count = 1;
        } else {
            v2 = b64_value(s[i + 2]);
            if (v2 < 0) return 0;
            if (s[i + 3] == '=') {
                if (!last || (v2 & 0x03) != 0) return 0;
                o[0] = (unsigned char)((v0 << 2) | (v1 >> 4));
                o[1] = (unsigned char)((v1 << 4) | (v2 >> 2));
                count = 2;
            } else {
                v3 = b64_value(s[i + 3]);
                if (v3 < 0) return 0;
                o[0] = (unsigned char)((v0 << 2) | (v1 >> 4));
                o[1] = (unsigned char)((v1 << 4) | (v2 >> 2));
                o[2] = (unsigned char)((v2 << 6) | v3);
            }
        }
        if (!ks_buf_append(out, o, count)) return 0;
    }
    return 1;
}

static int b64_encode_lines(const unsigned char *d, size_t n, ks_buf *out) {
    size_t i, col = 0;
    for (i = 0; i < n; i += 3) {
        unsigned int v = (unsigned int)d[i] << 16;
        char q[4];
        size_t k;
        if (i + 1 < n) v |= (unsigned int)d[i + 1] << 8;
        if (i + 2 < n) v |= d[i + 2];
        q[0] = b64_alphabet[(v >> 18) & 63];
        q[1] = b64_alphabet[(v >> 12) & 63];
        q[2] = i + 1 < n ? b64_alphabet[(v >> 6) & 63] : '=';
        q[3] = i + 2 < n ? b64_alphabet[v & 63] : '=';
        for (k = 0; k < 4; ++k) {
            if (!ks_buf_append(out, &q[k], 1)) return 0;
            if (++col == 64) {
                if (!ks_buf_append(out, "\n", 1)) return 0;
                col = 0;
            }
        }
    }
    if (col != 0 && !ks_buf_append(out, "\n", 1)) return 0;
    return 1;
}

/* ------------------------------------------------------------------------- PEM */

int ks_pem_encode(const char *label, const unsigned char *der, size_t len, ks_buf *out) {
    if (!ks_buf_append(out, "-----BEGIN ", 11) || !ks_buf_append(out, label, strlen(label)) ||
        !ks_buf_append(out, "-----\n", 6) || !b64_encode_lines(der, len, out) ||
        !ks_buf_append(out, "-----END ", 9) || !ks_buf_append(out, label, strlen(label)) ||
        !ks_buf_append(out, "-----\n", 6))
        return KS_FAILURE;
    return KS_OK;
}

static int pem_space(unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* Next line without its LF or CRLF terminator; a bare CR is malformed. Returns 0 at the end. */
static int pem_line(const unsigned char **p, const unsigned char *end, const unsigned char **line,
                    size_t *n, int *bad) {
    const unsigned char *s = *p, *e;
    size_t k;
    if (s >= end) return 0;
    e = memchr(s, '\n', (size_t)(end - s));
    *line = s;
    if (e) {
        *p = e + 1;
        k = (size_t)(e - s);
    } else {
        *p = end;
        k = (size_t)(end - s);
    }
    if (k && s[k - 1] == '\r') --k;
    if (memchr(s, '\r', k)) *bad = 1;
    *n = k;
    return 1;
}

/*
 * Exactly one block; the label is limited to upper-case letters, digits and
 * single spaces. Encapsulated headers (such as Proc-Type) are unsupported and
 * any text around the block is malformed.
 */
int ks_pem_decode(const unsigned char *pem, size_t len, uint64_t max_decoded, char *label,
                  size_t label_cap, ks_buf *der) {
    const unsigned char *p = pem, *end = pem + len, *line;
    size_t n, i, label_len, total = 0, limit;
    int bad = 0;
    ks_buf body;
    int rc = KS_MALFORMED;

    while (p < end && pem_space(*p)) ++p;
    if (!pem_line(&p, end, &line, &n, &bad) || bad) return KS_MALFORMED;
    if (n < 16 || memcmp(line, "-----BEGIN ", 11) != 0 || memcmp(line + n - 5, "-----", 5) != 0)
        return KS_MALFORMED;
    label_len = n - 16;
    if (label_len == 0 || label_len >= label_cap) return KS_MALFORMED;
    for (i = 0; i < label_len; ++i) {
        unsigned char c = line[11 + i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ')) return KS_MALFORMED;
    }
    memcpy(label, line + 11, label_len);
    label[label_len] = 0;

    limit = max_decoded > SIZE_MAX / 2 ? SIZE_MAX / 2 : (size_t)max_decoded;
    limit = limit / 3 * 4 + 8;
    ks_buf_init(&body);
    for (;;) {
        if (!pem_line(&p, end, &line, &n, &bad) || bad) goto done;
        if (n >= 5 && memcmp(line, "-----", 5) == 0) {
            if (n != 14 + label_len || memcmp(line, "-----END ", 9) != 0 ||
                memcmp(line + 9, label, label_len) != 0 || memcmp(line + 9 + label_len, "-----", 5) != 0)
                goto done;
            break;
        }
        if (n == 0 || n > 76) goto done;
        if (memchr(line, ':', n)) {
            rc = KS_UNSUPPORTED;
            goto done;
        }
        total += n;
        if (total > limit) {
            rc = KS_LIMIT;
            goto done;
        }
        if (!ks_buf_append(&body, line, n)) {
            rc = KS_FAILURE;
            goto done;
        }
    }
    while (p < end && pem_space(*p)) ++p;
    if (p != end) goto done;
    if (!b64_decode(body.data, body.len, der)) goto done;
    if (der->len > max_decoded) {
        rc = KS_LIMIT;
        goto done;
    }
    rc = KS_OK;
done:
    ks_buf_free(&body);
    return rc;
}

/* ------------------------------------------------------------------------- DER */

/* Reads one TLV with a single-byte tag and a minimal definite length. */
static int der_read(const unsigned char **p, const unsigned char *end, int *tag,
                    const unsigned char **val, size_t *vlen) {
    const unsigned char *s = *p;
    size_t len, nbytes, i;
    if (end - s < 2) return 0;
    if ((s[0] & 0x1f) == 0x1f) return 0;
    *tag = s[0];
    if (s[1] < 0x80) {
        len = s[1];
        s += 2;
    } else {
        nbytes = s[1] & 0x7f;
        if (nbytes == 0 || nbytes > 4 || (size_t)(end - s) < 2 + nbytes) return 0;
        if (s[2] == 0) return 0;
        len = 0;
        for (i = 0; i < nbytes; ++i) len = (len << 8) | s[2 + i];
        if (len < 0x80) return 0;
        s += 2 + nbytes;
    }
    if ((size_t)(end - s) < len) return 0;
    *val = s;
    *vlen = len;
    *p = s + len;
    return 1;
}

static int der_walk(const unsigned char *p, size_t len, uint64_t depth, uint64_t max_depth) {
    const unsigned char *end = p + len, *val;
    size_t vlen;
    int tag;
    if (depth > max_depth) return KS_LIMIT;
    while (p < end) {
        if (!der_read(&p, end, &tag, &val, &vlen)) return KS_MALFORMED;
        if (tag & 0x20) {
            int rc = der_walk(val, vlen, depth + 1, max_depth);
            if (rc != KS_OK) return rc;
        }
    }
    return KS_OK;
}

int ks_der_check(const unsigned char *data, size_t len, uint64_t max_depth) {
    const unsigned char *p = data, *end = data + len, *val;
    size_t vlen;
    int tag, rc;
    if (!data || len == 0) return KS_MALFORMED;
    if (!der_read(&p, end, &tag, &val, &vlen) || p != end) return KS_MALFORMED;
    if (tag & 0x20) {
        rc = der_walk(val, vlen, 1, max_depth);
        if (rc != KS_OK) return rc;
    }
    return KS_OK;
}

/* Reads a non-negative minimal INTEGER that fits 64 bits. */
static int der_uint(const unsigned char **p, const unsigned char *end, uint64_t *out) {
    const unsigned char *val;
    size_t vlen, i;
    int tag;
    uint64_t v = 0;
    if (!der_read(p, end, &tag, &val, &vlen) || tag != 0x02 || vlen == 0) return KS_MALFORMED;
    if (val[0] & 0x80) return KS_MALFORMED;
    if (vlen > 1 && val[0] == 0 && !(val[1] & 0x80)) return KS_MALFORMED;
    if (vlen > 9 || (vlen == 9 && val[0] != 0)) return KS_LIMIT;
    for (i = 0; i < vlen; ++i) v = (v << 8) | val[i];
    *out = v;
    return KS_OK;
}

/* Structural detection of the record kind: format, role, and PKCS#8 protection. */
static int der_detect(const unsigned char *der, size_t len, int *format, int *role,
                      int *encrypted) {
    const unsigned char *p = der, *end = der + len, *val, *q, *qend;
    size_t vlen;
    int tag, t1, t2 = 0, count = 0;
    const unsigned char *v;
    size_t n;
    if (!der_read(&p, end, &tag, &val, &vlen) || tag != 0x30) return KS_MALFORMED;
    q = val;
    qend = val + vlen;
    if (!der_read(&q, qend, &t1, &v, &n)) return KS_MALFORMED;
    count = 1;
    if (q < qend) {
        if (!der_read(&q, qend, &t2, &v, &n)) return KS_MALFORMED;
        ++count;
        while (q < qend) {
            int t;
            if (!der_read(&q, qend, &t, &v, &n)) return KS_MALFORMED;
            ++count;
        }
    }
    *encrypted = 0;
    if (count < 2) return KS_MALFORMED;
    if (t1 == 0x30 && t2 == 0x03 && count == 2) {
        *format = KS_FMT_SPKI;
        *role = KS_ROLE_PUBLIC;
    } else if (t1 == 0x30 && t2 == 0x04 && count == 2) {
        *format = KS_FMT_PKCS8;
        *role = KS_ROLE_PRIVATE;
        *encrypted = 1;
    } else if (t1 == 0x02 && t2 == 0x30 && count >= 3) {
        *format = KS_FMT_PKCS8;
        *role = KS_ROLE_PRIVATE;
    } else if (t1 == 0x02 && t2 == 0x02 && count == 2) {
        *format = KS_FMT_PKCS1;
        *role = KS_ROLE_PUBLIC;
    } else if (t1 == 0x02 && t2 == 0x02 && count >= 9) {
        *format = KS_FMT_PKCS1;
        *role = KS_ROLE_PRIVATE;
    } else if (t1 == 0x02 && t2 == 0x04 && count >= 2) {
        *format = KS_FMT_SEC1;
        *role = KS_ROLE_PRIVATE;
    } else {
        return KS_UNSUPPORTED;
    }
    return KS_OK;
}

/* DER writing. */
static int w_header(ks_buf *o, int tag, size_t n) {
    unsigned char h[6];
    size_t k = 0, i;
    h[k++] = (unsigned char)tag;
    if (n < 0x80) {
        h[k++] = (unsigned char)n;
    } else {
        size_t nb = n > 0xffffff ? 4 : n > 0xffff ? 3 : n > 0xff ? 2 : 1;
        h[k++] = (unsigned char)(0x80 | nb);
        for (i = 0; i < nb; ++i) h[k++] = (unsigned char)(n >> (8 * (nb - 1 - i)));
    }
    return ks_buf_append(o, h, k);
}

static int w_leaf(ks_buf *o, int tag, const void *d, size_t n) {
    return w_header(o, tag, n) && ks_buf_append(o, d, n);
}

static int w_uint(ks_buf *o, uint64_t v) {
    unsigned char t[9];
    size_t k = 0, i;
    int started = 0;
    for (i = 0; i < 8; ++i) {
        unsigned char b = (unsigned char)(v >> (56 - 8 * i));
        if (!started && b == 0) continue;
        if (!started && (b & 0x80)) t[k++] = 0;
        started = 1;
        t[k++] = b;
    }
    if (!started) t[k++] = 0;
    return w_leaf(o, 0x02, t, k);
}

static int w_wrap(ks_buf *dst, int tag, const ks_buf *a, const ks_buf *b, const ks_buf *c) {
    size_t n = (a ? a->len : 0) + (b ? b->len : 0) + (c ? c->len : 0);
    if (!w_header(dst, tag, n)) return 0;
    if (a && !ks_buf_append(dst, a->data, a->len)) return 0;
    if (b && !ks_buf_append(dst, b->data, b->len)) return 0;
    if (c && !ks_buf_append(dst, c->data, c->len)) return 0;
    return 1;
}

/* ------------------------------------------------------------------ OIDs and tables */

static const unsigned char oid_pbes2[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x05, 0x0d};
static const unsigned char oid_pbkdf2[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x05, 0x0c};
static const unsigned char oid_scrypt[] = {0x2b, 0x06, 0x01, 0x04, 0x01, 0xda, 0x47, 0x04, 0x0b};
static const unsigned char oid_hmac_sha1[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x02, 0x07};
static const unsigned char oid_hmac_sha224[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x02, 0x08};
static const unsigned char oid_hmac_sha256[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x02, 0x09};
static const unsigned char oid_hmac_sha384[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x02, 0x0a};
static const unsigned char oid_hmac_sha512[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x02, 0x0b};
static const unsigned char oid_aes128_cbc[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x01, 0x02};
static const unsigned char oid_aes192_cbc[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x01, 0x16};
static const unsigned char oid_aes256_cbc[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x01, 0x2a};

typedef struct {
    int id;
    const unsigned char *oid;
    size_t oid_len;
    const char *name;
    size_t size; /* digest size, or cipher key size */
} ks_alg;

#define ALG(id, oid, name, size) {id, oid, sizeof(oid), name, size}
static const ks_alg ks_prfs[] = {
    ALG(KS_PRF_SHA1, oid_hmac_sha1, "SHA1", 20),
    ALG(KS_PRF_SHA224, oid_hmac_sha224, "SHA224", 28),
    ALG(KS_PRF_SHA256, oid_hmac_sha256, "SHA256", 32),
    ALG(KS_PRF_SHA384, oid_hmac_sha384, "SHA384", 48),
    ALG(KS_PRF_SHA512, oid_hmac_sha512, "SHA512", 64),
};
static const ks_alg ks_ciphers[] = {
    ALG(KS_CIPHER_AES128_CBC, oid_aes128_cbc, "AES-128-CBC", 16),
    ALG(KS_CIPHER_AES192_CBC, oid_aes192_cbc, "AES-192-CBC", 24),
    ALG(KS_CIPHER_AES256_CBC, oid_aes256_cbc, "AES-256-CBC", 32),
};
#define KS_AES_BLOCK 16u

static const ks_alg *alg_by_id(const ks_alg *t, size_t n, int id) {
    size_t i;
    for (i = 0; i < n; ++i)
        if (t[i].id == id) return &t[i];
    return NULL;
}

static const ks_alg *alg_by_oid(const ks_alg *t, size_t n, const unsigned char *oid, size_t len) {
    size_t i;
    for (i = 0; i < n; ++i)
        if (t[i].oid_len == len && memcmp(t[i].oid, oid, len) == 0) return &t[i];
    return NULL;
}

#define PRF_BY_ID(id) alg_by_id(ks_prfs, sizeof(ks_prfs) / sizeof(ks_prfs[0]), id)
#define CIPHER_BY_ID(id) alg_by_id(ks_ciphers, sizeof(ks_ciphers) / sizeof(ks_ciphers[0]), id)

/* ----------------------------------------------------------------- key helpers */

static const struct {
    int kind;
    const char *name;
} ks_kinds[] = {{KS_KIND_RSA, "RSA"},       {KS_KIND_EC, "EC"},
                {KS_KIND_X25519, "X25519"}, {KS_KIND_X448, "X448"},
                {KS_KIND_ED25519, "ED25519"}, {KS_KIND_ED448, "ED448"}};

static const struct {
    const char *canonical;
    const char *alias;
} ks_curves[] = {
    {"P-256", "prime256v1"}, {"P-256", "secp256r1"}, {"P-256", "P-256"},
    {"P-384", "secp384r1"},  {"P-384", "P-384"},     {"P-521", "secp521r1"},
    {"P-521", "P-521"},      {"secp256k1", "secp256k1"},
    {"brainpoolP256r1", "brainpoolP256r1"}, {"brainpoolP384r1", "brainpoolP384r1"},
    {"brainpoolP512r1", "brainpoolP512r1"},
};

static const char *curve_canonical(const char *name) {
    size_t i;
    if (!name) return NULL;
    for (i = 0; i < sizeof(ks_curves) / sizeof(ks_curves[0]); ++i)
        if (strcmp(ks_curves[i].alias, name) == 0) return ks_curves[i].canonical;
    return NULL;
}

int ks_pkey_kind(EVP_PKEY *pkey) {
    size_t i;
    if (!pkey) return 0;
    for (i = 0; i < sizeof(ks_kinds) / sizeof(ks_kinds[0]); ++i)
        if (EVP_PKEY_is_a(pkey, ks_kinds[i].name) == 1) return ks_kinds[i].kind;
    return 0;
}

int ks_pkey_role(EVP_PKEY *pkey) {
    BIGNUM *bn = NULL;
    size_t len = 0;
    int kind = ks_pkey_kind(pkey), has = 0, marked;
    if (kind == 0) return KS_ROLE_NONE;
    marked = ERR_set_mark();
    if (kind == KS_KIND_RSA) {
        has = EVP_PKEY_get_bn_param(pkey, "d", &bn) == 1 && bn;
    } else if (kind == KS_KIND_EC) {
        has = EVP_PKEY_get_bn_param(pkey, "priv", &bn) == 1 && bn;
    } else {
        has = EVP_PKEY_get_octet_string_param(pkey, "priv", NULL, 0, &len) == 1 && len > 0;
    }
    BN_clear_free(bn);
    if (marked) ERR_pop_to_mark();
    return has ? KS_ROLE_PRIVATE : KS_ROLE_PUBLIC;
}

int ks_pkey_curve(EVP_PKEY *pkey, char *out, size_t cap) {
    char name[80];
    size_t n = 0;
    const char *canon;
    if (cap) out[0] = 0;
    if (ks_pkey_kind(pkey) != KS_KIND_EC) return KS_OK;
    if (EVP_PKEY_get_group_name(pkey, name, sizeof(name), &n) != 1) return KS_MISMATCH;
    canon = curve_canonical(name);
    if (!canon || strlen(canon) + 1 > cap) return KS_MISMATCH;
    memcpy(out, canon, strlen(canon) + 1);
    return KS_OK;
}

int ks_pkey_validate(EVP_PKEY *pkey, int role, const ks_limits *lim) {
    EVP_PKEY_CTX *ctx;
    char curve[32];
    int kind = ks_pkey_kind(pkey), actual, ok, rc;
    if (kind == 0) return KS_UNSUPPORTED;
    actual = ks_pkey_role(pkey);
    if (role != KS_ROLE_NONE && actual != role) return KS_MISMATCH;
    if (kind == KS_KIND_RSA) {
        int bits = EVP_PKEY_get_bits(pkey);
        if (bits < 0 || (uint64_t)bits < lim->v[KS_LIM_MIN_RSA_BITS] ||
            (uint64_t)bits > lim->v[KS_LIM_MAX_RSA_BITS])
            return KS_LIMIT;
    }
    rc = ks_pkey_curve(pkey, curve, sizeof(curve));
    if (rc != KS_OK) return rc;
    ctx = EVP_PKEY_CTX_new_from_pkey(NULL, pkey, NULL);
    if (!ctx) return KS_FAILURE;
    ok = actual == KS_ROLE_PRIVATE ? EVP_PKEY_check(ctx) : EVP_PKEY_public_check(ctx);
    EVP_PKEY_CTX_free(ctx);
    return ok == 1 ? KS_OK : KS_MALFORMED;
}

int ks_pkey_public_only(EVP_PKEY *pkey, EVP_PKEY **out) {
    int status = 0;
    *out = NULL;
    if (!pkey) return KS_INVALID;
    *out = __k_asym_public_new(pkey, &status);
    if (status == 1) return KS_UNAVAILABLE;
    if (status != 0 || !*out) return KS_FAILURE;
    return KS_OK;
}

static const char *kind_name(int kind) {
    size_t i;
    for (i = 0; i < sizeof(ks_kinds) / sizeof(ks_kinds[0]); ++i)
        if (ks_kinds[i].kind == kind) return ks_kinds[i].name;
    return NULL;
}

static size_t raw_size(int kind, int role) {
    switch (kind) {
    case KS_KIND_ED25519: return 32;
    case KS_KIND_ED448: return 57;
    case KS_KIND_X25519: return 32;
    case KS_KIND_X448: return 56;
    default: (void)role; return 0;
    }
}

int ks_pkey_from_raw(int kind, const char *curve, int role, const unsigned char *data, size_t len,
                     EVP_PKEY **out) {
    const char *name = kind_name(kind);
    *out = NULL;
    if (!name || (len && !data)) return KS_INVALID;
    if (kind == KS_KIND_RSA) return KS_UNSUPPORTED;
    if (kind == KS_KIND_EC) {
        EVP_PKEY_CTX *ctx;
        OSSL_PARAM params[3];
        const char *canon = curve_canonical(curve);
        char group[80];
        int ok;
        if (role != KS_ROLE_PUBLIC) return KS_UNSUPPORTED;
        if (!canon) return KS_INVALID;
        if (len == 0 || len > 133) return KS_MALFORMED;
        strncpy(group, canon, sizeof(group) - 1);
        group[sizeof(group) - 1] = 0;
        ctx = EVP_PKEY_CTX_new_from_name(NULL, "EC", NULL);
        if (!ctx) return KS_UNAVAILABLE;
        params[0] = OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME, group, 0);
        params[1] = OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PUB_KEY, (void *)data, len);
        params[2] = OSSL_PARAM_construct_end();
        ok = EVP_PKEY_fromdata_init(ctx) == 1 &&
             EVP_PKEY_fromdata(ctx, out, EVP_PKEY_PUBLIC_KEY, params) == 1 && *out;
        EVP_PKEY_CTX_free(ctx);
        if (!ok) {
            *out = NULL;
            return KS_MALFORMED;
        }
        return KS_OK;
    }
    if (len != raw_size(kind, role)) return KS_MALFORMED;
    *out = role == KS_ROLE_PRIVATE ? EVP_PKEY_new_raw_private_key_ex(NULL, name, NULL, data, len)
                                   : EVP_PKEY_new_raw_public_key_ex(NULL, name, NULL, data, len);
    return *out ? KS_OK : KS_MALFORMED;
}

/* --------------------------------------------------------------- KDF and limits */

static int kdf_mul_overflow(uint64_t a, uint64_t b, uint64_t *out) {
    if (a != 0 && b > UINT64_MAX / a) return 1;
    *out = a * b;
    return 0;
}

static int scrypt_valid(const ks_pbes2 *p) {
    uint64_t n = p->iterations;
    if (n < 2 || (n & (n - 1)) != 0 || p->r < 1 || p->p < 1) return 0;
    if ((uint64_t)p->r * p->p >= (1ull << 30)) return 0;
    if (p->r < 4 && n >= (1ull << (16 * p->r))) return 0;
    return 1;
}

int ks_check_kdf(const ks_pbes2 *p, const ks_limits *lim, size_t password_len) {
    const ks_alg *cipher = CIPHER_BY_ID(p->cipher);
    uint64_t cpu, mem;
    if (!cipher) return KS_UNSUPPORTED;
    if (password_len > lim->v[KS_LIM_MAX_PASSWORD]) return KS_LIMIT;
    if (p->salt_len > lim->v[KS_LIM_MAX_SALT]) return KS_LIMIT;
    if (p->salt_len < KS_MIN_LOAD_SALT) return KS_INVALID;
    if (p->kdf == KS_KDF_PBKDF2) {
        const ks_alg *prf = PRF_BY_ID(p->prf);
        uint64_t blocks;
        if (!prf) return KS_UNSUPPORTED;
        if (p->prf == KS_PRF_SHA1 && !(lim->v[KS_LIM_FLAGS] & KS_LIMF_LEGACY_PRF))
            return KS_UNSUPPORTED;
        if (p->iterations == 0 || p->iterations > UINT_MAX) return KS_INVALID;
        if (p->iterations < KS_MIN_LOAD_ITERATIONS && !(lim->v[KS_LIM_FLAGS] & KS_LIMF_LEGACY_PRF))
            return KS_LIMIT;
        blocks = (cipher->size + prf->size - 1) / prf->size;
        if (kdf_mul_overflow(p->iterations, blocks, &cpu) || cpu > lim->v[KS_LIM_MAX_CPU])
            return KS_LIMIT;
        mem = password_len + p->salt_len + cipher->size + 1024u;
        if (mem > lim->v[KS_LIM_MAX_MEMORY]) return KS_LIMIT;
        return KS_OK;
    }
    if (p->kdf == KS_KDF_SCRYPT) {
        uint64_t nr;
        if (!scrypt_valid(p)) return KS_INVALID;
        if (kdf_mul_overflow(p->iterations, p->r, &nr) || kdf_mul_overflow(nr, p->p, &cpu) ||
            cpu > lim->v[KS_LIM_MAX_CPU])
            return KS_LIMIT;
        if (kdf_mul_overflow((uint64_t)p->r * 128u, p->iterations + 2u + p->p, &mem) ||
            mem > lim->v[KS_LIM_MAX_MEMORY])
            return KS_LIMIT;
        return KS_OK;
    }
    return KS_UNSUPPORTED;
}

/* Derives the cipher key; all limits were already checked by ks_check_kdf. */
static int kdf_derive(const ks_pbes2 *p, const unsigned char *pw, size_t pwlen,
                      unsigned char *key, size_t keylen) {
    static const unsigned char zero = 0;
    EVP_KDF *kdf;
    EVP_KDF_CTX *ctx;
    OSSL_PARAM params[8];
    unsigned int iter;
    int pkcs5 = 1;
    uint64_t n, maxmem;
    uint32_t r, par;
    size_t i = 0;
    int ok;
    const unsigned char *pwd = pw ? pw : &zero;

    kdf = EVP_KDF_fetch(NULL, p->kdf == KS_KDF_SCRYPT ? "SCRYPT" : "PBKDF2", NULL);
    if (!kdf) return KS_UNAVAILABLE;
    ctx = EVP_KDF_CTX_new(kdf);
    EVP_KDF_free(kdf);
    if (!ctx) return KS_FAILURE;
    params[i++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD, (void *)pwd, pwlen);
    params[i++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void *)p->salt, p->salt_len);
    if (p->kdf == KS_KDF_PBKDF2) {
        iter = (unsigned int)p->iterations;
        params[i++] = OSSL_PARAM_construct_uint(OSSL_KDF_PARAM_ITER, &iter);
        params[i++] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST,
                                                       (char *)PRF_BY_ID(p->prf)->name, 0);
        params[i++] = OSSL_PARAM_construct_int(OSSL_KDF_PARAM_PKCS5, &pkcs5);
    } else {
        n = p->iterations;
        r = p->r;
        par = p->p;
        maxmem = (uint64_t)r * 128u * (n + 2u + par) + 4096u;
        params[i++] = OSSL_PARAM_construct_uint64(OSSL_KDF_PARAM_SCRYPT_N, &n);
        params[i++] = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_SCRYPT_R, &r);
        params[i++] = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_SCRYPT_P, &par);
        params[i++] = OSSL_PARAM_construct_uint64(OSSL_KDF_PARAM_SCRYPT_MAXMEM, &maxmem);
    }
    params[i] = OSSL_PARAM_construct_end();
    ok = EVP_KDF_derive(ctx, key, keylen, params) == 1;
    EVP_KDF_CTX_free(ctx);
    return ok ? KS_OK : KS_FAILURE;
}

/* ------------------------------------------------------------------------ PBES2 */

static int read_alg_id(const unsigned char **p, const unsigned char *end, const unsigned char **oid,
                       size_t *oid_len, const unsigned char **params, size_t *params_len,
                       int *params_tag) {
    const unsigned char *val, *q, *qend;
    size_t vlen;
    int tag;
    if (!der_read(p, end, &tag, &val, &vlen) || tag != 0x30) return 0;
    q = val;
    qend = val + vlen;
    if (!der_read(&q, qend, &tag, oid, oid_len) || tag != 0x06) return 0;
    *params = NULL;
    *params_len = 0;
    *params_tag = -1;
    if (q < qend) {
        const unsigned char *ps = q;
        if (!der_read(&q, qend, params_tag, params, params_len) || q != qend) return 0;
        /* params points to the content; keep the full TLV for sequence parsing */
        (void)ps;
    }
    return 1;
}

int ks_pkcs8_inspect(const unsigned char *der, size_t len, ks_pbes2 *out) {
    const unsigned char *p = der, *end = der + len, *val, *q, *qend;
    const unsigned char *oid, *prm, *kp, *kend, *sp, *send, *v;
    size_t vlen, oid_len, prm_len, n;
    int tag, prm_tag, t;
    uint64_t u;
    const ks_alg *cipher;
    int rc;

    memset(out, 0, sizeof(*out));
    if (!der_read(&p, end, &tag, &val, &vlen) || tag != 0x30 || p != end) return KS_MALFORMED;
    q = val;
    qend = val + vlen;
    if (!read_alg_id(&q, qend, &oid, &oid_len, &prm, &prm_len, &prm_tag)) return KS_MALFORMED;
    if (!der_read(&q, qend, &tag, &v, &n) || tag != 0x04 || q != qend) return KS_MALFORMED;
    if (oid_len != sizeof(oid_pbes2) || memcmp(oid, oid_pbes2, oid_len) != 0) return KS_UNSUPPORTED;
    if (prm_tag != 0x30) return KS_MALFORMED;

    /* PBES2-params: keyDerivationFunc, encryptionScheme. */
    q = prm;
    qend = prm + prm_len;
    if (!read_alg_id(&q, qend, &oid, &oid_len, &kp, &vlen, &t)) return KS_MALFORMED;
    kend = kp ? kp + vlen : NULL;
    if (t != 0x30) return KS_MALFORMED;
    {
        const unsigned char *kdf_oid = oid;
        size_t kdf_oid_len = oid_len;
        const unsigned char *kdf_p = kp;
        const unsigned char *kdf_end = kend;
        if (!read_alg_id(&q, qend, &oid, &oid_len, &sp, &n, &t) || q != qend) return KS_MALFORMED;
        send = sp ? sp + n : NULL;
        cipher = alg_by_oid(ks_ciphers, sizeof(ks_ciphers) / sizeof(ks_ciphers[0]), oid, oid_len);
        if (!cipher) return KS_UNSUPPORTED;
        if (t != 0x04 || n != KS_AES_BLOCK) return KS_MALFORMED;
        out->cipher = cipher->id;
        out->iv = sp;
        (void)send;

        if (kdf_oid_len == sizeof(oid_pbkdf2) && memcmp(kdf_oid, oid_pbkdf2, kdf_oid_len) == 0) {
            const unsigned char *r = kdf_p;
            out->kdf = KS_KDF_PBKDF2;
            out->prf = KS_PRF_SHA1;
            if (!der_read(&r, kdf_end, &tag, &v, &n) || tag != 0x04) return KS_MALFORMED;
            out->salt = v;
            out->salt_len = (uint32_t)n;
            if (n > 0xffffffffu) return KS_LIMIT;
            rc = der_uint(&r, kdf_end, &u);
            if (rc != KS_OK) return rc;
            out->iterations = u;
            if (r < kdf_end && *r == 0x02) {
                rc = der_uint(&r, kdf_end, &u);
                if (rc != KS_OK) return rc;
                if (u != cipher->size) return KS_MALFORMED;
            }
            if (r < kdf_end) {
                const unsigned char *poid, *pprm;
                size_t poid_len, pprm_len;
                int pt;
                const ks_alg *prf;
                if (!read_alg_id(&r, kdf_end, &poid, &poid_len, &pprm, &pprm_len, &pt) || r != kdf_end)
                    return KS_MALFORMED;
                prf = alg_by_oid(ks_prfs, sizeof(ks_prfs) / sizeof(ks_prfs[0]), poid, poid_len);
                if (!prf) return KS_UNSUPPORTED;
                if (pt != -1 && !(pt == 0x05 && pprm_len == 0)) return KS_MALFORMED;
                out->prf = prf->id;
            }
        } else if (kdf_oid_len == sizeof(oid_scrypt) && memcmp(kdf_oid, oid_scrypt, kdf_oid_len) == 0) {
            const unsigned char *r = kdf_p;
            out->kdf = KS_KDF_SCRYPT;
            if (!der_read(&r, kdf_end, &tag, &v, &n) || tag != 0x04) return KS_MALFORMED;
            out->salt = v;
            if (n > 0xffffffffu) return KS_LIMIT;
            out->salt_len = (uint32_t)n;
            rc = der_uint(&r, kdf_end, &u);
            if (rc != KS_OK) return rc;
            out->iterations = u;
            rc = der_uint(&r, kdf_end, &u);
            if (rc != KS_OK) return rc;
            if (u > 0xffffffffu) return KS_LIMIT;
            out->r = (uint32_t)u;
            rc = der_uint(&r, kdf_end, &u);
            if (rc != KS_OK) return rc;
            if (u > 0xffffffffu) return KS_LIMIT;
            out->p = (uint32_t)u;
            if (r < kdf_end) {
                rc = der_uint(&r, kdf_end, &u);
                if (rc != KS_OK) return rc;
                if (u != cipher->size || r != kdf_end) return KS_MALFORMED;
            }
        } else {
            return KS_UNSUPPORTED;
        }
    }
    return KS_OK;
}

/* Builds EncryptedPrivateKeyInfo around ciphertext. */
static int build_epki(const ks_pbes2 *p, const unsigned char *ct, size_t ctlen, ks_buf *out) {
    ks_buf t[8];
    int i, ok = 0;
    const ks_alg *cipher = CIPHER_BY_ID(p->cipher);
    for (i = 0; i < 8; ++i) ks_buf_init(&t[i]);
    /* t0 kdf params, t1 kdf alg, t2 scheme, t3 pbes2 params, t4 enc alg, t5 scratch */
    if (!w_leaf(&t[5], 0x04, p->salt, p->salt_len)) goto done;
    if (p->kdf == KS_KDF_PBKDF2) {
        const ks_alg *prf = PRF_BY_ID(p->prf);
        ks_buf oid_buf, null_buf;
        ks_buf_init(&oid_buf);
        ks_buf_init(&null_buf);
        ok = w_uint(&t[6], p->iterations) && w_leaf(&oid_buf, 0x06, prf->oid, prf->oid_len) &&
             w_leaf(&null_buf, 0x05, NULL, 0) && w_wrap(&t[7], 0x30, &oid_buf, &null_buf, NULL) &&
             w_wrap(&t[0], 0x30, &t[5], &t[6], &t[7]);
        ks_buf_free(&oid_buf);
        ks_buf_free(&null_buf);
        if (!ok) goto done;
        ok = 0;
        ks_buf_free(&t[5]);
        if (!w_leaf(&t[5], 0x06, oid_pbkdf2, sizeof(oid_pbkdf2))) goto done;
    } else {
        ks_buf rr, pp;
        ks_buf_init(&rr);
        ks_buf_init(&pp);
        ok = w_uint(&t[6], p->iterations) && w_uint(&rr, p->r) && w_uint(&pp, p->p);
        if (ok) {
            size_t total = t[5].len + t[6].len + rr.len + pp.len;
            ok = w_header(&t[0], 0x30, total) && ks_buf_append(&t[0], t[5].data, t[5].len) &&
                 ks_buf_append(&t[0], t[6].data, t[6].len) && ks_buf_append(&t[0], rr.data, rr.len) &&
                 ks_buf_append(&t[0], pp.data, pp.len);
        }
        ks_buf_free(&rr);
        ks_buf_free(&pp);
        if (!ok) goto done;
        ok = 0;
        ks_buf_free(&t[5]);
        if (!w_leaf(&t[5], 0x06, oid_scrypt, sizeof(oid_scrypt))) goto done;
    }
    if (!w_wrap(&t[1], 0x30, &t[5], &t[0], NULL)) goto done;
    ks_buf_free(&t[5]);
    ks_buf_free(&t[6]);
    ks_buf_free(&t[7]);
    {
        ks_buf co, iv;
        ks_buf_init(&co);
        ks_buf_init(&iv);
        ok = w_leaf(&co, 0x06, cipher->oid, cipher->oid_len) &&
             w_leaf(&iv, 0x04, p->iv, KS_AES_BLOCK) && w_wrap(&t[2], 0x30, &co, &iv, NULL);
        ks_buf_free(&co);
        ks_buf_free(&iv);
        if (!ok) goto done;
        ok = 0;
    }
    if (!w_wrap(&t[3], 0x30, &t[1], &t[2], NULL)) goto done;
    {
        ks_buf po, ctb;
        ks_buf_init(&po);
        ks_buf_init(&ctb);
        ok = w_leaf(&po, 0x06, oid_pbes2, sizeof(oid_pbes2)) &&
             w_wrap(&t[4], 0x30, &po, &t[3], NULL) && w_leaf(&ctb, 0x04, ct, ctlen) &&
             w_wrap(out, 0x30, &t[4], &ctb, NULL);
        ks_buf_free(&po);
        ks_buf_free(&ctb);
    }
done:
    for (i = 0; i < 8; ++i) ks_buf_free(&t[i]);
    return ok ? KS_OK : KS_FAILURE;
}

int ks_pkcs8_encrypt(const unsigned char *p8, size_t len, const ks_pbes2 *params,
                     const unsigned char *password, size_t password_len, ks_buf *out) {
    const ks_alg *cipher = CIPHER_BY_ID(params->cipher);
    ks_pbes2 p = *params;
    unsigned char salt_gen[1024 + 1], iv_gen[KS_AES_BLOCK], key[32];
    unsigned char *ct = NULL;
    EVP_CIPHER *evp = NULL;
    EVP_CIPHER_CTX *cctx = NULL;
    int outl = 0, finl = 0, rc;
    ks_limits lim;

    if (!cipher || !p8 || len == 0) return KS_INVALID;
    if (p.salt_len < KS_MIN_EXPORT_SALT || p.salt_len > KS_DEF_MAX_SALT) return KS_INVALID;
    ks_limits_from_array(&lim, NULL);
    lim.v[KS_LIM_MAX_PASSWORD] = UINT64_MAX;
    lim.v[KS_LIM_MAX_MEMORY] = UINT64_MAX / 2;
    rc = ks_check_kdf(&p, &lim, password_len);
    if (rc != KS_OK && rc != KS_LIMIT) return rc;
    if (!p.salt) {
        if (RAND_bytes(salt_gen, (int)p.salt_len) != 1) return KS_FAILURE;
        p.salt = salt_gen;
    }
    if (!p.iv) {
        if (RAND_bytes(iv_gen, KS_AES_BLOCK) != 1) return KS_FAILURE;
        p.iv = iv_gen;
    }
    rc = kdf_derive(&p, password, password_len, key, cipher->size);
    if (rc != KS_OK) return rc;
    rc = KS_FAILURE;
    evp = EVP_CIPHER_fetch(NULL, cipher->name, NULL);
    cctx = EVP_CIPHER_CTX_new();
    ct = malloc(len + KS_AES_BLOCK);
    if (!evp || !cctx || !ct) goto done;
    if (EVP_EncryptInit_ex2(cctx, evp, key, p.iv, NULL) != 1 ||
        EVP_EncryptUpdate(cctx, ct, &outl, p8, (int)len) != 1 ||
        EVP_EncryptFinal_ex(cctx, ct + outl, &finl) != 1)
        goto done;
    rc = build_epki(&p, ct, (size_t)(outl + finl), out);
done:
    ks_cleanse(key, sizeof(key));
    EVP_CIPHER_CTX_free(cctx);
    EVP_CIPHER_free(evp);
    free(ct);
    return rc;
}

int ks_pkcs8_decrypt(const unsigned char *epki, size_t len, const unsigned char *password,
                     size_t password_len, const ks_limits *lim, ks_buf *p8) {
    ks_pbes2 p;
    const unsigned char *pp = epki, *end = epki + len, *val, *q, *qend, *ct = NULL;
    size_t vlen, ctlen = 0;
    int tag, rc, outl = 0, finl = 0;
    unsigned char key[32];
    unsigned char *pt = NULL;
    EVP_CIPHER *evp = NULL;
    EVP_CIPHER_CTX *cctx = NULL;
    const ks_alg *cipher;
    const unsigned char *v;
    size_t n;

    rc = ks_pkcs8_inspect(epki, len, &p);
    if (rc != KS_OK) return rc;
    rc = ks_check_kdf(&p, lim, password_len);
    if (rc != KS_OK) return rc;
    /* Locate the ciphertext: last child of the outer sequence. */
    if (!der_read(&pp, end, &tag, &val, &vlen)) return KS_MALFORMED;
    q = val;
    qend = val + vlen;
    if (!der_read(&q, qend, &tag, &v, &n) || !der_read(&q, qend, &tag, &ct, &ctlen))
        return KS_MALFORMED;
    cipher = CIPHER_BY_ID(p.cipher);
    if (ctlen == 0 || ctlen % KS_AES_BLOCK != 0 || ctlen > lim->v[KS_LIM_MAX_DECODED] + KS_AES_BLOCK)
        return KS_AUTH;
    rc = kdf_derive(&p, password, password_len, key, cipher->size);
    if (rc != KS_OK) return rc;
    rc = KS_FAILURE;
    evp = EVP_CIPHER_fetch(NULL, cipher->name, NULL);
    cctx = EVP_CIPHER_CTX_new();
    pt = malloc(ctlen + KS_AES_BLOCK);
    if (!evp || !cctx || !pt) goto done;
    if (EVP_DecryptInit_ex2(cctx, evp, key, p.iv, NULL) != 1 ||
        EVP_DecryptUpdate(cctx, pt, &outl, ct, (int)ctlen) != 1) {
        goto done;
    }
    if (EVP_DecryptFinal_ex(cctx, pt + outl, &finl) != 1) {
        /* Wrong password and corrupt payload share one contract; drop provider details. */
        rc = KS_AUTH;
        goto done;
    }
    outl += finl;
    if ((uint64_t)outl > lim->v[KS_LIM_MAX_DECODED] ||
        ks_der_check(pt, (size_t)outl, lim->v[KS_LIM_MAX_DEPTH]) != KS_OK || pt[0] != 0x30) {
        rc = KS_AUTH;
        goto done;
    }
    rc = ks_buf_append(p8, pt, (size_t)outl) ? KS_OK : KS_FAILURE;
done:
    ks_cleanse(key, sizeof(key));
    if (pt) ks_cleanse(pt, ctlen + KS_AES_BLOCK);
    free(pt);
    EVP_CIPHER_CTX_free(cctx);
    EVP_CIPHER_free(evp);
    return rc;
}

/* ------------------------------------------------------- encode / decode of keys */

static const char *pem_label(int role, int format, int encrypted) {
    if (role == KS_ROLE_PUBLIC) {
        if (format == KS_FMT_SPKI) return "PUBLIC KEY";
        if (format == KS_FMT_PKCS1) return "RSA PUBLIC KEY";
        return NULL;
    }
    if (format == KS_FMT_PKCS8) return encrypted ? "ENCRYPTED PRIVATE KEY" : "PRIVATE KEY";
    if (format == KS_FMT_PKCS1) return "RSA PRIVATE KEY";
    if (format == KS_FMT_SEC1) return "EC PRIVATE KEY";
    return NULL;
}

static int label_format(const char *label, int *format, int *role, int *encrypted) {
    static const struct {
        const char *label;
        int format, role, encrypted;
    } map[] = {
        {"PUBLIC KEY", KS_FMT_SPKI, KS_ROLE_PUBLIC, 0},
        {"PRIVATE KEY", KS_FMT_PKCS8, KS_ROLE_PRIVATE, 0},
        {"ENCRYPTED PRIVATE KEY", KS_FMT_PKCS8, KS_ROLE_PRIVATE, 1},
        {"RSA PUBLIC KEY", KS_FMT_PKCS1, KS_ROLE_PUBLIC, 0},
        {"RSA PRIVATE KEY", KS_FMT_PKCS1, KS_ROLE_PRIVATE, 0},
        {"EC PRIVATE KEY", KS_FMT_SEC1, KS_ROLE_PRIVATE, 0},
    };
    size_t i;
    for (i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        if (strcmp(map[i].label, label) == 0) {
            *format = map[i].format;
            *role = map[i].role;
            *encrypted = map[i].encrypted;
            return 1;
        }
    }
    return 0;
}

static int encode_der(EVP_PKEY *pkey, int selection, const char *structure, ks_buf *out) {
    OSSL_ENCODER_CTX *ctx = OSSL_ENCODER_CTX_new_for_pkey(pkey, selection, "DER", structure, NULL);
    unsigned char *data = NULL;
    size_t len = 0;
    int rc = KS_FAILURE;
    if (!ctx) return KS_UNAVAILABLE;
    if (OSSL_ENCODER_CTX_get_num_encoders(ctx) == 0) {
        OSSL_ENCODER_CTX_free(ctx);
        return KS_UNAVAILABLE;
    }
    if (OSSL_ENCODER_to_data(ctx, &data, &len) == 1 && data)
        rc = ks_buf_append(out, data, len) ? KS_OK : KS_FAILURE;
    OPENSSL_clear_free(data, len);
    OSSL_ENCODER_CTX_free(ctx);
    return rc;
}

static int raw_export(EVP_PKEY *pkey, int kind, int role, ks_buf *out) {
    unsigned char buf[160];
    size_t len = sizeof(buf);
    int rc = KS_FAILURE;
    if (kind == KS_KIND_EC) {
        if (role != KS_ROLE_PUBLIC) return KS_UNSUPPORTED;
        if (EVP_PKEY_get_octet_string_param(pkey, OSSL_PKEY_PARAM_PUB_KEY, buf, sizeof(buf), &len) != 1)
            return KS_FAILURE;
    } else if (kind == KS_KIND_RSA) {
        return KS_UNSUPPORTED;
    } else if (role == KS_ROLE_PRIVATE) {
        if (EVP_PKEY_get_raw_private_key(pkey, buf, &len) != 1) return KS_FAILURE;
    } else {
        if (EVP_PKEY_get_raw_public_key(pkey, buf, &len) != 1) return KS_FAILURE;
    }
    rc = ks_buf_append(out, buf, len) ? KS_OK : KS_FAILURE;
    ks_cleanse(buf, sizeof(buf));
    return rc;
}

/* Combination rules shared by preflight and encoding. */
static int check_combination(int kind, int role, int encoding, int format) {
    if (kind == 0) return KS_UNSUPPORTED;
    if (role != KS_ROLE_PUBLIC && role != KS_ROLE_PRIVATE) return KS_INVALID;
    if (format == KS_FMT_RAW) {
        if (encoding != KS_ENC_RAW) return KS_INVALID;
        if (kind == KS_KIND_RSA) return KS_INVALID;
        if (kind == KS_KIND_EC && role != KS_ROLE_PUBLIC) return KS_INVALID;
        return KS_OK;
    }
    if (encoding != KS_ENC_DER && encoding != KS_ENC_PEM) return KS_INVALID;
    if (role == KS_ROLE_PUBLIC) {
        if (format == KS_FMT_SPKI) return KS_OK;
        if (format == KS_FMT_PKCS1 && kind == KS_KIND_RSA) return KS_OK;
        return KS_INVALID;
    }
    if (format == KS_FMT_PKCS8) return KS_OK;
    if (format == KS_FMT_PKCS1 && kind == KS_KIND_RSA) return KS_OK;
    if (format == KS_FMT_SEC1 && kind == KS_KIND_EC) return KS_OK;
    return KS_INVALID;
}

int ks_pkey_encode(EVP_PKEY *pkey, int role, int encoding, int format, ks_buf *out) {
    int kind = ks_pkey_kind(pkey), rc, selection;
    const char *structure;
    char curve[32];
    ks_buf der;
    const char *label;

    rc = check_combination(kind, role, encoding, format);
    if (rc != KS_OK) return rc;
    rc = ks_pkey_curve(pkey, curve, sizeof(curve));
    if (rc != KS_OK) return KS_UNSUPPORTED;
    if (role == KS_ROLE_PRIVATE && ks_pkey_role(pkey) != KS_ROLE_PRIVATE) return KS_MISMATCH;
    if (format == KS_FMT_RAW) return raw_export(pkey, kind, role, out);

    if (format == KS_FMT_SPKI) {
        structure = "SubjectPublicKeyInfo";
        selection = EVP_PKEY_PUBLIC_KEY;
    } else if (format == KS_FMT_PKCS8) {
        structure = "PrivateKeyInfo";
        selection = EVP_PKEY_KEYPAIR;
    } else {
        structure = "type-specific";
        selection = role == KS_ROLE_PUBLIC ? EVP_PKEY_PUBLIC_KEY : EVP_PKEY_KEYPAIR;
    }
    if (encoding == KS_ENC_DER) return encode_der(pkey, selection, structure, out);
    ks_buf_init(&der);
    rc = encode_der(pkey, selection, structure, &der);
    if (rc == KS_OK) {
        label = pem_label(role, format, 0);
        rc = label ? ks_pem_encode(label, der.data, der.len, out) : KS_INVALID;
    }
    ks_buf_free(&der);
    return rc;
}

static int decode_der(const unsigned char *der, size_t len, int role, int format, EVP_PKEY **out) {
    const char *structure, *keytype = NULL;
    OSSL_DECODER_CTX *ctx;
    int selection = role == KS_ROLE_PRIVATE ? EVP_PKEY_KEYPAIR : EVP_PKEY_PUBLIC_KEY;
    const unsigned char *p = der;
    size_t l = len;
    EVP_PKEY *pkey = NULL;
    int ok;

    if (format == KS_FMT_SPKI) {
        structure = "SubjectPublicKeyInfo";
    } else if (format == KS_FMT_PKCS8) {
        structure = "PrivateKeyInfo";
    } else {
        structure = "type-specific";
        keytype = format == KS_FMT_PKCS1 ? "RSA" : "EC";
    }
    ctx = OSSL_DECODER_CTX_new_for_pkey(&pkey, "DER", structure, keytype, selection, NULL, NULL);
    if (!ctx) return KS_UNAVAILABLE;
    if (OSSL_DECODER_CTX_get_num_decoders(ctx) == 0) {
        OSSL_DECODER_CTX_free(ctx);
        return KS_UNAVAILABLE;
    }
    ok = OSSL_DECODER_from_data(ctx, &p, &l) == 1 && pkey;
    OSSL_DECODER_CTX_free(ctx);
    if (!ok) {
        EVP_PKEY_free(pkey);
        return KS_MALFORMED;
    }
    *out = pkey;
    return KS_OK;
}

/* A parsed, structurally validated record. */
typedef struct {
    ks_buf der;
    int encoding, format, role, encrypted;
} ks_record;

static int resolve_encoding(const unsigned char *data, size_t len, int encoding) {
    size_t i = 0;
    if (encoding != KS_ENC_AUTO) return encoding;
    while (i < len && pem_space(data[i])) ++i;
    if (len - i >= 11 && memcmp(data + i, "-----BEGIN ", 11) == 0) return KS_ENC_PEM;
    return KS_ENC_DER;
}

static int record_parse(const unsigned char *data, size_t len, int encoding, int format,
                        const ks_limits *lim, ks_record *rec) {
    int rc, lf = 0, lr = 0, le = 0, df, dr, de;
    char label[40];

    memset(rec, 0, sizeof(*rec));
    ks_buf_init(&rec->der);
    if (!data || len == 0) return KS_MALFORMED;
    if (len > lim->v[KS_LIM_MAX_INPUT]) return KS_LIMIT;
    if (encoding == KS_ENC_RAW || format == KS_FMT_RAW) return KS_INVALID;
    if (format != KS_FMT_AUTO && format != KS_FMT_SPKI && format != KS_FMT_PKCS8 &&
        format != KS_FMT_PKCS1 && format != KS_FMT_SEC1)
        return KS_INVALID;
    encoding = resolve_encoding(data, len, encoding);
    if (encoding == KS_ENC_PEM) {
        rc = ks_pem_decode(data, len, lim->v[KS_LIM_MAX_DECODED], label, sizeof(label), &rec->der);
        if (rc != KS_OK) goto fail;
        if (!label_format(label, &lf, &lr, &le)) {
            rc = KS_UNSUPPORTED;
            goto fail;
        }
    } else if (encoding == KS_ENC_DER) {
        if (len > lim->v[KS_LIM_MAX_DECODED]) {
            rc = KS_LIMIT;
            goto fail;
        }
        if (!ks_buf_append(&rec->der, data, len)) {
            rc = KS_FAILURE;
            goto fail;
        }
    } else {
        return KS_INVALID;
    }
    rc = ks_der_check(rec->der.data, rec->der.len, lim->v[KS_LIM_MAX_DEPTH]);
    if (rc != KS_OK) goto fail;
    rc = der_detect(rec->der.data, rec->der.len, &df, &dr, &de);
    if (rc != KS_OK) goto fail;
    if (encoding == KS_ENC_PEM && (lf != df || lr != dr || le != de)) {
        rc = KS_MALFORMED;
        goto fail;
    }
    if (format != KS_FMT_AUTO && format != df) {
        rc = KS_MISMATCH;
        goto fail;
    }
    rec->encoding = encoding;
    rec->format = df;
    rec->role = dr;
    rec->encrypted = de;
    return KS_OK;
fail:
    ks_buf_free(&rec->der);
    return rc;
}

static int finish_key(EVP_PKEY *pkey, int role, int kind, const char *curve, const ks_limits *lim,
                      EVP_PKEY **out) {
    int rc = ks_pkey_validate(pkey, role, lim);
    if (rc == KS_OK && kind != KS_KIND_ANY && ks_pkey_kind(pkey) != kind) rc = KS_MISMATCH;
    if (rc == KS_OK && curve && curve[0]) {
        char actual[32];
        const char *want = curve_canonical(curve);
        rc = ks_pkey_curve(pkey, actual, sizeof(actual));
        if (rc == KS_OK && (!want || strcmp(want, actual) != 0)) rc = KS_MISMATCH;
    }
    if (rc != KS_OK) {
        EVP_PKEY_free(pkey);
        return rc;
    }
    *out = pkey;
    return KS_OK;
}

static int load_key(const unsigned char *data, size_t len, int role, int encoding, int format,
                    int kind, const char *curve, const unsigned char *pw, size_t pwlen, int has_pw,
                    const ks_limits *lim, EVP_PKEY **out) {
    ks_record rec;
    ks_buf plain;
    EVP_PKEY *pkey = NULL;
    int rc;

    *out = NULL;
    if (role != KS_ROLE_PUBLIC && role != KS_ROLE_PRIVATE) return KS_INVALID;
    if (encoding == KS_ENC_RAW || format == KS_FMT_RAW) {
        if (encoding != KS_ENC_RAW || format != KS_FMT_RAW || kind == KS_KIND_ANY) return KS_INVALID;
        if (len > lim->v[KS_LIM_MAX_INPUT]) return KS_LIMIT;
        rc = ks_pkey_from_raw(kind, curve, role, data, len, &pkey);
        if (rc != KS_OK) return rc;
        return finish_key(pkey, role, kind, curve, lim, out);
    }
    rc = record_parse(data, len, encoding, format, lim, &rec);
    if (rc != KS_OK) return rc;
    if (rec.role != role) {
        ks_buf_free(&rec.der);
        return KS_MISMATCH;
    }
    if (rec.encrypted) {
        if (!has_pw) {
            ks_buf_free(&rec.der);
            return KS_NEEDS_SECRET;
        }
        ks_buf_init(&plain);
        rc = ks_pkcs8_decrypt(rec.der.data, rec.der.len, pw, pwlen, lim, &plain);
        ks_buf_free(&rec.der);
        if (rc != KS_OK) {
            ks_buf_free(&plain);
            return rc;
        }
        rc = decode_der(plain.data, plain.len, role, KS_FMT_PKCS8, &pkey);
        ks_buf_free(&plain);
        if (rc == KS_MALFORMED) rc = KS_AUTH;
    } else {
        rc = decode_der(rec.der.data, rec.der.len, role, rec.format, &pkey);
        ks_buf_free(&rec.der);
    }
    if (rc != KS_OK) return rc;
    return finish_key(pkey, role, kind, curve, lim, out);
}

int ks_pkey_decode(const unsigned char *data, size_t len, int role, int encoding, int format,
                   int kind, const char *curve, const ks_limits *lim, EVP_PKEY **out) {
    return load_key(data, len, role, encoding, format, kind, curve, NULL, 0, 0, lim, out);
}

/* ---------------------------------------------------------------- K entry points */

size_t __k_ser_buf_size(const ks_buf *b) { return b ? b->len : 0; }

void __k_ser_buf_copy(const ks_buf *b, unsigned char *out) {
    if (b && out && b->len) memcpy(out, b->data, b->len);
}

void __k_ser_buf_release(ks_buf *b) {
    if (!b) return;
    ks_buf_free(b);
    free(b);
}

void __k_ser_clear(unsigned char *data, unsigned long length) { ks_cleanse(data, length); }

static int impl_kind(EVP_PKEY *pkey) { return ks_pkey_kind(pkey); }
static int impl_role(EVP_PKEY *pkey) { return ks_pkey_role(pkey); }

static int impl_inspect(const unsigned char *data, unsigned long len, int encoding, int format,
                    const unsigned long *limits, unsigned long *info) {
    ks_limits lim;
    ks_record rec;
    ks_pbes2 p;
    int marked = ks_err_begin(), rc, i;

    for (i = 0; i < KS_INFO_COUNT; ++i) info[i] = 0;
    ks_limits_from_array(&lim, limits);
    rc = record_parse(data, len, encoding, format, &lim, &rec);
    if (rc == KS_OK) {
        info[KS_INFO_ENCODING] = (unsigned long)rec.encoding;
        info[KS_INFO_FORMAT] = (unsigned long)rec.format;
        info[KS_INFO_ROLE] = (unsigned long)rec.role;
        info[KS_INFO_ENCRYPTED] = (unsigned long)rec.encrypted;
        if (rec.encrypted) {
            rc = ks_pkcs8_inspect(rec.der.data, rec.der.len, &p);
            if (rc == KS_OK) {
                info[KS_INFO_KDF] = (unsigned long)p.kdf;
                info[KS_INFO_PRF] = (unsigned long)p.prf;
                info[KS_INFO_CIPHER] = (unsigned long)p.cipher;
                info[KS_INFO_ITERATIONS] = (unsigned long)p.iterations;
                info[KS_INFO_R] = p.r;
                info[KS_INFO_P] = p.p;
                info[KS_INFO_SALT_LEN] = p.salt_len;
                /* Validate recorded costs before any credential is requested. */
                rc = ks_check_kdf(&p, &lim, 0);
            }
        }
        ks_buf_free(&rec.der);
    }
    ks_err_end(marked, rc);
    return rc;
}

static EVP_PKEY *impl_load_public(const unsigned char *data, unsigned long len, int encoding,
                              int format, int kind, const unsigned char *curve,
                              const unsigned long *limits, int *status) {
    ks_limits lim;
    EVP_PKEY *pkey = NULL;
    int marked = ks_err_begin();
    ks_limits_from_array(&lim, limits);
    *status = load_key(data, len, KS_ROLE_PUBLIC, encoding, format, kind, (const char *)curve, NULL,
                       0, 0, &lim, &pkey);
    ks_err_end(marked, *status);
    return *status == KS_OK ? pkey : NULL;
}

static EVP_PKEY *impl_load_private_ex(const unsigned char *data, unsigned long len, int encoding,
                                  int format, int kind, const unsigned char *curve,
                                  const unsigned char *password, unsigned long password_len,
                                  int has_password, const unsigned long *limits, int *status) {
    ks_limits lim;
    EVP_PKEY *pkey = NULL;
    int marked = ks_err_begin();
    ks_limits_from_array(&lim, limits);
    if (password_len > lim.v[KS_LIM_MAX_PASSWORD]) {
        *status = KS_LIMIT;
        ks_err_end(marked, *status);
        return NULL;
    }
    *status = load_key(data, len, KS_ROLE_PRIVATE, encoding, format, kind, (const char *)curve,
                       password, password_len, has_password != 0, &lim, &pkey);
    ks_err_end(marked, *status);
    return *status == KS_OK ? pkey : NULL;
}

/* Legacy entry point: a NULL password means absent. An empty password needs the _ex variant. */
EVP_PKEY *__k_ser_load_private(const unsigned char *data, unsigned long len, int encoding,
                               int format, int kind, const unsigned char *curve,
                               const unsigned char *password, unsigned long password_len,
                               const unsigned long *limits, int *status) {
    return __k_ser_load_private_ex(data, len, encoding, format, kind, curve, password,
                                   password_len, password != NULL, limits, status);
}

static EVP_PKEY *impl_public_of(EVP_PKEY *pkey, int *status) {
    EVP_PKEY *pub = NULL;
    int marked = ks_err_begin();
    *status = ks_pkey_public_only(pkey, &pub);
    ks_err_end(marked, *status);
    return *status == KS_OK ? pub : NULL;
}

static int params_to_pbes2(const unsigned long *a, ks_pbes2 *p) {
    memset(p, 0, sizeof(*p));
    if (!a) return KS_INVALID;
    p->kdf = (int)a[0];
    p->prf = (int)a[1];
    p->cipher = (int)a[2];
    p->iterations = a[3];
    p->r = (uint32_t)a[4];
    p->p = (uint32_t)a[5];
    if (a[6] > 0xffffffffu) return KS_LIMIT;
    p->salt_len = (uint32_t)a[6];
    return KS_OK;
}

static int impl_check_export(EVP_PKEY *pkey, int role, int encoding, int format, int protection,
                         const unsigned long *params, const unsigned long *limits) {
    ks_limits lim;
    ks_pbes2 p;
    int marked = ks_err_begin(), rc;
    char curve[32];

    ks_limits_from_array(&lim, limits);
    rc = check_combination(ks_pkey_kind(pkey), role, encoding, format);
    if (rc == KS_OK) rc = ks_pkey_curve(pkey, curve, sizeof(curve)) == KS_OK ? KS_OK : KS_UNSUPPORTED;
    if (rc == KS_OK && role == KS_ROLE_PRIVATE && ks_pkey_role(pkey) != KS_ROLE_PRIVATE)
        rc = KS_MISMATCH;
    if (rc == KS_OK && protection != KS_PROT_NONE) {
        if (protection != KS_PROT_PBES2 || role != KS_ROLE_PRIVATE || format != KS_FMT_PKCS8)
            rc = KS_INVALID;
        else
            rc = params_to_pbes2(params, &p);
        if (rc == KS_OK && p.salt_len < KS_MIN_EXPORT_SALT) rc = KS_INVALID;
        if (rc == KS_OK) {
            ks_limits probe = lim;
            if (p.prf == KS_PRF_SHA1 || (p.kdf == KS_KDF_PBKDF2 && p.prf == KS_PRF_NONE)) {
                ks_err_end(marked, KS_UNSUPPORTED);
                return KS_UNSUPPORTED;
            }
            /* Export may use any iteration count within the CPU limit. */
            probe.v[KS_LIM_FLAGS] |= KS_LIMF_LEGACY_PRF;
            p.salt = NULL;
            rc = ks_check_kdf(&p, &probe, 0);
        }
    }
    ks_err_end(marked, rc);
    return rc;
}

static ks_buf *impl_export_public(EVP_PKEY *pkey, int encoding, int format, int *status) {
    ks_buf *out = malloc(sizeof(*out));
    int marked = ks_err_begin();
    if (!out) {
        *status = KS_FAILURE;
        ks_err_end(marked, *status);
        return NULL;
    }
    ks_buf_init(out);
    *status = ks_pkey_encode(pkey, KS_ROLE_PUBLIC, encoding, format, out);
    ks_err_end(marked, *status);
    if (*status != KS_OK) {
        __k_ser_buf_release(out);
        return NULL;
    }
    return out;
}

static ks_buf *impl_export_private(EVP_PKEY *pkey, int encoding, int format, int protection,
                               const unsigned long *params, const unsigned char *password,
                               unsigned long password_len, const unsigned char *salt,
                               const unsigned char *iv, const unsigned long *limits,
                               int *status) {
    ks_buf *out = malloc(sizeof(*out));
    int marked = ks_err_begin();
    ks_limits lim;
    ks_pbes2 p;

    ks_limits_from_array(&lim, limits);
    if (!out) {
        *status = KS_FAILURE;
        ks_err_end(marked, *status);
        return NULL;
    }
    ks_buf_init(out);
    *status = impl_check_export(pkey, KS_ROLE_PRIVATE, encoding, format, protection, params, limits);
    if (*status == KS_OK && protection == KS_PROT_PBES2) {
        ks_buf plain;
        ks_buf_init(&plain);
        *status = params_to_pbes2(params, &p);
        p.salt = salt; /* NULL = generated; length is params[6], IV is one AES block */
        p.iv = iv;
        if (*status == KS_OK) *status = ks_check_kdf(&p, &lim, password_len);
        if (*status == KS_OK) *status = ks_pkey_encode(pkey, KS_ROLE_PRIVATE, KS_ENC_DER, KS_FMT_PKCS8, &plain);
        if (*status == KS_OK) {
            if (encoding == KS_ENC_DER) {
                *status = ks_pkcs8_encrypt(plain.data, plain.len, &p, password, password_len, out);
            } else {
                ks_buf epki;
                ks_buf_init(&epki);
                *status = ks_pkcs8_encrypt(plain.data, plain.len, &p, password, password_len, &epki);
                if (*status == KS_OK)
                    *status = ks_pem_encode("ENCRYPTED PRIVATE KEY", epki.data, epki.len, out);
                ks_buf_free(&epki);
            }
        }
        ks_buf_free(&plain);
    } else if (*status == KS_OK) {
        *status = ks_pkey_encode(pkey, KS_ROLE_PRIVATE, encoding, format, out);
    }
    ks_err_end(marked, *status);
    if (*status != KS_OK) {
        __k_ser_buf_release(out);
        return NULL;
    }
    return out;
}

/* ------------------------------------------------- Traditional PEM encryption (opt-in) */
/*
 * RFC 1421 style framing used by OpenSSL "traditional" keys: Proc-Type/DEK-Info headers,
 * key = EVP_BytesToKey(MD5, salt = first 8 IV bytes, 1 iteration), AES-CBC with PKCS#7
 * padding, over the PKCS#1 (RSA) or SEC1 (EC) DER. This is weak and exists for
 * compatibility only; it is reachable solely through the __k_ser_legacy_* entry points.
 */

typedef struct {
    int encrypted;
    int format; /* KS_FMT_PKCS1 or KS_FMT_SEC1 */
    int cipher; /* KS_CIPHER_AES*_CBC */
    unsigned char iv[KS_AES_BLOCK];
    ks_buf der;
} ks_legacy;

static const EVP_CIPHER *legacy_cipher(int id) {
    if (id == KS_CIPHER_AES128_CBC) return EVP_aes_128_cbc();
    if (id == KS_CIPHER_AES192_CBC) return EVP_aes_192_cbc();
    if (id == KS_CIPHER_AES256_CBC) return EVP_aes_256_cbc();
    return NULL;
}

static int legacy_hex(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int legacy_label_format(const unsigned char *label, size_t n) {
    if (n == 15 && memcmp(label, "RSA PRIVATE KEY", 15) == 0) return KS_FMT_PKCS1;
    if (n == 14 && memcmp(label, "EC PRIVATE KEY", 14) == 0) return KS_FMT_SEC1;
    return 0;
}

/* encrypted == 0 with KS_OK means plain PEM, to be handled by the standard loader. */
static int legacy_parse(const unsigned char *data, size_t len, const ks_limits *lim, ks_legacy *rec) {
    const unsigned char *p = data, *end = data + len, *line, *first, *rest;
    size_t n, first_len, i;
    int bad = 0, id = 0;
    ks_buf synth;
    char label[32];
    int rc;

    memset(rec, 0, sizeof(*rec));
    ks_buf_init(&rec->der);
    if (len > lim->v[KS_LIM_MAX_INPUT]) return KS_LIMIT;
    while (p < end && pem_space(*p)) ++p;
    if (!pem_line(&p, end, &first, &first_len, &bad) || bad) return KS_MALFORMED;
    rest = p;
    if (!pem_line(&rest, end, &line, &n, &bad) || bad) return KS_MALFORMED;
    if (n < 10 || memcmp(line, "Proc-Type:", 10) != 0) return KS_OK;

    if (first_len < 16 || memcmp(first, "-----BEGIN ", 11) != 0 ||
        memcmp(first + first_len - 5, "-----", 5) != 0)
        return KS_MALFORMED;
    rec->format = legacy_label_format(first + 11, first_len - 16);
    if (!rec->format) return KS_UNSUPPORTED;
    if (n != 22 || memcmp(line, "Proc-Type: 4,ENCRYPTED", 22) != 0) return KS_MALFORMED;

    if (!pem_line(&rest, end, &line, &n, &bad) || bad) return KS_MALFORMED;
    if (n < 10 || memcmp(line, "DEK-Info: ", 10) != 0) return KS_MALFORMED;
    {
        const unsigned char *comma = memchr(line + 10, ',', n - 10);
        size_t name_len;
        if (!comma) return KS_MALFORMED;
        name_len = (size_t)(comma - (line + 10));
        if (name_len == 11 && memcmp(line + 10, "AES-128-CBC", 11) == 0) id = KS_CIPHER_AES128_CBC;
        else if (name_len == 11 && memcmp(line + 10, "AES-192-CBC", 11) == 0) id = KS_CIPHER_AES192_CBC;
        else if (name_len == 11 && memcmp(line + 10, "AES-256-CBC", 11) == 0) id = KS_CIPHER_AES256_CBC;
        else return KS_UNSUPPORTED;
        if ((size_t)(line + n - (comma + 1)) != 2 * KS_AES_BLOCK) return KS_MALFORMED;
        for (i = 0; i < KS_AES_BLOCK; ++i) {
            int hi = legacy_hex(comma[1 + 2 * i]), lo = legacy_hex(comma[2 + 2 * i]);
            if (hi < 0 || lo < 0) return KS_MALFORMED;
            rec->iv[i] = (unsigned char)(hi * 16 + lo);
        }
        rec->cipher = id;
    }
    if (!pem_line(&rest, end, &line, &n, &bad) || bad || n != 0) return KS_MALFORMED;

    ks_buf_init(&synth);
    if (!ks_buf_append(&synth, first, first_len) || !ks_buf_append(&synth, "\n", 1) ||
        !ks_buf_append(&synth, rest, (size_t)(end - rest))) {
        ks_buf_free(&synth);
        return KS_FAILURE;
    }
    rc = ks_pem_decode(synth.data, synth.len, lim->v[KS_LIM_MAX_DECODED], label, sizeof(label),
                       &rec->der);
    ks_buf_free(&synth);
    if (rc != KS_OK) return rc;
    if (rec->der.len == 0 || rec->der.len % KS_AES_BLOCK != 0) return KS_MALFORMED;
    rec->encrypted = 1;
    return KS_OK;
}

static int legacy_derive(int cipher_id, const unsigned char *iv, const unsigned char *pw,
                         size_t pwlen, unsigned char key[32]) {
    static const unsigned char zero = 0;
    const EVP_CIPHER *cipher = legacy_cipher(cipher_id);
    if (!cipher) return KS_UNSUPPORTED;
    if (EVP_BytesToKey(cipher, EVP_md5(), iv, pw ? pw : &zero, (int)pwlen, 1, key, NULL) <= 0)
        return KS_FAILURE;
    return KS_OK;
}

static int legacy_crypt(int encrypt, int cipher_id, const unsigned char *iv, const unsigned char *pw,
                        size_t pwlen, const unsigned char *in, size_t inlen, ks_buf *out) {
    unsigned char key[32];
    unsigned char *buf = NULL;
    EVP_CIPHER_CTX *ctx = NULL;
    int outl = 0, finl = 0, rc = legacy_derive(cipher_id, iv, pw, pwlen, key);

    if (rc != KS_OK) return rc;
    rc = KS_FAILURE;
    ctx = EVP_CIPHER_CTX_new();
    buf = malloc(inlen + KS_AES_BLOCK);
    if (!ctx || !buf) goto done;
    if (EVP_CipherInit_ex(ctx, legacy_cipher(cipher_id), NULL, key, iv, encrypt) != 1) goto done;
    if (EVP_CipherUpdate(ctx, buf, &outl, in, (int)inlen) != 1) goto done;
    if (EVP_CipherFinal_ex(ctx, buf + outl, &finl) != 1) {
        rc = encrypt ? KS_FAILURE : KS_AUTH;
        goto done;
    }
    rc = ks_buf_append(out, buf, (size_t)(outl + finl)) ? KS_OK : KS_FAILURE;
done:
    ks_cleanse(key, sizeof(key));
    if (buf) ks_cleanse(buf, inlen + KS_AES_BLOCK);
    free(buf);
    EVP_CIPHER_CTX_free(ctx);
    return rc;
}

static int impl_legacy_inspect(const unsigned char *data, unsigned long len, const unsigned long *limits,
                           unsigned long *info) {
    ks_limits lim;
    ks_legacy rec;
    int marked = ks_err_begin(), rc;
    ks_limits_from_array(&lim, limits);
    rc = legacy_parse(data, len, &lim, &rec);
    if (rc == KS_OK && !rec.encrypted) {
        ks_err_end(marked, rc);
        ks_buf_free(&rec.der);
        return impl_inspect(data, len, KS_ENC_AUTO, KS_FMT_AUTO, limits, info);
    }
    if (rc == KS_OK) {
        memset(info, 0, sizeof(unsigned long) * KS_INFO_COUNT);
        info[KS_INFO_ENCODING] = KS_ENC_PEM;
        info[KS_INFO_FORMAT] = (unsigned long)rec.format;
        info[KS_INFO_ENCRYPTED] = 1;
        info[KS_INFO_CIPHER] = (unsigned long)rec.cipher;
        info[KS_INFO_ROLE] = KS_ROLE_PRIVATE;
    }
    ks_buf_free(&rec.der);
    ks_err_end(marked, rc);
    return rc;
}

static EVP_PKEY *impl_legacy_load_private(const unsigned char *data, unsigned long len, int kind,
                                      const unsigned char *password, unsigned long password_len,
                                      int has_password, const unsigned long *limits, int *status) {
    ks_limits lim;
    ks_legacy rec;
    ks_buf plain;
    EVP_PKEY *pkey = NULL, *result = NULL;
    int marked = ks_err_begin();

    ks_limits_from_array(&lim, limits);
    *status = legacy_parse(data, len, &lim, &rec);
    if (*status == KS_OK && !rec.encrypted) {
        ks_buf_free(&rec.der);
        *status = load_key(data, len, KS_ROLE_PRIVATE, KS_ENC_PEM, KS_FMT_AUTO, kind, NULL, NULL, 0,
                           0, &lim, &pkey);
        result = *status == KS_OK ? pkey : NULL;
    } else if (*status == KS_OK) {
        ks_buf_init(&plain);
        if (!has_password)
            *status = KS_NEEDS_SECRET;
        else if (password_len > lim.v[KS_LIM_MAX_PASSWORD])
            *status = KS_LIMIT;
        else
            *status = legacy_crypt(0, rec.cipher, rec.iv, password, password_len, rec.der.data,
                                   rec.der.len, &plain);
        if (*status == KS_OK) {
            *status = decode_der(plain.data, plain.len, KS_ROLE_PRIVATE, rec.format, &pkey);
            if (*status == KS_MALFORMED || *status == KS_UNSUPPORTED) *status = KS_AUTH;
        }
        ks_buf_free(&plain);
        ks_buf_free(&rec.der);
        if (*status == KS_OK) {
            *status = finish_key(pkey, KS_ROLE_PRIVATE, kind, NULL, &lim, &result);
        }
    } else {
        ks_buf_free(&rec.der);
    }
    ks_err_end(marked, *status);
    return *status == KS_OK ? result : NULL;
}

static int impl_legacy_check_export(EVP_PKEY *pkey, int cipher, const unsigned long *limits) {
    ks_limits lim;
    int marked = ks_err_begin(), rc = KS_OK, kind = ks_pkey_kind(pkey);
    ks_limits_from_array(&lim, limits);
    if (kind != KS_KIND_RSA && kind != KS_KIND_EC) rc = KS_UNSUPPORTED;
    else if (!legacy_cipher(cipher)) rc = KS_INVALID;
    else if (ks_pkey_role(pkey) != KS_ROLE_PRIVATE) rc = KS_MISMATCH;
    ks_err_end(marked, rc);
    return rc;
}

/* iv: NULL generates one; otherwise 16 bytes. */
static ks_buf *impl_legacy_export_private(EVP_PKEY *pkey, int cipher, const unsigned char *password,
                                      unsigned long password_len, const unsigned char *iv,
                                      const unsigned long *limits, int *status) {
    static const char hex[] = "0123456789ABCDEF";
    ks_limits lim;
    ks_buf der, enc, *out = malloc(sizeof(*out));
    unsigned char iv_gen[KS_AES_BLOCK];
    char ivhex[2 * KS_AES_BLOCK];
    const char *label;
    int marked = ks_err_begin(), fmt, i;

    ks_limits_from_array(&lim, limits);
    ks_buf_init(&der);
    ks_buf_init(&enc);
    if (!out) {
        *status = KS_FAILURE;
        ks_err_end(marked, *status);
        return NULL;
    }
    ks_buf_init(out);
    *status = impl_legacy_check_export(pkey, cipher, limits);
    if (*status == KS_OK && password_len > lim.v[KS_LIM_MAX_PASSWORD]) *status = KS_LIMIT;
    if (*status == KS_OK) {
        fmt = ks_pkey_kind(pkey) == KS_KIND_RSA ? KS_FMT_PKCS1 : KS_FMT_SEC1;
        label = fmt == KS_FMT_PKCS1 ? "RSA PRIVATE KEY" : "EC PRIVATE KEY";
        if (!iv) {
            if (RAND_bytes(iv_gen, KS_AES_BLOCK) != 1) *status = KS_FAILURE;
            iv = iv_gen;
        }
        if (*status == KS_OK)
            *status = ks_pkey_encode(pkey, KS_ROLE_PRIVATE, KS_ENC_DER, fmt, &der);
        if (*status == KS_OK)
            *status = legacy_crypt(1, cipher, iv, password, password_len, der.data, der.len, &enc);
        if (*status == KS_OK) {
            for (i = 0; i < (int)KS_AES_BLOCK; ++i) {
                ivhex[2 * i] = hex[iv[i] >> 4];
                ivhex[2 * i + 1] = hex[iv[i] & 15];
            }
            if (!ks_buf_append(out, "-----BEGIN ", 11) || !ks_buf_append(out, label, strlen(label)) ||
                !ks_buf_append(out, "-----\nProc-Type: 4,ENCRYPTED\nDEK-Info: ", 39) ||
                !ks_buf_append(out, cipher == KS_CIPHER_AES128_CBC   ? "AES-128-CBC"
                                    : cipher == KS_CIPHER_AES192_CBC ? "AES-192-CBC"
                                                                     : "AES-256-CBC",
                               11) ||
                !ks_buf_append(out, ",", 1) || !ks_buf_append(out, ivhex, sizeof(ivhex)) ||
                !ks_buf_append(out, "\n\n", 2) || !b64_encode_lines(enc.data, enc.len, out) ||
                !ks_buf_append(out, "-----END ", 9) || !ks_buf_append(out, label, strlen(label)) ||
                !ks_buf_append(out, "-----\n", 6))
                *status = KS_FAILURE;
        }
    }
    ks_buf_free(&der);
    ks_buf_free(&enc);
    ks_err_end(marked, *status);
    if (*status != KS_OK) {
        __k_ser_buf_release(out);
        return NULL;
    }
    return out;
}

/*
 * Public entry points. Each runs its implementation through the caller-error-queue isolation
 * helper so OpenSSL errors raised here never evict, change or unmark the caller's queue.
 * A scheduling failure discards anything produced and reports KS_FAILURE.
 */

typedef struct {
    EVP_PKEY *pkey;
    int result;
} ks_args_kind;

static void ks_run_kind(void *p) {
    ks_args_kind *a = p;
    a->result = impl_kind(a->pkey);
}

int __k_ser_kind(EVP_PKEY *pkey) {
    ks_args_kind a = {pkey, 0};
    if (k_serialization_error_queue_run(ks_run_kind, NULL, &a) != K_ERRQ_STARTED) {
        return 0;
    }
    return a.result;
}

typedef struct {
    EVP_PKEY *pkey;
    int result;
} ks_args_role;

static void ks_run_role(void *p) {
    ks_args_role *a = p;
    a->result = impl_role(a->pkey);
}

int __k_ser_role(EVP_PKEY *pkey) {
    ks_args_role a = {pkey, 0};
    if (k_serialization_error_queue_run(ks_run_role, NULL, &a) != K_ERRQ_STARTED) {
        return 0;
    }
    return a.result;
}

typedef struct {
    const unsigned char *data;
    unsigned long len;
    int encoding;
    int format;
    const unsigned long *limits;
    unsigned long *info;
    int result;
} ks_args_inspect;

static void ks_run_inspect(void *p) {
    ks_args_inspect *a = p;
    a->result = impl_inspect(a->data, a->len, a->encoding, a->format, a->limits, a->info);
}

int __k_ser_inspect(const unsigned char *data, unsigned long len, int encoding, int format, const unsigned long *limits, unsigned long *info) {
    ks_args_inspect a = {data, len, encoding, format, limits, info, KS_FAILURE};
    if (k_serialization_error_queue_run(ks_run_inspect, NULL, &a) != K_ERRQ_STARTED) {
        return KS_FAILURE;
    }
    return a.result;
}

typedef struct {
    const unsigned char *data;
    unsigned long len;
    int encoding;
    int format;
    int kind;
    const unsigned char *curve;
    const unsigned long *limits;
    int *status;
    EVP_PKEY *result;
} ks_args_load_public;

static void ks_run_load_public(void *p) {
    ks_args_load_public *a = p;
    a->result = impl_load_public(a->data, a->len, a->encoding, a->format, a->kind, a->curve, a->limits, a->status);
}

static void ks_undo_load_public(void *p) {
    ks_args_load_public *a = p;
    EVP_PKEY_free(a->result);
    a->result = NULL;
}

EVP_PKEY *__k_ser_load_public(const unsigned char *data, unsigned long len, int encoding, int format, int kind, const unsigned char *curve, const unsigned long *limits, int *status) {
    ks_args_load_public a = {data, len, encoding, format, kind, curve, limits, status, NULL};
    if (k_serialization_error_queue_run(ks_run_load_public, ks_undo_load_public, &a) != K_ERRQ_STARTED) {
        *status = KS_FAILURE;
        return NULL;
    }
    return a.result;
}

typedef struct {
    const unsigned char *data;
    unsigned long len;
    int encoding;
    int format;
    int kind;
    const unsigned char *curve;
    const unsigned char *password;
    unsigned long password_len;
    int has_password;
    const unsigned long *limits;
    int *status;
    EVP_PKEY *result;
} ks_args_load_private_ex;

static void ks_run_load_private_ex(void *p) {
    ks_args_load_private_ex *a = p;
    a->result = impl_load_private_ex(a->data, a->len, a->encoding, a->format, a->kind, a->curve, a->password, a->password_len, a->has_password, a->limits, a->status);
}

static void ks_undo_load_private_ex(void *p) {
    ks_args_load_private_ex *a = p;
    EVP_PKEY_free(a->result);
    a->result = NULL;
}

EVP_PKEY *__k_ser_load_private_ex(const unsigned char *data, unsigned long len, int encoding, int format, int kind, const unsigned char *curve, const unsigned char *password, unsigned long password_len, int has_password, const unsigned long *limits, int *status) {
    ks_args_load_private_ex a = {data, len, encoding, format, kind, curve, password, password_len, has_password, limits, status, NULL};
    if (k_serialization_error_queue_run(ks_run_load_private_ex, ks_undo_load_private_ex, &a) != K_ERRQ_STARTED) {
        *status = KS_FAILURE;
        return NULL;
    }
    return a.result;
}

typedef struct {
    EVP_PKEY *pkey;
    int *status;
    EVP_PKEY *result;
} ks_args_public_of;

static void ks_run_public_of(void *p) {
    ks_args_public_of *a = p;
    a->result = impl_public_of(a->pkey, a->status);
}

static void ks_undo_public_of(void *p) {
    ks_args_public_of *a = p;
    EVP_PKEY_free(a->result);
    a->result = NULL;
}

EVP_PKEY *__k_ser_public_of(EVP_PKEY *pkey, int *status) {
    ks_args_public_of a = {pkey, status, NULL};
    if (k_serialization_error_queue_run(ks_run_public_of, ks_undo_public_of, &a) != K_ERRQ_STARTED) {
        *status = KS_FAILURE;
        return NULL;
    }
    return a.result;
}

typedef struct {
    EVP_PKEY *pkey;
    int role;
    int encoding;
    int format;
    int protection;
    const unsigned long *params;
    const unsigned long *limits;
    int result;
} ks_args_check_export;

static void ks_run_check_export(void *p) {
    ks_args_check_export *a = p;
    a->result = impl_check_export(a->pkey, a->role, a->encoding, a->format, a->protection, a->params, a->limits);
}

int __k_ser_check_export(EVP_PKEY *pkey, int role, int encoding, int format, int protection, const unsigned long *params, const unsigned long *limits) {
    ks_args_check_export a = {pkey, role, encoding, format, protection, params, limits, KS_FAILURE};
    if (k_serialization_error_queue_run(ks_run_check_export, NULL, &a) != K_ERRQ_STARTED) {
        return KS_FAILURE;
    }
    return a.result;
}

typedef struct {
    EVP_PKEY *pkey;
    int encoding;
    int format;
    int *status;
    ks_buf *result;
} ks_args_export_public;

static void ks_run_export_public(void *p) {
    ks_args_export_public *a = p;
    a->result = impl_export_public(a->pkey, a->encoding, a->format, a->status);
}

static void ks_undo_export_public(void *p) {
    ks_args_export_public *a = p;
    if (a->result) __k_ser_buf_release(a->result);
    a->result = NULL;
}

ks_buf *__k_ser_export_public(EVP_PKEY *pkey, int encoding, int format, int *status) {
    ks_args_export_public a = {pkey, encoding, format, status, NULL};
    if (k_serialization_error_queue_run(ks_run_export_public, ks_undo_export_public, &a) != K_ERRQ_STARTED) {
        *status = KS_FAILURE;
        return NULL;
    }
    return a.result;
}

typedef struct {
    EVP_PKEY *pkey;
    int encoding;
    int format;
    int protection;
    const unsigned long *params;
    const unsigned char *password;
    unsigned long password_len;
    const unsigned char *salt;
    const unsigned char *iv;
    const unsigned long *limits;
    int *status;
    ks_buf *result;
} ks_args_export_private;

static void ks_run_export_private(void *p) {
    ks_args_export_private *a = p;
    a->result = impl_export_private(a->pkey, a->encoding, a->format, a->protection, a->params, a->password, a->password_len, a->salt, a->iv, a->limits, a->status);
}

static void ks_undo_export_private(void *p) {
    ks_args_export_private *a = p;
    if (a->result) __k_ser_buf_release(a->result);
    a->result = NULL;
}

ks_buf *__k_ser_export_private(EVP_PKEY *pkey, int encoding, int format, int protection, const unsigned long *params, const unsigned char *password, unsigned long password_len, const unsigned char *salt, const unsigned char *iv, const unsigned long *limits, int *status) {
    ks_args_export_private a = {pkey, encoding, format, protection, params, password, password_len, salt, iv, limits, status, NULL};
    if (k_serialization_error_queue_run(ks_run_export_private, ks_undo_export_private, &a) != K_ERRQ_STARTED) {
        *status = KS_FAILURE;
        return NULL;
    }
    return a.result;
}

typedef struct {
    const unsigned char *data;
    unsigned long len;
    const unsigned long *limits;
    unsigned long *info;
    int result;
} ks_args_legacy_inspect;

static void ks_run_legacy_inspect(void *p) {
    ks_args_legacy_inspect *a = p;
    a->result = impl_legacy_inspect(a->data, a->len, a->limits, a->info);
}

int __k_ser_legacy_inspect(const unsigned char *data, unsigned long len, const unsigned long *limits, unsigned long *info) {
    ks_args_legacy_inspect a = {data, len, limits, info, KS_FAILURE};
    if (k_serialization_error_queue_run(ks_run_legacy_inspect, NULL, &a) != K_ERRQ_STARTED) {
        return KS_FAILURE;
    }
    return a.result;
}

typedef struct {
    const unsigned char *data;
    unsigned long len;
    int kind;
    const unsigned char *password;
    unsigned long password_len;
    int has_password;
    const unsigned long *limits;
    int *status;
    EVP_PKEY *result;
} ks_args_legacy_load_private;

static void ks_run_legacy_load_private(void *p) {
    ks_args_legacy_load_private *a = p;
    a->result = impl_legacy_load_private(a->data, a->len, a->kind, a->password, a->password_len, a->has_password, a->limits, a->status);
}

static void ks_undo_legacy_load_private(void *p) {
    ks_args_legacy_load_private *a = p;
    EVP_PKEY_free(a->result);
    a->result = NULL;
}

EVP_PKEY *__k_ser_legacy_load_private(const unsigned char *data, unsigned long len, int kind, const unsigned char *password, unsigned long password_len, int has_password, const unsigned long *limits, int *status) {
    ks_args_legacy_load_private a = {data, len, kind, password, password_len, has_password, limits, status, NULL};
    if (k_serialization_error_queue_run(ks_run_legacy_load_private, ks_undo_legacy_load_private, &a) != K_ERRQ_STARTED) {
        *status = KS_FAILURE;
        return NULL;
    }
    return a.result;
}

typedef struct {
    EVP_PKEY *pkey;
    int cipher;
    const unsigned long *limits;
    int result;
} ks_args_legacy_check_export;

static void ks_run_legacy_check_export(void *p) {
    ks_args_legacy_check_export *a = p;
    a->result = impl_legacy_check_export(a->pkey, a->cipher, a->limits);
}

int __k_ser_legacy_check_export(EVP_PKEY *pkey, int cipher, const unsigned long *limits) {
    ks_args_legacy_check_export a = {pkey, cipher, limits, KS_FAILURE};
    if (k_serialization_error_queue_run(ks_run_legacy_check_export, NULL, &a) != K_ERRQ_STARTED) {
        return KS_FAILURE;
    }
    return a.result;
}

typedef struct {
    EVP_PKEY *pkey;
    int cipher;
    const unsigned char *password;
    unsigned long password_len;
    const unsigned char *iv;
    const unsigned long *limits;
    int *status;
    ks_buf *result;
} ks_args_legacy_export_private;

static void ks_run_legacy_export_private(void *p) {
    ks_args_legacy_export_private *a = p;
    a->result = impl_legacy_export_private(a->pkey, a->cipher, a->password, a->password_len, a->iv, a->limits, a->status);
}

static void ks_undo_legacy_export_private(void *p) {
    ks_args_legacy_export_private *a = p;
    if (a->result) __k_ser_buf_release(a->result);
    a->result = NULL;
}

ks_buf *__k_ser_legacy_export_private(EVP_PKEY *pkey, int cipher, const unsigned char *password, unsigned long password_len, const unsigned char *iv, const unsigned long *limits, int *status) {
    ks_args_legacy_export_private a = {pkey, cipher, password, password_len, iv, limits, status, NULL};
    if (k_serialization_error_queue_run(ks_run_legacy_export_private, ks_undo_legacy_export_private, &a) != K_ERRQ_STARTED) {
        *status = KS_FAILURE;
        return NULL;
    }
    return a.result;
}
