/*
 * K Language standard library -- X.509 CRL parsing, inspection and verification bridge
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Direct complete CRLs (RFC 5280 section 5) only.
 *   - Input must be strict DER (ks_der_check) and also accepted by d2i_X509_CRL. The whole
 *     structure, including every entry and extension, is walked and validated by every
 *     operation; fields are spans of the caller-owned DER, nothing is re-encoded.
 *   - Semantics this bridge does not implement never fail the load: they are classified
 *     (KC_SEM_*) so the K layer can refuse to verify or consult the list. That covers
 *     deltaCRLIndicator, issuingDistributionPoint, the certificateIssuer entry extension
 *     (indirect CRLs), removeFromCRL entries and any unknown critical extension.
 *   - Signature verification binds a CRL to one SubjectPublicKeyInfo. It makes no issuer,
 *     time, trust or network decision.
 *   - Entry points run through the caller-error-queue isolation helper. Native code never
 *     calls back into K. Statuses and ks_buf results follow serialization_ffi.h.
 * Operation numbers are shared with x509_crl.k: append only.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/asn1.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <openssl/x509.h>

#include "serialization_error_queue.h"
#include "serialization_ffi.h"

#define KC_MAX_ENTRIES 65536u
#define KC_MAX_EXTENSIONS 1024u
#define KC_MAX_ENTRY_EXTENSIONS 32u
#define KC_MAX_NAME_ITEMS 1024u
#define KC_MAX_NUMBER 20u

enum {
    KC_OP_LOAD = 0, KC_OP_TBS = 1, KC_OP_SIG_ALG_DER = 2, KC_OP_SIGNATURE = 3, KC_OP_ISSUER = 4,
    KC_OP_VERSION = 5, KC_OP_THIS_UPDATE = 6, KC_OP_NEXT_UPDATE = 7, KC_OP_ENTRY_COUNT = 8,
    KC_OP_ENTRY_SERIAL = 9, KC_OP_ENTRY_TIME = 10, KC_OP_ENTRY_REASON = 11,
    KC_OP_ENTRY_INVALIDITY = 12, KC_OP_EXT_COUNT = 13, KC_OP_EXT_OID = 14,
    KC_OP_EXT_CRITICAL = 15, KC_OP_EXT_VALUE = 16, KC_OP_PEM = 17, KC_OP_CRL_NUMBER = 18,
    KC_OP_AKI = 19, KC_OP_SEMANTICS = 20, KC_OP_ALGS_MATCH = 21, KC_OP_VERIFY = 22,
    KC_OP_LOOKUP = 23, KC_OP_SIG_ALG_OID = 24, KC_OP_TBS_ALG_DER = 25
};

enum {
    KC_SEM_OK = 0, KC_SEM_DELTA = 1, KC_SEM_IDP = 2, KC_SEM_CRITICAL_EXTENSION = 3,
    KC_SEM_INDIRECT = 4, KC_SEM_CRITICAL_ENTRY_EXTENSION = 5, KC_SEM_REMOVE_FROM_CRL = 6
};

typedef struct {
    const unsigned char *p;
    size_t n;
} kc_span;

typedef struct {
    int tag;
    const unsigned char *start;
    size_t total;
    const unsigned char *val;
    size_t len;
} kc_tlv;

typedef struct {
    kc_span serial; /* magnitude, leading zero octets removed (empty for zero) */
    int64_t time;
    int has_reason, reason;
    int has_invalidity;
    int64_t invalidity;
} kc_entry;

typedef struct {
    kc_span tbs, tbs_alg, sig_alg, sig, issuer;
    int version;
    int64_t this_update, next_update;
    int has_next;
    size_t entry_count, ext_count;
    int has_number;
    kc_span number;
    int has_aki, has_keyid;
    kc_span keyid;
    int semantics;
} kc_crl;

/* Selection performed during the walk, so every operation validates the whole list. */
typedef struct {
    size_t entry_want;
    size_t ext_want;
    const unsigned char *find;
    size_t find_len;
    int have_entry, have_ext, found;
    size_t found_index;
    kc_entry entry;
    kc_span ext_oid, ext_value;
    int ext_critical;
} kc_pick;

typedef struct {
    int op;
    const unsigned char *data;
    size_t len;
    const unsigned char *data2;
    size_t len2;
    ks_limits lim;
    int encoding;
    unsigned long a;
    int status;
    long num, num2;
    ks_buf *buf;
} kc_args;

/* One TLV with a single-byte tag and a minimal definite length. */
static int kc_next(const unsigned char **p, const unsigned char *end, kc_tlv *t) {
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

static int kc_expect(const unsigned char **p, const unsigned char *end, int tag, kc_tlv *t) {
    return kc_next(p, end, t) && t->tag == tag;
}

static kc_span kc_span_of(const kc_tlv *t) {
    kc_span s;
    s.p = t->start;
    s.n = t->total;
    return s;
}

static kc_span kc_content_of(const kc_tlv *t) {
    kc_span s;
    s.p = t->val;
    s.n = t->len;
    return s;
}

static int kc_span_eq(kc_span a, kc_span b) { return a.n == b.n && (a.n == 0 || memcmp(a.p, b.p, a.n) == 0); }

static int kc_oid_is(kc_span oid, const unsigned char *known, size_t n) {
    return oid.n == n && memcmp(oid.p, known, n) == 0;
}

static const unsigned char kc_oid_reason[] = {0x55, 0x1D, 0x15};
static const unsigned char kc_oid_invalidity[] = {0x55, 0x1D, 0x18};
static const unsigned char kc_oid_cert_issuer[] = {0x55, 0x1D, 0x1D};
static const unsigned char kc_oid_number[] = {0x55, 0x1D, 0x14};
static const unsigned char kc_oid_aki[] = {0x55, 0x1D, 0x23};
static const unsigned char kc_oid_delta[] = {0x55, 0x1D, 0x1B};
static const unsigned char kc_oid_idp[] = {0x55, 0x1D, 0x1C};

/* ---------------------------------------------------------------------- time */

static int kc_days_from_civil(int y, int m, int d) {
    int era, yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int kc_digits(const unsigned char *s, size_t n, int *out) {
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
static int kc_time(const kc_tlv *t, int64_t *out) {
    static const int dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const unsigned char *s = t->val;
    int year, mon, day, hour, min, sec, off, leap, maxday;
    if (t->tag == 0x17) {
        int yy;
        if (t->len != 13 || !kc_digits(s, 2, &yy)) return 0;
        year = yy >= 50 ? 1900 + yy : 2000 + yy;
        off = 2;
    } else if (t->tag == 0x18) {
        if (t->len != 15 || !kc_digits(s, 4, &year)) return 0;
        off = 4;
    } else {
        return 0;
    }
    if (!kc_digits(s + off, 2, &mon) || !kc_digits(s + off + 2, 2, &day) ||
        !kc_digits(s + off + 4, 2, &hour) || !kc_digits(s + off + 6, 2, &min) ||
        !kc_digits(s + off + 8, 2, &sec) || s[off + 10] != 'Z')
        return 0;
    if (mon < 1 || mon > 12 || hour > 23 || min > 59 || sec > 59) return 0;
    leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    maxday = dim[mon - 1] + (mon == 2 && leap ? 1 : 0);
    if (day < 1 || day > maxday) return 0;
    *out = (int64_t)kc_days_from_civil(year, mon, day) * 86400 + hour * 3600 + min * 60 + sec;
    return 1;
}

/* ---------------------------------------------------------------- structure */

static int kc_check_alg(const kc_tlv *alg) {
    const unsigned char *p = alg->val, *end = alg->val + alg->len;
    kc_tlv oid, params;
    if (!kc_expect(&p, end, 0x06, &oid) || oid.len == 0) return KS_MALFORMED;
    if (p < end && (!kc_next(&p, end, &params) || p != end)) return KS_MALFORMED;
    return KS_OK;
}

/* A non-empty Name: RDN SETs of AttributeTypeAndValue SEQUENCEs. */
static int kc_check_name(const kc_tlv *name) {
    const unsigned char *p = name->val, *end = name->val + name->len;
    size_t items = 0;
    if (p == end) return KS_MALFORMED;
    while (p < end) {
        kc_tlv rdn, atv, oid, value;
        const unsigned char *q, *qe, *x, *xe;
        if (!kc_expect(&p, end, 0x31, &rdn) || rdn.len == 0) return KS_MALFORMED;
        q = rdn.val;
        qe = rdn.val + rdn.len;
        while (q < qe) {
            if (!kc_expect(&q, qe, 0x30, &atv)) return KS_MALFORMED;
            if (++items > KC_MAX_NAME_ITEMS) return KS_LIMIT;
            x = atv.val;
            xe = atv.val + atv.len;
            if (!kc_expect(&x, xe, 0x06, &oid) || oid.len == 0 || !kc_next(&x, xe, &value) || x != xe)
                return KS_MALFORMED;
        }
    }
    return KS_OK;
}

/* Extension ::= SEQUENCE { extnID, critical BOOLEAN DEFAULT FALSE, extnValue OCTET STRING }. */
static int kc_ext(const kc_tlv *e, kc_span *oid, int *critical, kc_span *value) {
    const unsigned char *x = e->val, *xe = e->val + e->len;
    kc_tlv o, t, v;
    if (!kc_expect(&x, xe, 0x06, &o) || o.len == 0) return KS_MALFORMED;
    *critical = 0;
    if (x < xe && *x == 0x01) {
        if (!kc_expect(&x, xe, 0x01, &t) || t.len != 1 || t.val[0] != 0xFF) return KS_MALFORMED;
        *critical = 1;
    }
    if (!kc_expect(&x, xe, 0x04, &v) || x != xe) return KS_MALFORMED;
    *oid = kc_content_of(&o);
    *value = kc_content_of(&v);
    return KS_OK;
}

static void kc_flag(kc_crl *c, int sem) {
    if (c->semantics == KC_SEM_OK) c->semantics = sem;
}

/* A non-negative minimal INTEGER of at most KC_MAX_NUMBER magnitude octets. */
static int kc_unsigned_integer(const kc_tlv *t, kc_span *magnitude) {
    size_t skip = 0;
    if (t->tag != 0x02 || t->len == 0) return KS_MALFORMED;
    if (t->val[0] & 0x80) return KS_MALFORMED;
    if (t->len > 1 && t->val[0] == 0 && !(t->val[1] & 0x80)) return KS_MALFORMED;
    while (skip < t->len && t->val[skip] == 0) ++skip;
    if (t->len - skip > KC_MAX_NUMBER) return KS_LIMIT;
    magnitude->p = t->val + skip;
    magnitude->n = t->len - skip;
    return KS_OK;
}

static int kc_crl_number(const kc_span *value, kc_crl *c) {
    const unsigned char *p = value->p;
    kc_tlv t;
    if (!kc_next(&p, value->p + value->n, &t) || p != value->p + value->n) return KS_MALFORMED;
    c->has_number = 1;
    return kc_unsigned_integer(&t, &c->number);
}

static int kc_aki(const kc_span *value, kc_crl *c) {
    const unsigned char *p = value->p, *end = value->p + value->n, *q, *qe;
    kc_tlv seq, t;
    int stage = 0;
    if (!kc_expect(&p, end, 0x30, &seq) || p != end) return KS_MALFORMED;
    q = seq.val;
    qe = seq.val + seq.len;
    c->has_aki = 1;
    while (q < qe) {
        if (!kc_next(&q, qe, &t)) return KS_MALFORMED;
        if (t.tag == 0x80 && stage < 1) {
            if (t.len == 0) return KS_MALFORMED;
            c->has_keyid = 1;
            c->keyid = kc_content_of(&t);
            stage = 1;
        } else if (t.tag == 0xA1 && stage < 2) {
            stage = 2;
        } else if (t.tag == 0x82 && stage < 3) {
            stage = 3;
        } else {
            return KS_MALFORMED;
        }
    }
    return KS_OK;
}

static int kc_crl_extensions(const kc_tlv *wrap, kc_crl *c, kc_pick *pick) {
    const unsigned char *p = wrap->val, *pe = wrap->val + wrap->len, *q, *qe, *r;
    kc_tlv seq, e, prev;
    size_t count = 0, i;
    int rc;
    if (!kc_expect(&p, pe, 0x30, &seq) || p != pe || seq.len == 0) return KS_MALFORMED;
    q = seq.val;
    qe = seq.val + seq.len;
    while (q < qe) {
        kc_span oid, value, prior_oid, prior_value;
        int critical, prior_critical;
        if (!kc_expect(&q, qe, 0x30, &e)) return KS_MALFORMED;
        if (++count > KC_MAX_EXTENSIONS) return KS_LIMIT;
        rc = kc_ext(&e, &oid, &critical, &value);
        if (rc != KS_OK) return rc;
        r = seq.val;
        for (i = 0; i + 1 < count; ++i) {
            kc_expect(&r, qe, 0x30, &prev);
            kc_ext(&prev, &prior_oid, &prior_critical, &prior_value);
            if (kc_span_eq(prior_oid, oid)) return KS_MALFORMED;
        }
        if (pick && pick->ext_want == count - 1) {
            pick->have_ext = 1;
            pick->ext_oid = oid;
            pick->ext_value = value;
            pick->ext_critical = critical;
        }
        if (kc_oid_is(oid, kc_oid_number, sizeof(kc_oid_number))) {
            if (critical) return KS_MALFORMED;
            rc = kc_crl_number(&value, c);
            if (rc != KS_OK) return rc;
        } else if (kc_oid_is(oid, kc_oid_aki, sizeof(kc_oid_aki))) {
            if (critical) return KS_MALFORMED;
            rc = kc_aki(&value, c);
            if (rc != KS_OK) return rc;
        } else if (kc_oid_is(oid, kc_oid_delta, sizeof(kc_oid_delta))) {
            kc_flag(c, KC_SEM_DELTA);
        } else if (kc_oid_is(oid, kc_oid_idp, sizeof(kc_oid_idp))) {
            kc_flag(c, KC_SEM_IDP);
        } else if (critical) {
            kc_flag(c, KC_SEM_CRITICAL_EXTENSION);
        }
    }
    c->ext_count = count;
    return KS_OK;
}

static int kc_entry_extensions(const kc_tlv *seq, kc_crl *c, kc_entry *ent) {
    const unsigned char *q = seq->val, *qe = seq->val + seq->len;
    kc_span seen[KC_MAX_ENTRY_EXTENSIONS];
    size_t count = 0, i;
    if (seq->len == 0) return KS_MALFORMED;
    while (q < qe) {
        kc_tlv e, v;
        kc_span oid, value;
        int critical, rc;
        const unsigned char *p;
        if (!kc_expect(&q, qe, 0x30, &e)) return KS_MALFORMED;
        if (count >= KC_MAX_ENTRY_EXTENSIONS) return KS_LIMIT;
        rc = kc_ext(&e, &oid, &critical, &value);
        if (rc != KS_OK) return rc;
        for (i = 0; i < count; ++i)
            if (kc_span_eq(seen[i], oid)) return KS_MALFORMED;
        seen[count++] = oid;
        p = value.p;
        if (kc_oid_is(oid, kc_oid_reason, sizeof(kc_oid_reason))) {
            int code;
            if (!kc_expect(&p, value.p + value.n, 0x0A, &v) || p != value.p + value.n || v.len != 1)
                return KS_MALFORMED;
            code = v.val[0];
            if (code == 7 || code > 10) return KS_MALFORMED;
            ent->has_reason = 1;
            ent->reason = code;
            if (code == 8) kc_flag(c, KC_SEM_REMOVE_FROM_CRL);
        } else if (kc_oid_is(oid, kc_oid_invalidity, sizeof(kc_oid_invalidity))) {
            if (!kc_expect(&p, value.p + value.n, 0x18, &v) || p != value.p + value.n ||
                !kc_time(&v, &ent->invalidity))
                return KS_MALFORMED;
            ent->has_invalidity = 1;
        } else if (kc_oid_is(oid, kc_oid_cert_issuer, sizeof(kc_oid_cert_issuer))) {
            kc_flag(c, KC_SEM_INDIRECT);
        } else if (critical) {
            kc_flag(c, KC_SEM_CRITICAL_ENTRY_EXTENSION);
        }
    }
    return KS_OK;
}

static int kc_entries(const kc_tlv *list, kc_crl *c, kc_pick *pick) {
    const unsigned char *p = list->val, *end = list->val + list->len;
    size_t count = 0;
    if (list->len == 0) return KS_MALFORMED;
    while (p < end) {
        kc_tlv e, s, t;
        const unsigned char *x, *xe;
        kc_entry ent;
        int rc;
        memset(&ent, 0, sizeof(ent));
        if (!kc_expect(&p, end, 0x30, &e)) return KS_MALFORMED;
        if (count >= KC_MAX_ENTRIES) return KS_LIMIT;
        x = e.val;
        xe = e.val + e.len;
        if (!kc_next(&x, xe, &s)) return KS_MALFORMED;
        rc = kc_unsigned_integer(&s, &ent.serial);
        if (rc != KS_OK) return rc;
        if (!kc_next(&x, xe, &t) || !kc_time(&t, &ent.time)) return KS_MALFORMED;
        if (x < xe) {
            kc_tlv exts;
            if (c->version != 2 || !kc_expect(&x, xe, 0x30, &exts) || x != xe) return KS_MALFORMED;
            rc = kc_entry_extensions(&exts, c, &ent);
            if (rc != KS_OK) return rc;
        }
        if (pick) {
            if (pick->entry_want == count) {
                pick->have_entry = 1;
                pick->entry = ent;
            }
            if (!pick->found && pick->find) {
                kc_span wanted;
                wanted.p = pick->find;
                wanted.n = pick->find_len;
                if (kc_span_eq(ent.serial, wanted)) {
                    pick->found = 1;
                    pick->found_index = count;
                }
            }
        }
        ++count;
    }
    c->entry_count = count;
    return KS_OK;
}

/* Maps a strict-DER CertificateList onto spans of der and validates all of it. */
static int kc_walk(const unsigned char *der, size_t len, kc_crl *c, kc_pick *pick) {
    const unsigned char *p = der, *end = der + len, *q, *qe, *t, *te;
    kc_tlv list, tbs, alg, sig, v, issuer, time, nxt, revoked, exts;
    int rc;
    memset(c, 0, sizeof(*c));
    if (!kc_expect(&p, end, 0x30, &list) || p != end) return KS_MALFORMED;
    q = list.val;
    qe = list.val + list.len;
    if (!kc_expect(&q, qe, 0x30, &tbs) || !kc_expect(&q, qe, 0x30, &alg) || !kc_expect(&q, qe, 0x03, &sig) ||
        q != qe)
        return KS_MALFORMED;
    if (kc_check_alg(&alg) != KS_OK || sig.len < 1 || sig.val[0] != 0) return KS_MALFORMED;
    c->tbs = kc_span_of(&tbs);
    c->sig_alg = kc_span_of(&alg);
    c->sig.p = sig.val + 1;
    c->sig.n = sig.len - 1;

    t = tbs.val;
    te = tbs.val + tbs.len;
    c->version = 1;
    if (t < te && *t == 0x02) {
        if (!kc_expect(&t, te, 0x02, &v) || v.len != 1 || v.val[0] != 1) return KS_MALFORMED;
        c->version = 2;
    }
    if (!kc_expect(&t, te, 0x30, &alg) || kc_check_alg(&alg) != KS_OK) return KS_MALFORMED;
    c->tbs_alg = kc_span_of(&alg);
    if (!kc_expect(&t, te, 0x30, &issuer)) return KS_MALFORMED;
    rc = kc_check_name(&issuer);
    if (rc != KS_OK) return rc;
    c->issuer = kc_span_of(&issuer);
    if (!kc_next(&t, te, &time) || !kc_time(&time, &c->this_update)) return KS_MALFORMED;
    if (t < te && (*t == 0x17 || *t == 0x18)) {
        if (!kc_next(&t, te, &nxt) || !kc_time(&nxt, &c->next_update)) return KS_MALFORMED;
        c->has_next = 1;
    }
    if (t < te && *t == 0x30) {
        if (!kc_expect(&t, te, 0x30, &revoked)) return KS_MALFORMED;
        rc = kc_entries(&revoked, c, pick);
        if (rc != KS_OK) return rc;
    }
    if (t < te && *t == 0xA0) {
        if (c->version != 2 || !kc_expect(&t, te, 0xA0, &exts)) return KS_MALFORMED;
        rc = kc_crl_extensions(&exts, c, pick);
        if (rc != KS_OK) return rc;
    }
    return t == te ? KS_OK : KS_MALFORMED;
}

/* ------------------------------------------------------------------ results */

static int kc_emit(kc_args *a, const void *data, size_t len) {
    ks_buf *b = malloc(sizeof(*b));
    if (!b) return KS_FAILURE;
    ks_buf_init(b);
    if (len && !ks_buf_append(b, data, len)) {
        __k_ser_buf_release(b);
        return KS_FAILURE;
    }
    a->buf = b;
    return KS_OK;
}

static int kc_emit_span(kc_args *a, kc_span s) { return kc_emit(a, s.p, s.n); }

/* A magnitude as bytes; zero is a single zero octet. */
static int kc_emit_magnitude(kc_args *a, kc_span s) {
    static const unsigned char zero = 0;
    return s.n == 0 ? kc_emit(a, &zero, 1) : kc_emit_span(a, s);
}

static kc_span kc_strip(const unsigned char *data, size_t len) {
    kc_span s;
    size_t skip = 0;
    while (skip < len && data[skip] == 0) ++skip;
    s.p = data + skip;
    s.n = len - skip;
    return s;
}

/* Dotted-decimal text of OID content octets (NUL terminated). */
static int kc_oid_text(kc_args *a, kc_span oid) {
    unsigned char tlv[64];
    const unsigned char *p = tlv;
    ASN1_OBJECT *o;
    char text[256];
    int r;
    if (oid.n == 0 || oid.n > 60) return KS_LIMIT;
    tlv[0] = 0x06;
    tlv[1] = (unsigned char)oid.n;
    memcpy(tlv + 2, oid.p, oid.n);
    o = d2i_ASN1_OBJECT(NULL, &p, (long)(oid.n + 2));
    if (!o) return KS_MALFORMED;
    r = OBJ_obj2txt(text, (int)sizeof(text), o, 1);
    ASN1_OBJECT_free(o);
    if (r <= 0 || (size_t)r >= sizeof(text)) return KS_MALFORMED;
    return kc_emit(a, text, (size_t)r + 1);
}

/* ----------------------------------------------------------------- operations */

static int kc_load(kc_args *a) {
    ks_buf der;
    const unsigned char *data = a->data, *p;
    size_t len = a->len;
    int encoding = a->encoding, rc;
    kc_crl c;
    X509_CRL *crl;

    ks_buf_init(&der);
    if (!data || len == 0) return KS_MALFORMED;
    if (len > a->lim.v[KS_LIM_MAX_INPUT]) return KS_LIMIT;
    if (encoding == KS_ENC_AUTO) {
        size_t i = 0;
        while (i < len && (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' || data[i] == '\n')) ++i;
        encoding = (i < len && data[i] == '-') ? KS_ENC_PEM : KS_ENC_DER;
    }
    if (encoding == KS_ENC_PEM) {
        char label[64];
        rc = ks_pem_decode(data, len, a->lim.v[KS_LIM_MAX_DECODED], label, sizeof(label), &der);
        if (rc != KS_OK) goto done;
        if (strcmp(label, "X509 CRL") != 0) {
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
    rc = kc_walk(data, len, &c, NULL);
    if (rc != KS_OK) goto done;
    p = data;
    crl = d2i_X509_CRL(NULL, &p, (long)len);
    if (!crl || p != data + len) rc = KS_MALFORMED;
    X509_CRL_free(crl);
    if (rc == KS_OK) rc = kc_emit(a, data, len);
done:
    ks_buf_free(&der);
    return rc;
}

/* num = 1 when the signature verifies under the SubjectPublicKeyInfo in data2; no other decision. */
static int kc_verify(kc_args *a, const kc_crl *c) {
    const unsigned char *p = a->data, *k = a->data2;
    X509_CRL *crl;
    EVP_PKEY *key;
    int rc;
    a->num = 0;
    if (!kc_span_eq(c->tbs_alg, c->sig_alg)) return KS_OK;
    crl = d2i_X509_CRL(NULL, &p, (long)a->len);
    if (!crl || p != a->data + a->len) {
        X509_CRL_free(crl);
        return KS_MALFORMED;
    }
    key = d2i_PUBKEY(NULL, &k, (long)a->len2);
    if (!key || k != a->data2 + a->len2) {
        EVP_PKEY_free(key);
        X509_CRL_free(crl);
        return KS_MALFORMED;
    }
    rc = ks_pkey_validate(key, KS_ROLE_PUBLIC, &a->lim);
    if (rc == KS_OK) a->num = X509_CRL_verify(crl, key) == 1;
    EVP_PKEY_free(key);
    X509_CRL_free(crl);
    return rc;
}

static void kc_run_op(kc_args *a) {
    kc_crl c;
    kc_pick pick;
    kc_span stripped;
    int rc;

    a->num = 0;
    a->num2 = 0;
    if (a->op == KC_OP_LOAD) {
        a->status = kc_load(a);
        return;
    }
    memset(&pick, 0, sizeof(pick));
    pick.entry_want = (size_t)a->a;
    pick.ext_want = (size_t)a->a;
    if (a->op == KC_OP_LOOKUP) {
        stripped = kc_strip(a->data2, a->len2);
        if (stripped.n == 0 || stripped.n > KC_MAX_NUMBER) {
            a->status = KS_INVALID;
            return;
        }
        pick.find = stripped.p;
        pick.find_len = stripped.n;
    }
    rc = kc_walk(a->data, a->len, &c, &pick);
    if (rc != KS_OK) goto done;
    switch (a->op) {
    case KC_OP_TBS: rc = kc_emit_span(a, c.tbs); break;
    case KC_OP_SIG_ALG_DER: rc = kc_emit_span(a, c.sig_alg); break;
    case KC_OP_TBS_ALG_DER: rc = kc_emit_span(a, c.tbs_alg); break;
    case KC_OP_SIG_ALG_OID: {
        const unsigned char *p = c.sig_alg.p;
        kc_tlv alg, oid;
        if (!kc_next(&p, c.sig_alg.p + c.sig_alg.n, &alg)) { rc = KS_MALFORMED; break; }
        p = alg.val;
        if (!kc_expect(&p, alg.val + alg.len, 0x06, &oid)) { rc = KS_MALFORMED; break; }
        rc = kc_oid_text(a, kc_content_of(&oid));
        break;
    }
    case KC_OP_SIGNATURE: rc = kc_emit_span(a, c.sig); break;
    case KC_OP_ISSUER: rc = kc_emit_span(a, c.issuer); break;
    case KC_OP_VERSION: a->num = c.version; break;
    case KC_OP_THIS_UPDATE: a->num = (long)c.this_update; break;
    case KC_OP_NEXT_UPDATE:
        a->num = (long)c.next_update;
        a->num2 = c.has_next;
        break;
    case KC_OP_ENTRY_COUNT: a->num = (long)c.entry_count; break;
    case KC_OP_ENTRY_SERIAL:
    case KC_OP_ENTRY_TIME:
    case KC_OP_ENTRY_REASON:
    case KC_OP_ENTRY_INVALIDITY:
        if (!pick.have_entry) { rc = KS_INVALID; break; }
        if (a->op == KC_OP_ENTRY_SERIAL) {
            rc = kc_emit_magnitude(a, pick.entry.serial);
        } else if (a->op == KC_OP_ENTRY_TIME) {
            a->num = (long)pick.entry.time;
        } else if (a->op == KC_OP_ENTRY_REASON) {
            a->num = pick.entry.reason;
            a->num2 = pick.entry.has_reason;
        } else {
            a->num = (long)pick.entry.invalidity;
            a->num2 = pick.entry.has_invalidity;
        }
        break;
    case KC_OP_EXT_COUNT: a->num = (long)c.ext_count; break;
    case KC_OP_EXT_OID:
    case KC_OP_EXT_CRITICAL:
    case KC_OP_EXT_VALUE:
        if (!pick.have_ext) { rc = KS_INVALID; break; }
        if (a->op == KC_OP_EXT_OID) rc = kc_oid_text(a, pick.ext_oid);
        else if (a->op == KC_OP_EXT_CRITICAL) a->num = pick.ext_critical;
        else rc = kc_emit_span(a, pick.ext_value);
        break;
    case KC_OP_PEM: {
        ks_buf *b = malloc(sizeof(*b));
        if (!b) { rc = KS_FAILURE; break; }
        ks_buf_init(b);
        rc = ks_pem_encode("X509 CRL", a->data, a->len, b);
        if (rc != KS_OK) __k_ser_buf_release(b);
        else a->buf = b;
        break;
    }
    case KC_OP_CRL_NUMBER:
        a->num = c.has_number;
        if (c.has_number) rc = kc_emit_magnitude(a, c.number);
        break;
    case KC_OP_AKI:
        a->num = c.has_aki;
        a->num2 = c.has_keyid;
        if (c.has_keyid) rc = kc_emit_span(a, c.keyid);
        break;
    case KC_OP_SEMANTICS: a->num = c.semantics; break;
    case KC_OP_ALGS_MATCH: a->num = kc_span_eq(c.tbs_alg, c.sig_alg); break;
    case KC_OP_VERIFY: rc = kc_verify(a, &c); break;
    case KC_OP_LOOKUP: a->num = pick.found ? (long)pick.found_index + 1 : 0; break;
    default: rc = KS_INVALID; break;
    }
done:
    a->status = rc;
}

static void kc_run(void *p) {
    kc_args *a = p;
    int marked = ks_err_begin();
    kc_run_op(a);
    ks_err_end(marked, a->status);
}

static void kc_undo(void *p) {
    kc_args *a = p;
    if (a->buf) __k_ser_buf_release(a->buf);
    a->buf = NULL;
}

/*
 * CRL operations (see KC_OP_*). data is the CRL DER (the encoded input for KC_OP_LOAD),
 * data2 a SubjectPublicKeyInfo (verify) or a serial magnitude (lookup). Scalars come back
 * through *num and *num2.
 */
ks_buf *__k_x509_crl(int op, const unsigned char *data, unsigned long len, const unsigned char *data2,
                     unsigned long len2, int encoding, const unsigned long *limits, unsigned long a1,
                     long *num, long *num2, int *status) {
    kc_args a;
    memset(&a, 0, sizeof(a));
    a.op = op;
    a.data = data;
    a.len = (size_t)len;
    a.data2 = data2;
    a.len2 = (size_t)len2;
    a.encoding = encoding;
    a.a = a1;
    ks_limits_from_array(&a.lim, limits);
    if (k_serialization_error_queue_run(kc_run, kc_undo, &a) != K_ERRQ_STARTED) {
        kc_undo(&a);
        a.status = KS_FAILURE;
    }
    *num = a.num;
    *num2 = a.num2;
    *status = a.status;
    if (a.status != KS_OK) {
        kc_undo(&a);
        return NULL;
    }
    return a.buf;
}
