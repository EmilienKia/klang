/*
 * K Language standard library -- X.509 certificate parsing and inspection bridge
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Immutable certificate model (stage 2: parsing and inspection only).
 *   - A kx_cert owns a private copy of the exact input DER. Every field is exposed as a
 *     span of that copy, so nothing is re-encoded and unknown fields stay reachable.
 *   - Input must be strict DER (ks_der_check: definite minimal lengths, one value, no
 *     trailing bytes, bounded depth) and must also be accepted by OpenSSL's d2i_X509.
 *   - Typed decoders cover only structural extensions (basicConstraints, keyUsage,
 *     extKeyUsage, SKI, AKI and GeneralNames); other extension values stay raw.
 *   - Nothing here validates a chain, a signature, a time or a trust anchor.
 *   - Statuses and ks_buf results follow serialization_ffi.h; text results carry a NUL
 *     terminator (the K String source layout). Entry points run through the
 *     caller-error-queue isolation helper. Native code never calls back into K.
 * Operation numbers are shared with x509.k: append only.
 */
#include <arpa/inet.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/objects.h>
#include <openssl/x509.h>

#include "serialization_error_queue.h"
#include "serialization_ffi.h"

#define KX_MAX_EXTENSIONS 1024u
#define KX_MAX_NAME_ITEMS 1024u
#define KX_MAX_GENERAL_NAMES 1024u
#define KX_MAX_OIDS 1024u
#define KX_MAX_SERIAL 64u
#define KX_MAX_OID_CONTENT 256u

enum {
    KX_C_VERSION = 0, KX_C_DER = 1, KX_C_TBS = 2, KX_C_SIG_ALG_DER = 3, KX_C_SIG_ALG_OID = 4,
    KX_C_SIG_ALG_NAME = 5, KX_C_SIG_ALG_CONSISTENT = 6, KX_C_SIGNATURE = 7, KX_C_SERIAL = 8,
    KX_C_ISSUER = 9, KX_C_SUBJECT = 10, KX_C_NOT_BEFORE = 11, KX_C_NOT_AFTER = 12,
    KX_C_NOT_BEFORE_TEXT = 13, KX_C_NOT_AFTER_TEXT = 14, KX_C_SPKI = 15, KX_C_SPKI_ALG_OID = 16,
    KX_C_EXT_COUNT = 17, KX_C_EXT_OID = 18, KX_C_EXT_CRITICAL = 19, KX_C_EXT_VALUE = 20,
    KX_C_EXT_DER = 21, KX_C_PEM = 22, KX_C_ISSUER_UID = 23, KX_C_SUBJECT_UID = 24
};

enum {
    KX_Q_NAME_CHECK = 0, KX_Q_NAME_ATTR_COUNT = 1, KX_Q_NAME_ATTR_OID = 2, KX_Q_NAME_ATTR_TAG = 3,
    KX_Q_NAME_ATTR_VALUE = 4, KX_Q_NAME_ATTR_TEXT = 5, KX_Q_NAME_RFC4514 = 6,
    KX_Q_BASIC_CONSTRAINTS = 7, KX_Q_KEY_USAGE = 8, KX_Q_OID_COUNT = 9, KX_Q_OID_AT = 10,
    KX_Q_OCTETS = 11, KX_Q_AKI_KEYID = 12, KX_Q_AKI_ISSUER = 13, KX_Q_AKI_SERIAL = 14,
    KX_Q_GN_COUNT = 15, KX_Q_GN_TYPE = 16, KX_Q_GN_VALUE = 17, KX_Q_GN_TEXT = 18
};

enum { KX_OP_PARSE = 100, KX_OP_CERT = 101, KX_OP_QUERY = 102 };

typedef struct {
    const unsigned char *p;
    size_t n;
} kx_span;

typedef struct {
    int tag;
    const unsigned char *start;
    size_t total;
    const unsigned char *val;
    size_t len;
} kx_tlv;

typedef struct {
    kx_span oid;
    kx_span value;
    kx_span whole;
    int critical;
} kx_ext;

typedef struct kx_cert {
    unsigned char *der;
    size_t der_len;
    int version;
    kx_span tbs, sig_alg, tbs_alg, sig, serial, issuer, subject, spki;
    kx_span not_before_text, not_after_text, issuer_uid, subject_uid;
    int serial_negative;
    int64_t not_before, not_after;
    kx_ext *ext;
    size_t ext_count;
} kx_cert;

typedef struct {
    int family;
    int op;
    kx_cert *cert;
    const unsigned char *data;
    size_t len;
    ks_limits lim;
    int encoding;
    unsigned long a, b;
    int status;
    long num, num2;
    ks_buf *buf;
    kx_cert *parsed;
} kx_args;

static kx_span kx_span_of(const kx_tlv *t) {
    kx_span s;
    s.p = t->start;
    s.n = t->total;
    return s;
}

static kx_span kx_content_of(const kx_tlv *t) {
    kx_span s;
    s.p = t->val;
    s.n = t->len;
    return s;
}

/* One TLV with a single-byte tag and a minimal definite length. */
static int kx_next(const unsigned char **p, const unsigned char *end, kx_tlv *t) {
    const unsigned char *s = *p;
    size_t len, nbytes, i, hdr;
    if (end - s < 2) return 0;
    if ((s[0] & 0x1f) == 0x1f) return 0;
    t->tag = s[0];
    t->start = s;
    if (s[1] < 0x80) {
        len = s[1];
        hdr = 2;
    } else {
        nbytes = s[1] & 0x7f;
        if (nbytes == 0 || nbytes > 4 || (size_t)(end - s) < 2 + nbytes) return 0;
        if (s[2] == 0) return 0;
        len = 0;
        for (i = 0; i < nbytes; ++i) len = (len << 8) | s[2 + i];
        if (len < 0x80) return 0;
        hdr = 2 + nbytes;
    }
    if ((size_t)(end - s) - hdr < len) return 0;
    t->val = s + hdr;
    t->len = len;
    t->total = hdr + len;
    *p = t->val + len;
    return 1;
}

static int kx_expect(const unsigned char **p, const unsigned char *end, int tag, kx_tlv *t) {
    return kx_next(p, end, t) && t->tag == tag;
}

/* ------------------------------------------------------------------ results */

static int kx_emit(kx_args *a, const void *data, size_t len, int nul) {
    ks_buf *b = malloc(sizeof(*b));
    if (!b) return KS_FAILURE;
    ks_buf_init(b);
    if (!ks_buf_append(b, data, len) || (nul && !ks_buf_append(b, "", 1))) {
        __k_ser_buf_release(b);
        return KS_FAILURE;
    }
    a->buf = b;
    return KS_OK;
}

static int kx_emit_span(kx_args *a, kx_span s, int nul) { return kx_emit(a, s.p, s.n, nul); }

/* Emits a DER SEQUENCE header followed by the content. */
static int kx_emit_sequence(kx_args *a, const unsigned char *content, size_t len) {
    unsigned char hdr[6];
    size_t n = 0, i, nbytes = 0;
    ks_buf *b;
    hdr[n++] = 0x30;
    if (len < 0x80) {
        hdr[n++] = (unsigned char)len;
    } else {
        size_t v = len;
        while (v) {
            ++nbytes;
            v >>= 8;
        }
        if (nbytes > 4) return KS_LIMIT;
        hdr[n++] = (unsigned char)(0x80 | nbytes);
        for (i = 0; i < nbytes; ++i) hdr[n++] = (unsigned char)(len >> (8 * (nbytes - 1 - i)));
    }
    b = malloc(sizeof(*b));
    if (!b) return KS_FAILURE;
    ks_buf_init(b);
    if (!ks_buf_append(b, hdr, n) || !ks_buf_append(b, content, len)) {
        __k_ser_buf_release(b);
        return KS_FAILURE;
    }
    a->buf = b;
    return KS_OK;
}

/* Decodes OID content octets through the public DER decoder, requiring full consumption. */
static ASN1_OBJECT *kx_oid_decode(const unsigned char *c, size_t n) {
    unsigned char tlv[KX_MAX_OID_CONTENT + 4];
    const unsigned char *p = tlv;
    size_t hdr = 2;
    ASN1_OBJECT *o;
    if (n == 0 || n > KX_MAX_OID_CONTENT) return NULL;
    tlv[0] = 0x06;
    if (n < 128) {
        tlv[1] = (unsigned char)n;
    } else {
        tlv[1] = 0x82;
        tlv[2] = (unsigned char)(n >> 8);
        tlv[3] = (unsigned char)n;
        hdr = 4;
    }
    memcpy(tlv + hdr, c, n);
    o = d2i_ASN1_OBJECT(NULL, &p, (long)(hdr + n));
    if (o && p != tlv + hdr + n) {
        ASN1_OBJECT_free(o);
        return NULL;
    }
    return o;
}

/* Dotted-decimal text of OID content octets (NUL terminated). */
static int kx_oid_text(kx_args *a, const unsigned char *c, size_t n) {
    ASN1_OBJECT *o;
    char text[KX_MAX_OID_CONTENT * 4];
    int r;
    if (n == 0 || n > KX_MAX_OID_CONTENT) return KS_LIMIT;
    o = kx_oid_decode(c, n);
    if (!o) return KS_MALFORMED;
    r = OBJ_obj2txt(text, (int)sizeof(text), o, 1);
    ASN1_OBJECT_free(o);
    if (r <= 0) return KS_MALFORMED;
    if ((size_t)r >= sizeof(text)) return KS_LIMIT;
    return kx_emit(a, text, (size_t)r, 1);
}

static int kx_oid_short_name(kx_args *a, const unsigned char *c, size_t n) {
    ASN1_OBJECT *o;
    const char *name;
    int nid;
    if (n == 0 || n > KX_MAX_OID_CONTENT) return KS_LIMIT;
    o = kx_oid_decode(c, n);
    if (!o) return KS_MALFORMED;
    nid = OBJ_obj2nid(o);
    ASN1_OBJECT_free(o);
    name = nid == NID_undef ? NULL : OBJ_nid2sn(nid);
    return kx_emit(a, name ? name : "", name ? strlen(name) : 0, 1);
}

/* ---------------------------------------------------------------- time, text */

static int kx_days_from_civil(int y, int m, int d) {
    int era, yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int kx_digits(const unsigned char *s, size_t n, int *out) {
    size_t i;
    int v = 0;
    for (i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return 0;
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return 1;
}

/* RFC 5280 UTCTime (YYMMDDHHMMSSZ) or GeneralizedTime (YYYYMMDDHHMMSSZ); UTC only. */
static int kx_time(const kx_tlv *t, int64_t *out) {
    static const int dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const unsigned char *s = t->val;
    int year, mon, day, hour, min, sec, off, leap, maxday;
    if (t->tag == 0x17) {
        int yy;
        if (t->len != 13 || !kx_digits(s, 2, &yy)) return 0;
        year = yy >= 50 ? 1900 + yy : 2000 + yy;
        off = 2;
    } else if (t->tag == 0x18) {
        if (t->len != 15 || !kx_digits(s, 4, &year)) return 0;
        off = 4;
    } else {
        return 0;
    }
    if (!kx_digits(s + off, 2, &mon) || !kx_digits(s + off + 2, 2, &day) ||
        !kx_digits(s + off + 4, 2, &hour) || !kx_digits(s + off + 6, 2, &min) ||
        !kx_digits(s + off + 8, 2, &sec) || s[off + 10] != 'Z')
        return 0;
    if (mon < 1 || mon > 12 || hour > 23 || min > 59 || sec > 59) return 0;
    leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    maxday = dim[mon - 1] + (mon == 2 && leap ? 1 : 0);
    if (day < 1 || day > maxday) return 0;
    *out = (int64_t)kx_days_from_civil(year, mon, day) * 86400 + hour * 3600 + min * 60 + sec;
    return 1;
}

static int kx_put_utf8(ks_buf *b, uint32_t cp) {
    unsigned char o[4];
    size_t n;
    if (cp < 0x80) {
        o[0] = (unsigned char)cp;
        n = 1;
    } else if (cp < 0x800) {
        o[0] = (unsigned char)(0xC0 | (cp >> 6));
        o[1] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        o[0] = (unsigned char)(0xE0 | (cp >> 12));
        o[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        o[0] = (unsigned char)(0xF0 | (cp >> 18));
        o[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        o[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        o[3] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    return ks_buf_append(b, o, n);
}

static int kx_utf8_valid(const unsigned char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = s[i];
        size_t n, k;
        uint32_t cp;
        if (c == 0) return 0;
        if (c < 0x80) {
            ++i;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF) { n = 1; cp = c & 0x1F; }
        else if (c >= 0xE0 && c <= 0xEF) { n = 2; cp = c & 0x0F; }
        else if (c >= 0xF0 && c <= 0xF4) { n = 3; cp = c & 0x07; }
        else return 0;
        if (i + n >= len) return 0;
        for (k = 1; k <= n; ++k) {
            if ((s[i + k] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if ((n == 2 && cp < 0x800) || (n == 3 && (cp < 0x10000 || cp > 0x10FFFF)) ||
            (cp >= 0xD800 && cp <= 0xDFFF))
            return 0;
        i += n + 1;
    }
    return 1;
}

static int kx_printable(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == ' ' || c == '\'' || c == '(' || c == ')' || c == '+' || c == ',' || c == '-' ||
           c == '.' || c == '/' || c == ':' || c == '=' || c == '?';
}

/* UTF-8 text of a directory string value; embedded NULs are refused. */
static int kx_value_text(kx_args *a, const kx_tlv *v) {
    const unsigned char *s = v->val;
    size_t n = v->len, i;
    ks_buf tmp;
    int rc;
    switch (v->tag) {
    case 0x0C:
        if (!kx_utf8_valid(s, n)) return KS_MALFORMED;
        return kx_emit(a, s, n, 1);
    case 0x13:
    case 0x16:
    case 0x1A:
    case 0x12:
        for (i = 0; i < n; ++i) {
            unsigned char c = s[i];
            int ok;
            if (v->tag == 0x13) ok = kx_printable(c);
            else if (v->tag == 0x16) ok = c >= 1 && c < 0x80;
            else if (v->tag == 0x1A) ok = c >= 0x20 && c < 0x7F;
            else ok = c == ' ' || (c >= '0' && c <= '9');
            if (!ok) return KS_MALFORMED;
        }
        return kx_emit(a, s, n, 1);
    case 0x1E:
    case 0x1C:
        ks_buf_init(&tmp);
        if ((v->tag == 0x1E && (n % 2)) || (v->tag == 0x1C && (n % 4))) return KS_MALFORMED;
        rc = KS_OK;
        if (v->tag == 0x1E) {
            for (i = 0; i < n && rc == KS_OK; i += 2) {
                uint32_t u = ((uint32_t)s[i] << 8) | s[i + 1];
                if (u >= 0xD800 && u <= 0xDBFF) {
                    uint32_t lo;
                    if (i + 4 > n) { rc = KS_MALFORMED; break; }
                    lo = ((uint32_t)s[i + 2] << 8) | s[i + 3];
                    if (lo < 0xDC00 || lo > 0xDFFF) { rc = KS_MALFORMED; break; }
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                    i += 2;
                } else if (u >= 0xDC00 && u <= 0xDFFF) {
                    rc = KS_MALFORMED;
                    break;
                }
                if (u == 0) { rc = KS_MALFORMED; break; }
                if (!kx_put_utf8(&tmp, u)) rc = KS_FAILURE;
            }
        } else {
            for (i = 0; i < n && rc == KS_OK; i += 4) {
                uint32_t u = ((uint32_t)s[i] << 24) | ((uint32_t)s[i + 1] << 16) |
                             ((uint32_t)s[i + 2] << 8) | s[i + 3];
                if (u == 0 || u > 0x10FFFF || (u >= 0xD800 && u <= 0xDFFF)) { rc = KS_MALFORMED; break; }
                if (!kx_put_utf8(&tmp, u)) rc = KS_FAILURE;
            }
        }
        if (rc == KS_OK) rc = kx_emit(a, tmp.data, tmp.len, 1);
        ks_buf_free(&tmp);
        return rc;
    default:
        return KS_UNSUPPORTED;
    }
}

/* ------------------------------------------------------------------- names */

/*
 * Validates a Name and optionally locates one attribute. Pass want_rdn = SIZE_MAX to
 * only validate. attr_count receives the size of the want_rdn set.
 */
static int kx_name_scan(const unsigned char *der, size_t len, size_t want_rdn, size_t want_attr,
                        size_t *rdn_count, size_t *attr_count, kx_tlv *oid, kx_tlv *val,
                        int *found) {
    const unsigned char *p = der, *end = der + len, *q, *qe;
    kx_tlv seq;
    size_t r = 0, total = 0;
    if (found) *found = 0;
    if (attr_count) *attr_count = 0;
    if (!kx_expect(&p, end, 0x30, &seq) || p != end) return KS_MALFORMED;
    q = seq.val;
    qe = seq.val + seq.len;
    while (q < qe) {
        kx_tlv set;
        const unsigned char *s, *se;
        size_t k = 0;
        if (!kx_expect(&q, qe, 0x31, &set) || set.len == 0) return KS_MALFORMED;
        s = set.val;
        se = set.val + set.len;
        while (s < se) {
            kx_tlv atv, o, v;
            const unsigned char *x, *xe;
            if (!kx_expect(&s, se, 0x30, &atv)) return KS_MALFORMED;
            x = atv.val;
            xe = atv.val + atv.len;
            if (!kx_expect(&x, xe, 0x06, &o) || !kx_next(&x, xe, &v) || x != xe) return KS_MALFORMED;
            if (++total > KX_MAX_NAME_ITEMS) return KS_LIMIT;
            if (r == want_rdn && k == want_attr) {
                if (oid) *oid = o;
                if (val) *val = v;
                if (found) *found = 1;
            }
            ++k;
        }
        if (r == want_rdn && attr_count) *attr_count = k;
        ++r;
    }
    if (rdn_count) *rdn_count = r;
    return KS_OK;
}

static int kx_name_rfc4514(kx_args *a, const unsigned char *der, size_t len) {
    const unsigned char *p = der;
    X509_NAME *name = d2i_X509_NAME(NULL, &p, (long)len);
    BIO *bio;
    char *data = NULL;
    long n;
    int rc;
    if (!name) return KS_MALFORMED;
    bio = BIO_new(BIO_s_mem());
    if (!bio) {
        X509_NAME_free(name);
        return KS_FAILURE;
    }
    if (X509_NAME_print_ex(bio, name, 0, XN_FLAG_RFC2253 & ~ASN1_STRFLGS_ESC_MSB) < 0) {
        rc = KS_FAILURE;
    } else {
        n = BIO_get_mem_data(bio, &data);
        rc = n < 0 ? KS_FAILURE : kx_emit(a, data, (size_t)n, 1);
    }
    BIO_free(bio);
    X509_NAME_free(name);
    return rc;
}

/* ------------------------------------------------------------ general names */

/* Validates GeneralNames (non-empty) and optionally locates entry `want`. */
static int kx_gn_scan(const unsigned char *der, size_t len, const ks_limits *lim, size_t want,
                      size_t *count, kx_tlv *out) {
    const unsigned char *p = der, *end = der + len, *q, *qe;
    kx_tlv seq, t;
    size_t n = 0, i;
    int num;
    if (!kx_expect(&p, end, 0x30, &seq) || p != end || seq.len == 0) return KS_MALFORMED;
    (void)lim;
    q = seq.val;
    qe = seq.val + seq.len;
    while (q < qe) {
        if (!kx_next(&q, qe, &t)) return KS_MALFORMED;
        if ((t.tag & 0xC0) != 0x80) return KS_MALFORMED;
        num = t.tag & 0x1F;
        switch (num) {
        case 0: case 3: case 5:
            if (!(t.tag & 0x20)) return KS_MALFORMED;
            break;
        case 4:
            if (!(t.tag & 0x20)) return KS_MALFORMED;
            if (kx_name_scan(t.val, t.len, (size_t)-1, 0, NULL, NULL, NULL, NULL, NULL) != KS_OK)
                return KS_MALFORMED;
            break;
        case 1: case 2: case 6:
            if (t.tag & 0x20) return KS_MALFORMED;
            for (i = 0; i < t.len; ++i)
                if (t.val[i] >= 0x80) return KS_MALFORMED;
            break;
        case 7:
            if ((t.tag & 0x20) || (t.len != 4 && t.len != 16)) return KS_MALFORMED;
            break;
        case 8:
            if ((t.tag & 0x20) || t.len == 0) return KS_MALFORMED;
            break;
        default:
            return KS_MALFORMED;
        }
        if (n == want && out) *out = t;
        if (++n > KX_MAX_GENERAL_NAMES) return KS_LIMIT;
    }
    if (count) *count = n;
    return KS_OK;
}

static int kx_gn_text(kx_args *a, const kx_tlv *t) {
    int num = t->tag & 0x1F;
    size_t i;
    char text[INET6_ADDRSTRLEN];
    switch (num) {
    case 1: case 2: case 6:
        for (i = 0; i < t->len; ++i)
            if (t->val[i] == 0) return KS_MALFORMED;
        return kx_emit(a, t->val, t->len, 1);
    case 7:
        if (!inet_ntop(t->len == 4 ? AF_INET : AF_INET6, t->val, text, sizeof(text))) return KS_FAILURE;
        return kx_emit(a, text, strlen(text), 1);
    case 8:
        return kx_oid_text(a, t->val, t->len);
    case 4:
        return kx_name_rfc4514(a, t->val, t->len);
    default:
        return KS_UNSUPPORTED;
    }
}

/* -------------------------------------------------------------- certificate */

static void kx_cert_free(kx_cert *c) {
    if (!c) return;
    free(c->ext);
    free(c->der);
    free(c);
}

static int kx_check_alg(const kx_tlv *alg) {
    const unsigned char *p = alg->val, *end = alg->val + alg->len;
    kx_tlv oid, params;
    if (!kx_expect(&p, end, 0x06, &oid)) return KS_MALFORMED;
    if (p < end && (!kx_next(&p, end, &params) || p != end)) return KS_MALFORMED;
    return KS_OK;
}

static int kx_parse_extensions(kx_cert *c, const kx_tlv *wrap) {
    const unsigned char *p = wrap->val, *pe = wrap->val + wrap->len, *q, *qe;
    kx_tlv seq, e;
    size_t count = 0, i;
    if (!kx_expect(&p, pe, 0x30, &seq) || p != pe || seq.len == 0) return KS_MALFORMED;
    q = seq.val;
    qe = seq.val + seq.len;
    while (q < qe) {
        if (!kx_expect(&q, qe, 0x30, &e)) return KS_MALFORMED;
        if (++count > KX_MAX_EXTENSIONS) return KS_LIMIT;
    }
    c->ext = calloc(count, sizeof(*c->ext));
    if (!c->ext) return KS_FAILURE;
    c->ext_count = count;
    q = seq.val;
    for (i = 0; i < count; ++i) {
        kx_tlv oid, t, value;
        const unsigned char *x, *xe;
        kx_ext *dst = &c->ext[i];
        kx_expect(&q, qe, 0x30, &e);
        x = e.val;
        xe = e.val + e.len;
        if (!kx_expect(&x, xe, 0x06, &oid)) return KS_MALFORMED;
        dst->critical = 0;
        if (x < xe && *x == 0x01) {
            if (!kx_expect(&x, xe, 0x01, &t) || t.len != 1 || t.val[0] != 0xFF) return KS_MALFORMED;
            dst->critical = 1;
        }
        if (!kx_expect(&x, xe, 0x04, &value) || x != xe) return KS_MALFORMED;
        dst->oid = kx_content_of(&oid);
        dst->value = kx_content_of(&value);
        dst->whole = kx_span_of(&e);
    }
    return KS_OK;
}

static int kx_check_spki(const kx_tlv *spki) {
    const unsigned char *p = spki->val, *end = spki->val + spki->len;
    kx_tlv alg, bits;
    if (!kx_expect(&p, end, 0x30, &alg) || kx_check_alg(&alg) != KS_OK) return KS_MALFORMED;
    if (!kx_expect(&p, end, 0x03, &bits) || p != end || bits.len < 1 || bits.val[0] > 7)
        return KS_MALFORMED;
    return KS_OK;
}

/* Maps the structure of a strict-DER certificate onto spans of c->der. */
static int kx_walk_certificate(kx_cert *c) {
    const unsigned char *p = c->der, *end = c->der + c->der_len, *q, *qe;
    kx_tlv cert, tbs, alg, sig, t, ver, serial, issuer, validity, subject, spki;
    int rc;
    if (!kx_expect(&p, end, 0x30, &cert) || p != end) return KS_MALFORMED;
    q = cert.val;
    qe = cert.val + cert.len;
    if (!kx_expect(&q, qe, 0x30, &tbs) || !kx_expect(&q, qe, 0x30, &alg) ||
        !kx_expect(&q, qe, 0x03, &sig) || q != qe)
        return KS_MALFORMED;
    if (kx_check_alg(&alg) != KS_OK || sig.len < 1 || sig.val[0] != 0) return KS_MALFORMED;
    c->tbs = kx_span_of(&tbs);
    c->sig_alg = kx_span_of(&alg);
    c->sig.p = sig.val + 1;
    c->sig.n = sig.len - 1;

    q = tbs.val;
    qe = tbs.val + tbs.len;
    c->version = 1;
    if (q < qe && *q == 0xA0) {
        const unsigned char *vp;
        if (!kx_expect(&q, qe, 0xA0, &t)) return KS_MALFORMED;
        vp = t.val;
        if (!kx_expect(&vp, t.val + t.len, 0x02, &ver) || vp != t.val + t.len || ver.len != 1 ||
            ver.val[0] == 0 || ver.val[0] > 2)
            return KS_MALFORMED;
        c->version = ver.val[0] + 1;
    }
    if (!kx_expect(&q, qe, 0x02, &serial) || serial.len == 0) return KS_MALFORMED;
    if (serial.len > KX_MAX_SERIAL) return KS_LIMIT;
    c->serial = kx_content_of(&serial);
    c->serial_negative = (serial.val[0] & 0x80) != 0;
    if (!kx_expect(&q, qe, 0x30, &t) || kx_check_alg(&t) != KS_OK) return KS_MALFORMED;
    c->tbs_alg = kx_span_of(&t);
    if (!kx_expect(&q, qe, 0x30, &issuer)) return KS_MALFORMED;
    rc = kx_name_scan(issuer.start, issuer.total, (size_t)-1, 0, NULL, NULL, NULL, NULL, NULL);
    if (rc != KS_OK) return rc;
    c->issuer = kx_span_of(&issuer);
    if (!kx_expect(&q, qe, 0x30, &validity)) return KS_MALFORMED;
    {
        const unsigned char *vp = validity.val, *ve = validity.val + validity.len;
        kx_tlv nb, na;
        if (!kx_next(&vp, ve, &nb) || !kx_next(&vp, ve, &na) || vp != ve) return KS_MALFORMED;
        if (!kx_time(&nb, &c->not_before) || !kx_time(&na, &c->not_after)) return KS_MALFORMED;
        c->not_before_text = kx_content_of(&nb);
        c->not_after_text = kx_content_of(&na);
    }
    if (!kx_expect(&q, qe, 0x30, &subject)) return KS_MALFORMED;
    rc = kx_name_scan(subject.start, subject.total, (size_t)-1, 0, NULL, NULL, NULL, NULL, NULL);
    if (rc != KS_OK) return rc;
    c->subject = kx_span_of(&subject);
    if (!kx_expect(&q, qe, 0x30, &spki) || kx_check_spki(&spki) != KS_OK) return KS_MALFORMED;
    c->spki = kx_span_of(&spki);

    if (q < qe && *q == 0x81) {
        if (c->version < 2 || !kx_expect(&q, qe, 0x81, &t) || t.len < 1 || t.val[0] > 7) return KS_MALFORMED;
        c->issuer_uid = kx_content_of(&t);
    }
    if (q < qe && *q == 0x82) {
        if (c->version < 2 || !kx_expect(&q, qe, 0x82, &t) || t.len < 1 || t.val[0] > 7) return KS_MALFORMED;
        c->subject_uid = kx_content_of(&t);
    }
    if (q < qe && *q == 0xA3) {
        if (c->version != 3 || !kx_expect(&q, qe, 0xA3, &t)) return KS_MALFORMED;
        rc = kx_parse_extensions(c, &t);
        if (rc != KS_OK) return rc;
    }
    return q == qe ? KS_OK : KS_MALFORMED;
}

static void kx_run_parse(kx_args *a) {
    ks_buf der;
    const unsigned char *data = a->data;
    size_t len = a->len;
    int encoding = a->encoding, rc = KS_OK;
    kx_cert *c = NULL;
    X509 *x = NULL;
    const unsigned char *p;

    ks_buf_init(&der);
    if (!data || len == 0) {
        rc = KS_MALFORMED;
        goto done;
    }
    if (len > a->lim.v[KS_LIM_MAX_INPUT]) {
        rc = KS_LIMIT;
        goto done;
    }
    if (encoding == KS_ENC_AUTO) {
        size_t i = 0;
        while (i < len && (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' || data[i] == '\n')) ++i;
        encoding = (i < len && data[i] == '-') ? KS_ENC_PEM : KS_ENC_DER;
    }
    if (encoding == KS_ENC_PEM) {
        char label[64];
        rc = ks_pem_decode(data, len, a->lim.v[KS_LIM_MAX_DECODED], label, sizeof(label), &der);
        if (rc != KS_OK) goto done;
        if (strcmp(label, "CERTIFICATE") != 0) {
            rc = KS_UNSUPPORTED;
            goto done;
        }
        data = der.data;
        len = der.len;
    } else if (encoding != KS_ENC_DER) {
        rc = KS_INVALID;
        goto done;
    }
    if (len > a->lim.v[KS_LIM_MAX_DECODED]) {
        rc = KS_LIMIT;
        goto done;
    }
    rc = ks_der_check(data, len, a->lim.v[KS_LIM_MAX_DEPTH]);
    if (rc != KS_OK) goto done;

    c = calloc(1, sizeof(*c));
    if (!c) {
        rc = KS_FAILURE;
        goto done;
    }
    c->der = malloc(len);
    if (!c->der) {
        rc = KS_FAILURE;
        goto done;
    }
    memcpy(c->der, data, len);
    c->der_len = len;

    p = c->der;
    x = d2i_X509(NULL, &p, (long)len);
    if (!x || p != c->der + len) {
        rc = KS_MALFORMED;
        goto done;
    }
    rc = kx_walk_certificate(c);
done:
    X509_free(x);
    ks_buf_free(&der);
    if (rc != KS_OK) {
        kx_cert_free(c);
        c = NULL;
    }
    a->status = rc;
    a->parsed = c;
}

static const kx_ext *kx_ext_at(const kx_cert *c, unsigned long i) {
    return i < c->ext_count ? &c->ext[i] : NULL;
}

static int kx_uid_emit(kx_args *a, kx_span s) {
    if (!s.p) {
        a->num = 0;
        return KS_OK;
    }
    a->num = 1;
    return kx_emit_span(a, s, 0);
}

static void kx_run_cert(kx_args *a) {
    kx_cert *c = a->cert;
    const kx_ext *e;
    kx_tlv alg, oid;
    const unsigned char *p;
    int rc = KS_OK;

    a->num = 0;
    switch (a->op) {
    case KX_C_VERSION: a->num = c->version; break;
    case KX_C_DER: rc = kx_emit(a, c->der, c->der_len, 0); break;
    case KX_C_TBS: rc = kx_emit_span(a, c->tbs, 0); break;
    case KX_C_SIG_ALG_DER: rc = kx_emit_span(a, c->sig_alg, 0); break;
    case KX_C_SIG_ALG_OID:
    case KX_C_SIG_ALG_NAME:
    case KX_C_SPKI_ALG_OID: {
        kx_span from = a->op == KX_C_SPKI_ALG_OID ? c->spki : c->sig_alg;
        p = from.p;
        if (!kx_next(&p, from.p + from.n, &alg)) { rc = KS_MALFORMED; break; }
        if (a->op == KX_C_SPKI_ALG_OID) {
            const unsigned char *ap = alg.val;
            kx_tlv inner;
            if (!kx_expect(&ap, alg.val + alg.len, 0x30, &inner)) { rc = KS_MALFORMED; break; }
            alg = inner;
        }
        p = alg.val;
        if (!kx_expect(&p, alg.val + alg.len, 0x06, &oid)) { rc = KS_MALFORMED; break; }
        rc = a->op == KX_C_SIG_ALG_NAME ? kx_oid_short_name(a, oid.val, oid.len)
                                         : kx_oid_text(a, oid.val, oid.len);
        break;
    }
    case KX_C_SIG_ALG_CONSISTENT:
        a->num = c->tbs_alg.n == c->sig_alg.n && memcmp(c->tbs_alg.p, c->sig_alg.p, c->sig_alg.n) == 0;
        break;
    case KX_C_SIGNATURE: rc = kx_emit_span(a, c->sig, 0); break;
    case KX_C_SERIAL:
        a->num = c->serial_negative;
        rc = kx_emit_span(a, c->serial, 0);
        break;
    case KX_C_ISSUER: rc = kx_emit_span(a, c->issuer, 0); break;
    case KX_C_SUBJECT: rc = kx_emit_span(a, c->subject, 0); break;
    case KX_C_NOT_BEFORE: a->num = (long)c->not_before; break;
    case KX_C_NOT_AFTER: a->num = (long)c->not_after; break;
    case KX_C_NOT_BEFORE_TEXT: rc = kx_emit_span(a, c->not_before_text, 1); break;
    case KX_C_NOT_AFTER_TEXT: rc = kx_emit_span(a, c->not_after_text, 1); break;
    case KX_C_SPKI: rc = kx_emit_span(a, c->spki, 0); break;
    case KX_C_EXT_COUNT: a->num = (long)c->ext_count; break;
    case KX_C_EXT_OID:
    case KX_C_EXT_CRITICAL:
    case KX_C_EXT_VALUE:
    case KX_C_EXT_DER:
        e = kx_ext_at(c, a->a);
        if (!e) { rc = KS_INVALID; break; }
        if (a->op == KX_C_EXT_OID) rc = kx_oid_text(a, e->oid.p, e->oid.n);
        else if (a->op == KX_C_EXT_CRITICAL) a->num = e->critical;
        else if (a->op == KX_C_EXT_VALUE) rc = kx_emit_span(a, e->value, 0);
        else rc = kx_emit_span(a, e->whole, 0);
        break;
    case KX_C_PEM: {
        ks_buf *b = malloc(sizeof(*b));
        if (!b) { rc = KS_FAILURE; break; }
        ks_buf_init(b);
        rc = ks_pem_encode("CERTIFICATE", c->der, c->der_len, b);
        if (rc != KS_OK) __k_ser_buf_release(b);
        else a->buf = b;
        break;
    }
    case KX_C_ISSUER_UID: rc = kx_uid_emit(a, c->issuer_uid); break;
    case KX_C_SUBJECT_UID: rc = kx_uid_emit(a, c->subject_uid); break;
    default: rc = KS_INVALID; break;
    }
    a->status = rc;
}

/* ----------------------------------------------------------- value queries */

static void kx_run_query(kx_args *a) {
    const unsigned char *p, *end, *q, *qe;
    kx_tlv seq, t, oid, val;
    int rc = KS_OK, found = 0;
    size_t count = 0, k;

    a->num = 0;
    a->num2 = 0;
    if (!a->data || a->len == 0) {
        a->status = KS_MALFORMED;
        return;
    }
    if (a->len > a->lim.v[KS_LIM_MAX_DECODED]) {
        a->status = KS_LIMIT;
        return;
    }
    rc = ks_der_check(a->data, a->len, a->lim.v[KS_LIM_MAX_DEPTH]);
    if (rc != KS_OK) {
        a->status = rc;
        return;
    }
    p = a->data;
    end = a->data + a->len;

    switch (a->op) {
    case KX_Q_NAME_CHECK:
        rc = kx_name_scan(a->data, a->len, (size_t)-1, 0, &count, NULL, NULL, NULL, NULL);
        a->num = (long)count;
        break;
    case KX_Q_NAME_ATTR_COUNT:
    case KX_Q_NAME_ATTR_OID:
    case KX_Q_NAME_ATTR_TAG:
    case KX_Q_NAME_ATTR_VALUE:
    case KX_Q_NAME_ATTR_TEXT:
        rc = kx_name_scan(a->data, a->len, (size_t)a->a, (size_t)a->b, NULL, &count, &oid, &val, &found);
        if (rc != KS_OK) break;
        if (a->op == KX_Q_NAME_ATTR_COUNT) {
            a->num = (long)count;
            if (count == 0) rc = KS_INVALID;
            break;
        }
        if (!found) { rc = KS_INVALID; break; }
        if (a->op == KX_Q_NAME_ATTR_OID) rc = kx_oid_text(a, oid.val, oid.len);
        else if (a->op == KX_Q_NAME_ATTR_TAG) a->num = val.tag;
        else if (a->op == KX_Q_NAME_ATTR_VALUE) rc = kx_emit(a, val.val, val.len, 0);
        else rc = kx_value_text(a, &val);
        break;
    case KX_Q_NAME_RFC4514:
        rc = kx_name_scan(a->data, a->len, (size_t)-1, 0, NULL, NULL, NULL, NULL, NULL);
        if (rc == KS_OK) rc = kx_name_rfc4514(a, a->data, a->len);
        break;
    case KX_Q_BASIC_CONSTRAINTS: {
        long path = -1;
        int ca = 0;
        if (!kx_expect(&p, end, 0x30, &seq)) { rc = KS_MALFORMED; break; }
        q = seq.val;
        qe = seq.val + seq.len;
        if (q < qe && *q == 0x01) {
            if (!kx_expect(&q, qe, 0x01, &t) || t.len != 1 || t.val[0] != 0xFF) { rc = KS_MALFORMED; break; }
            ca = 1;
        }
        if (q < qe && *q == 0x02) {
            if (!kx_expect(&q, qe, 0x02, &t) || t.len == 0 || (t.val[0] & 0x80) ||
                (t.len > 1 && t.val[0] == 0 && !(t.val[1] & 0x80))) { rc = KS_MALFORMED; break; }
            if (t.len > 4) { rc = KS_LIMIT; break; }
            path = 0;
            for (k = 0; k < t.len; ++k) path = (path << 8) | t.val[k];
        }
        if (q != qe) { rc = KS_MALFORMED; break; }
        a->num = ca;
        a->num2 = path;
        break;
    }
    case KX_Q_KEY_USAGE: {
        unsigned long mask = 0;
        size_t bit;
        if (!kx_expect(&p, end, 0x03, &t) || t.len < 2 || t.val[0] > 7) { rc = KS_MALFORMED; break; }
        if (t.len - 1 > 4) { rc = KS_LIMIT; break; }
        if (t.val[t.len - 1] & ((1u << t.val[0]) - 1u)) { rc = KS_MALFORMED; break; }
        for (k = 1; k < t.len; ++k)
            for (bit = 0; bit < 8; ++bit)
                if (t.val[k] & (0x80u >> bit)) mask |= 1ul << ((k - 1) * 8 + bit);
        a->num = (long)mask;
        break;
    }
    case KX_Q_OID_COUNT:
    case KX_Q_OID_AT:
        if (!kx_expect(&p, end, 0x30, &seq) || seq.len == 0) { rc = KS_MALFORMED; break; }
        q = seq.val;
        qe = seq.val + seq.len;
        found = 0;
        while (q < qe) {
            if (!kx_expect(&q, qe, 0x06, &t)) { rc = KS_MALFORMED; break; }
            if (count == a->a && a->op == KX_Q_OID_AT) { oid = t; found = 1; }
            if (++count > KX_MAX_OIDS) { rc = KS_LIMIT; break; }
        }
        if (rc != KS_OK) break;
        if (a->op == KX_Q_OID_COUNT) a->num = (long)count;
        else if (!found) rc = KS_INVALID;
        else rc = kx_oid_text(a, oid.val, oid.len);
        break;
    case KX_Q_OCTETS:
        if (!kx_expect(&p, end, 0x04, &t)) { rc = KS_MALFORMED; break; }
        rc = kx_emit(a, t.val, t.len, 0);
        break;
    case KX_Q_AKI_KEYID:
    case KX_Q_AKI_ISSUER:
    case KX_Q_AKI_SERIAL: {
        kx_tlv key, issuer, serial;
        int has_key = 0, has_issuer = 0, has_serial = 0;
        if (!kx_expect(&p, end, 0x30, &seq)) { rc = KS_MALFORMED; break; }
        q = seq.val;
        qe = seq.val + seq.len;
        if (q < qe && *q == 0x80) {
            if (!kx_expect(&q, qe, 0x80, &key)) { rc = KS_MALFORMED; break; }
            has_key = 1;
        }
        if (q < qe && *q == 0xA1) {
            if (!kx_expect(&q, qe, 0xA1, &issuer)) { rc = KS_MALFORMED; break; }
            has_issuer = 1;
        }
        if (q < qe && *q == 0x82) {
            if (!kx_expect(&q, qe, 0x82, &serial) || serial.len == 0) { rc = KS_MALFORMED; break; }
            has_serial = 1;
        }
        if (q != qe) { rc = KS_MALFORMED; break; }
        if (has_issuer && !has_serial) { rc = KS_MALFORMED; break; }
        if (has_serial && !has_issuer) { rc = KS_MALFORMED; break; }
        if (a->op == KX_Q_AKI_KEYID) {
            a->num = has_key;
            if (has_key) rc = kx_emit(a, key.val, key.len, 0);
        } else if (a->op == KX_Q_AKI_SERIAL) {
            a->num = has_serial;
            if (has_serial) rc = kx_emit(a, serial.val, serial.len, 0);
        } else {
            a->num = has_issuer;
            if (has_issuer) {
                rc = kx_emit_sequence(a, issuer.val, issuer.len);
                if (rc == KS_OK) {
                    rc = kx_gn_scan(a->buf->data, a->buf->len, &a->lim, (size_t)-1, NULL, NULL);
                    if (rc != KS_OK) {
                        __k_ser_buf_release(a->buf);
                        a->buf = NULL;
                    }
                }
            }
        }
        break;
    }
    case KX_Q_GN_COUNT:
    case KX_Q_GN_TYPE:
    case KX_Q_GN_VALUE:
    case KX_Q_GN_TEXT:
        rc = kx_gn_scan(a->data, a->len, &a->lim, (size_t)a->a, &count, &t);
        if (rc != KS_OK) break;
        if (a->op == KX_Q_GN_COUNT) {
            a->num = (long)count;
            break;
        }
        if (a->a >= count) { rc = KS_INVALID; break; }
        if (a->op == KX_Q_GN_TYPE) a->num = t.tag & 0x1F;
        else if (a->op == KX_Q_GN_VALUE) rc = kx_emit(a, t.val, t.len, 0);
        else rc = kx_gn_text(a, &t);
        break;
    default:
        rc = KS_INVALID;
        break;
    }
    a->status = rc;
}

/* -------------------------------------------------------------- entry points */

static void kx_run(void *p) {
    kx_args *a = p;
    int marked = ks_err_begin();
    switch (a->family) {
    case KX_OP_PARSE: kx_run_parse(a); break;
    case KX_OP_CERT: kx_run_cert(a); break;
    default: kx_run_query(a); break;
    }
    ks_err_end(marked, a->status);
}

static void kx_undo(void *p) {
    kx_args *a = p;
    if (a->buf) __k_ser_buf_release(a->buf);
    a->buf = NULL;
    kx_cert_free(a->parsed);
    a->parsed = NULL;
}

static int kx_exec(kx_args *a) {
    if (k_serialization_error_queue_run(kx_run, kx_undo, a) != K_ERRQ_STARTED) {
        kx_undo(a);
        a->status = KS_FAILURE;
    }
    return a->status;
}

/* Parses one certificate (KS_ENC_AUTO, KS_ENC_DER or KS_ENC_PEM). NULL with *status set on failure. */
kx_cert *__k_x509_parse(const unsigned char *data, unsigned long len, int encoding,
                        const unsigned long *limits, int *status) {
    kx_args a;
    memset(&a, 0, sizeof(a));
    a.family = KX_OP_PARSE;
    a.data = data;
    a.len = (size_t)len;
    a.encoding = encoding;
    ks_limits_from_array(&a.lim, limits);
    kx_exec(&a);
    *status = a.status;
    if (a.status != KS_OK) {
        kx_undo(&a);
        return NULL;
    }
    return a.parsed;
}

void __k_x509_free(kx_cert *c) { kx_cert_free(c); }

/* Field queries on a parsed certificate. *num carries scalars and presence flags. */
ks_buf *__k_x509_cert_query(kx_cert *c, int op, unsigned long a1, long *num, int *status) {
    kx_args a;
    memset(&a, 0, sizeof(a));
    *num = 0;
    if (!c) {
        *status = KS_INVALID;
        return NULL;
    }
    a.family = KX_OP_CERT;
    a.op = op;
    a.cert = c;
    a.a = a1;
    kx_exec(&a);
    *num = a.num;
    *status = a.status;
    if (a.status != KS_OK) {
        kx_undo(&a);
        return NULL;
    }
    return a.buf;
}

/* Structural queries over one DER value (a Name, an extension value, GeneralNames, ...). */
ks_buf *__k_x509_query(int op, const unsigned char *data, unsigned long len,
                       const unsigned long *limits, unsigned long a1, unsigned long b1, long *num,
                       long *num2, int *status) {
    kx_args a;
    memset(&a, 0, sizeof(a));
    a.family = KX_OP_QUERY;
    a.op = op;
    a.data = data;
    a.len = (size_t)len;
    a.a = a1;
    a.b = b1;
    ks_limits_from_array(&a.lim, limits);
    kx_exec(&a);
    *num = a.num;
    *num2 = a.num2;
    *status = a.status;
    if (a.status != KS_OK) {
        kx_undo(&a);
        return NULL;
    }
    return a.buf;
}
