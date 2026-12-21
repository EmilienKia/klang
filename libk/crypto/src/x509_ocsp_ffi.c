/*
 * K Language standard library -- X.509 OCSP request/response parsing and verification bridge
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Basic offline OCSP (RFC 6960) for one certificate and one issuer.
 *   - Input must be strict DER (ks_der_check), accepted by the OpenSSL decoder, and must
 *     re-encode to exactly the same octets; nothing else is parsed or trusted.
 *   - A request carries exactly one Request; a response exactly one SingleResponse for the
 *     cases this bridge can consult. Everything else (several requests, delegated responders,
 *     critical extensions) is classified or reported KS_UNSUPPORTED, never silently ignored.
 *   - Signature verification binds a response to one issuer certificate key. It makes no
 *     trust, time or network decision; freshness is decided by the K layer.
 *   - Entry points run through the caller-error-queue isolation helper. Native code never
 *     calls back into K and performs no I/O. Statuses and ks_buf results follow
 *     serialization_ffi.h.
 * Operation numbers are shared with x509_ocsp.k: append only.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/asn1.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <openssl/ocsp.h>
#include <openssl/x509.h>

#include "serialization_error_queue.h"
#include "serialization_ffi.h"

#define KO_MAX_EXTENSIONS 32
#define KO_MAX_NUMBER 20u
#define KO_MAX_NONCE 32u

enum {
    KO_OP_REQ_LOAD = 0, KO_OP_REQ_BUILD = 1, KO_OP_REQ_CERTID = 2, KO_OP_REQ_DIGEST = 3,
    KO_OP_REQ_NAME_HASH = 4, KO_OP_REQ_KEY_HASH = 5, KO_OP_REQ_SERIAL = 6, KO_OP_REQ_NONCE = 7,
    KO_OP_REQ_SIGNED = 8, KO_OP_REQ_SEMANTICS = 9, KO_OP_REQ_MATCH = 10,
    KO_OP_REQ_ISSUER_MATCH = 11,
    KO_OP_RESP_LOAD = 20, KO_OP_RESP_STATUS = 21, KO_OP_RESP_SEMANTICS = 22,
    KO_OP_RESP_PRODUCED_AT = 23, KO_OP_RESP_THIS_UPDATE = 24, KO_OP_RESP_NEXT_UPDATE = 25,
    KO_OP_RESP_CERT_STATUS = 26, KO_OP_RESP_REV_TIME = 27, KO_OP_RESP_REASON = 28,
    KO_OP_RESP_NONCE = 29, KO_OP_RESP_RESPONDER = 30, KO_OP_RESP_CERTID = 31,
    KO_OP_RESP_SIG_ALG = 32, KO_OP_RESP_SIGNATURE = 33, KO_OP_RESP_CERT_COUNT = 34,
    KO_OP_RESP_VERIFY = 35, KO_OP_RESP_MATCH = 36, KO_OP_RESP_RESPONDER_MATCH = 37
};

enum { KO_SEM_OK = 0, KO_SEM_CRITICAL_EXTENSION = 1, KO_SEM_CRITICAL_SINGLE_EXTENSION = 2,
       KO_SEM_RESPONSE_COUNT = 3 };

typedef struct {
    int op;
    const unsigned char *data;
    size_t len;
    const unsigned char *data2;
    size_t len2;
    const unsigned char *data3;
    size_t len3;
    ks_limits lim;
    unsigned long a;
    int status;
    long num, num2;
    ks_buf *buf;
} ko_args;

typedef struct {
    int tag;
    const unsigned char *val;
    size_t len;
} ko_tlv;

/* One TLV with a single-byte tag and a definite length; strictness is ks_der_check's job. */
static int ko_next(const unsigned char **p, const unsigned char *end, ko_tlv *t) {
    const unsigned char *s = *p;
    size_t len, nbytes, i, hdr;
    if (end - s < 2 || (s[0] & 0x1f) == 0x1f) return 0;
    t->tag = s[0];
    if (s[1] < 0x80) {
        len = s[1];
        hdr = 2;
    } else {
        nbytes = s[1] & 0x7f;
        if (nbytes == 0 || nbytes > 4 || (size_t)(end - s) < 2 + nbytes) return 0;
        len = 0;
        for (i = 0; i < nbytes; ++i) len = (len << 8) | s[2 + i];
        hdr = 2 + nbytes;
    }
    if ((size_t)(end - s) - hdr < len) return 0;
    t->val = s + hdr;
    t->len = len;
    *p = t->val + len;
    return 1;
}

static const unsigned char ko_oid_basic[] = {0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x30, 0x01, 0x01};

/* --------------------------------------------------------------------- results */

static int ko_emit(ko_args *a, const void *data, size_t len) {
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

/* Serialized hash or serial magnitude; a magnitude of zero is one zero octet. */
static int ko_emit_magnitude(ko_args *a, const unsigned char *p, size_t n) {
    static const unsigned char zero = 0;
    while (n > 1 && *p == 0) {
        ++p;
        --n;
    }
    return n == 0 ? ko_emit(a, &zero, 1) : ko_emit(a, p, n);
}

/* ----------------------------------------------------------------------- shared */

static const EVP_MD *ko_md_of_nid(int nid) {
    switch (nid) {
    case NID_sha1: return EVP_sha1();
    case NID_sha256: return EVP_sha256();
    case NID_sha384: return EVP_sha384();
    case NID_sha512: return EVP_sha512();
    default: return NULL;
    }
}

/* Digest ids shared with K: 0 SHA-1, 1 SHA-256, 2 SHA-384, 3 SHA-512. */
static int ko_nid_of_digest(unsigned long id) {
    switch (id) {
    case 0: return NID_sha1;
    case 1: return NID_sha256;
    case 2: return NID_sha384;
    case 3: return NID_sha512;
    default: return NID_undef;
    }
}

static int ko_digest_of_nid(int nid) {
    switch (nid) {
    case NID_sha1: return 0;
    case NID_sha256: return 1;
    case NID_sha384: return 2;
    default: return 3;
    }
}

/* Same octets after re-encoding, so the retained DER is the canonical one. */
static int ko_same_encoding(int encoded, const unsigned char *out, const unsigned char *in, size_t len) {
    return encoded > 0 && out && (size_t)encoded == len && memcmp(out, in, len) == 0;
}

static X509 *ko_cert(const unsigned char *data, size_t len) {
    const unsigned char *p = data;
    X509 *x;
    if (!data || len == 0) return NULL;
    x = d2i_X509(NULL, &p, (long)len);
    if (x && p != data + len) {
        X509_free(x);
        return NULL;
    }
    return x;
}

typedef X509_EXTENSION *(*ko_ext_get)(void *, int);
static X509_EXTENSION *ko_ext_req(void *o, int i) { return OCSP_REQUEST_get_ext(o, i); }
static X509_EXTENSION *ko_ext_one(void *o, int i) { return OCSP_ONEREQ_get_ext(o, i); }
static X509_EXTENSION *ko_ext_basic(void *o, int i) { return OCSP_BASICRESP_get_ext(o, i); }
static X509_EXTENSION *ko_ext_single(void *o, int i) { return OCSP_SINGLERESP_get_ext(o, i); }

/*
 * Walks an extension list: duplicates are malformed, a critical extension other than the
 * nonce sets *critical, a malformed nonce is malformed, and the nonce, when any, is returned
 * as a span of the extension (the inner OCTET STRING of RFC 8954).
 */
static int ko_exts(void *obj, int count, ko_ext_get get, int *critical, const unsigned char **nonce,
                   size_t *nonce_len) {
    int i, j;
    if (count < 0) count = 0; /* an absent extension list reports -1 */
    if (count > KO_MAX_EXTENSIONS) return KS_LIMIT;
    for (i = 0; i < count; ++i) {
        X509_EXTENSION *e = get(obj, i);
        ASN1_OBJECT *oid;
        if (!e) return KS_MALFORMED;
        oid = X509_EXTENSION_get_object(e);
        for (j = 0; j < i; ++j) {
            if (OBJ_cmp(oid, X509_EXTENSION_get_object(get(obj, j))) == 0) return KS_MALFORMED;
        }
        if (OBJ_obj2nid(oid) == NID_id_pkix_OCSP_Nonce) {
            const ASN1_OCTET_STRING *v = X509_EXTENSION_get_data(e);
            const unsigned char *p = v->data, *end = v->data + v->length;
            ko_tlv t;
            if (!nonce) continue;
            if (!ko_next(&p, end, &t) || t.tag != 0x04 || p != end || t.len == 0 ||
                t.len > KO_MAX_NONCE)
                return KS_MALFORMED;
            *nonce = t.val;
            *nonce_len = t.len;
        } else if (X509_EXTENSION_get_critical(e) > 0) {
            *critical = 1;
        }
    }
    return KS_OK;
}

static int ko_time(const ASN1_GENERALIZEDTIME *t, int64_t *out) {
    const unsigned char *s;
    ASN1_TIME *epoch;
    int days = 0, secs = 0, i, ok;
    if (!t || ASN1_STRING_type(t) != V_ASN1_GENERALIZEDTIME || ASN1_STRING_length(t) != 15)
        return KS_MALFORMED;
    s = ASN1_STRING_get0_data(t);
    for (i = 0; i < 14; ++i) {
        if (s[i] < '0' || s[i] > '9') return KS_MALFORMED;
    }
    if (s[14] != 'Z') return KS_MALFORMED;
    epoch = ASN1_TIME_set(NULL, 0);
    if (!epoch) return KS_FAILURE;
    ok = ASN1_TIME_diff(&days, &secs, epoch, t);
    ASN1_TIME_free(epoch);
    if (!ok) return KS_MALFORMED;
    *out = (int64_t)days * 86400 + secs;
    return KS_OK;
}

static int ko_id_info(OCSP_CERTID *id, int *nid, ASN1_OCTET_STRING **nh, ASN1_OCTET_STRING **kh,
                      ASN1_INTEGER **serial) {
    ASN1_OBJECT *md = NULL;
    if (!OCSP_id_get0_info(nh, &md, kh, serial, id) || !md || !*nh || !*kh) return 0;
    *nid = OBJ_obj2nid(md);
    return 1;
}

/* Two CertIDs name the same certificate: same hash algorithm, hashes and serial. */
static int ko_id_equal(OCSP_CERTID *a, OCSP_CERTID *b, int with_serial) {
    ASN1_OCTET_STRING *an, *ak, *bn, *bk;
    ASN1_INTEGER *as = NULL, *bs = NULL;
    int na, nb;
    if (!ko_id_info(a, &na, &an, &ak, &as) || !ko_id_info(b, &nb, &bn, &bk, &bs)) return 0;
    if (na != nb || ASN1_OCTET_STRING_cmp(an, bn) != 0 || ASN1_OCTET_STRING_cmp(ak, bk) != 0) return 0;
    return !with_serial || (as && bs && ASN1_INTEGER_cmp(as, bs) == 0);
}

/* Hash algorithm and size, hash lengths and a non-negative serial of at most 20 octets. */
static int ko_check_id(OCSP_CERTID *id) {
    ASN1_OCTET_STRING *nh, *kh;
    ASN1_INTEGER *serial = NULL;
    const EVP_MD *md;
    int nid;
    size_t n;
    if (!ko_id_info(id, &nid, &nh, &kh, &serial) || !serial) return KS_MALFORMED;
    if (ASN1_STRING_type(serial) == V_ASN1_NEG_INTEGER) return KS_MALFORMED;
    md = ko_md_of_nid(nid);
    if (!md) return KS_UNSUPPORTED;
    if (ASN1_STRING_length(nh) != EVP_MD_get_size(md) || ASN1_STRING_length(kh) != EVP_MD_get_size(md))
        return KS_MALFORMED;
    n = (size_t)ASN1_STRING_length(serial);
    {
        const unsigned char *s = ASN1_STRING_get0_data(serial);
        while (n > 1 && *s == 0) {
            ++s;
            --n;
        }
    }
    return n > KO_MAX_NUMBER ? KS_LIMIT : KS_OK;
}

/* ---------------------------------------------------------------------- request */

static int ko_req_parse(const unsigned char *data, size_t len, const ks_limits *lim, OCSP_REQUEST **out,
                        int *semantics, const unsigned char **nonce, size_t *nonce_len) {
    const unsigned char *p = data;
    unsigned char *enc = NULL;
    OCSP_REQUEST *req;
    OCSP_ONEREQ *one;
    int rc, critical = 0, critical_one = 0, count, encoded;

    *out = NULL;
    if (!data || len == 0) return KS_MALFORMED;
    if (len > lim->v[KS_LIM_MAX_INPUT]) return KS_LIMIT;
    rc = ks_der_check(data, len, lim->v[KS_LIM_MAX_DEPTH]);
    if (rc != KS_OK) return rc;
    req = d2i_OCSP_REQUEST(NULL, &p, (long)len);
    if (!req) return KS_MALFORMED;
    rc = KS_MALFORMED;
    if (p != data + len) goto fail;
    encoded = i2d_OCSP_REQUEST(req, &enc);
    if (!ko_same_encoding(encoded, enc, data, len)) goto fail;
    count = OCSP_request_onereq_count(req);
    if (count > 1) {
        rc = KS_UNSUPPORTED;
        goto fail;
    }
    if (count != 1) goto fail;
    one = OCSP_request_onereq_get0(req, 0);
    if (!one) goto fail;
    rc = ko_check_id(OCSP_onereq_get0_id(one));
    if (rc != KS_OK) goto fail;
    rc = ko_exts(req, OCSP_REQUEST_get_ext_count(req), ko_ext_req, &critical, nonce, nonce_len);
    if (rc != KS_OK) goto fail;
    rc = ko_exts(one, OCSP_ONEREQ_get_ext_count(one), ko_ext_one, &critical_one, NULL, NULL);
    if (rc != KS_OK) goto fail;
    if (semantics) *semantics = critical ? KO_SEM_CRITICAL_EXTENSION : critical_one ? KO_SEM_CRITICAL_SINGLE_EXTENSION : KO_SEM_OK;
    OPENSSL_free(enc);
    *out = req;
    return KS_OK;
fail:
    OPENSSL_free(enc);
    OCSP_REQUEST_free(req);
    return rc;
}

static int ko_req_build(ko_args *a) {
    X509 *cert = ko_cert(a->data, a->len), *issuer = ko_cert(a->data2, a->len2);
    const EVP_MD *md = ko_md_of_nid(ko_nid_of_digest(a->a));
    OCSP_REQUEST *req = NULL, *check = NULL;
    OCSP_CERTID *id = NULL;
    unsigned char *der = NULL, *nonce = NULL;
    int rc = KS_INVALID, n;

    if (!cert || !issuer || !md) goto done;
    if (ASN1_STRING_type(X509_get0_serialNumber(cert)) == V_ASN1_NEG_INTEGER) goto done;
    if (a->len3 > KO_MAX_NONCE) goto done;
    rc = KS_FAILURE;
    id = OCSP_cert_to_id(md, cert, issuer);
    req = OCSP_REQUEST_new();
    if (!id || !req) goto done;
    if (!OCSP_request_add0_id(req, id)) goto done;
    id = NULL;
    if (a->len3) {
        nonce = malloc(a->len3);
        if (!nonce) goto done;
        memcpy(nonce, a->data3, a->len3);
        if (OCSP_request_add1_nonce(req, nonce, (int)a->len3) != 1) goto done;
    }
    n = i2d_OCSP_REQUEST(req, &der);
    if (n <= 0) goto done;
    rc = ko_req_parse(der, (size_t)n, &a->lim, &check, NULL, NULL, NULL);
    if (rc == KS_OK) rc = ko_emit(a, der, (size_t)n);
done:
    OCSP_CERTID_free(id);
    OCSP_REQUEST_free(req);
    OCSP_REQUEST_free(check);
    OPENSSL_free(der);
    free(nonce);
    X509_free(cert);
    X509_free(issuer);
    return rc;
}

static int ko_req_op(ko_args *a) {
    OCSP_REQUEST *req = NULL;
    OCSP_CERTID *id;
    ASN1_OCTET_STRING *nh, *kh;
    ASN1_INTEGER *serial = NULL;
    const unsigned char *nonce = NULL;
    size_t nonce_len = 0;
    int rc, nid = 0, semantics = 0;

    rc = ko_req_parse(a->data, a->len, &a->lim, &req, &semantics, &nonce, &nonce_len);
    if (rc != KS_OK) return rc;
    id = OCSP_onereq_get0_id(OCSP_request_onereq_get0(req, 0));
    if (!ko_id_info(id, &nid, &nh, &kh, &serial)) {
        rc = KS_MALFORMED;
        goto done;
    }
    switch (a->op) {
    case KO_OP_REQ_LOAD: rc = ko_emit(a, a->data, a->len); break;
    case KO_OP_REQ_CERTID: {
        unsigned char *der = NULL;
        int n = i2d_OCSP_CERTID(id, &der);
        rc = n > 0 ? ko_emit(a, der, (size_t)n) : KS_FAILURE;
        OPENSSL_free(der);
        break;
    }
    case KO_OP_REQ_DIGEST: a->num = ko_digest_of_nid(nid); break;
    case KO_OP_REQ_NAME_HASH: rc = ko_emit(a, ASN1_STRING_get0_data(nh), (size_t)ASN1_STRING_length(nh)); break;
    case KO_OP_REQ_KEY_HASH: rc = ko_emit(a, ASN1_STRING_get0_data(kh), (size_t)ASN1_STRING_length(kh)); break;
    case KO_OP_REQ_SERIAL:
        rc = ko_emit_magnitude(a, ASN1_STRING_get0_data(serial), (size_t)ASN1_STRING_length(serial));
        break;
    case KO_OP_REQ_NONCE:
        a->num = nonce != NULL;
        if (nonce) rc = ko_emit(a, nonce, nonce_len);
        break;
    case KO_OP_REQ_SIGNED: a->num = OCSP_request_is_signed(req) ? 1 : 0; break;
    case KO_OP_REQ_SEMANTICS: a->num = semantics; break;
    case KO_OP_REQ_MATCH:
    case KO_OP_REQ_ISSUER_MATCH: {
        X509 *cert = NULL, *issuer;
        OCSP_CERTID *want;
        issuer = ko_cert(a->op == KO_OP_REQ_MATCH ? a->data3 : a->data2,
                         a->op == KO_OP_REQ_MATCH ? a->len3 : a->len2);
        if (a->op == KO_OP_REQ_MATCH) cert = ko_cert(a->data2, a->len2);
        if (!issuer || (a->op == KO_OP_REQ_MATCH && !cert)) {
            rc = KS_INVALID;
        } else {
            want = OCSP_cert_to_id(ko_md_of_nid(nid), cert, issuer);
            if (!want) rc = KS_FAILURE;
            else a->num = ko_id_equal(id, want, a->op == KO_OP_REQ_MATCH);
            OCSP_CERTID_free(want);
        }
        X509_free(cert);
        X509_free(issuer);
        break;
    }
    default: rc = KS_INVALID; break;
    }
done:
    OCSP_REQUEST_free(req);
    return rc;
}

/* --------------------------------------------------------------------- response */

typedef struct {
    int status;
    OCSP_BASICRESP *bs;
    OCSP_SINGLERESP *single;
    int semantics;
    const unsigned char *nonce;
    size_t nonce_len;
} ko_resp;

static void ko_resp_free(ko_resp *r) {
    OCSP_BASICRESP_free(r->bs);
    r->bs = NULL;
}

/* Wrapper walk: responseStatus and, when successful, the BasicOCSPResponse octets. */
static int ko_resp_outer(const unsigned char *data, size_t len, int *status, const unsigned char **basic,
                         size_t *basic_len) {
    const unsigned char *p = data, *end = data + len, *q, *qe;
    ko_tlv seq, st, bytes, rb, oid, octets;
    *basic = NULL;
    *basic_len = 0;
    if (!ko_next(&p, end, &seq) || seq.tag != 0x30 || p != end) return KS_MALFORMED;
    q = seq.val;
    qe = seq.val + seq.len;
    if (!ko_next(&q, qe, &st) || st.tag != 0x0A || st.len != 1) return KS_MALFORMED;
    *status = st.val[0];
    if (*status > 6 || *status == 4) return KS_MALFORMED;
    if (*status != 0) return q == qe ? KS_OK : KS_MALFORMED;
    if (!ko_next(&q, qe, &bytes) || bytes.tag != 0xA0 || q != qe) return KS_MALFORMED;
    p = bytes.val;
    if (!ko_next(&p, bytes.val + bytes.len, &rb) || rb.tag != 0x30 || p != bytes.val + bytes.len)
        return KS_MALFORMED;
    q = rb.val;
    qe = rb.val + rb.len;
    if (!ko_next(&q, qe, &oid) || oid.tag != 0x06 || !ko_next(&q, qe, &octets) || octets.tag != 0x04 ||
        q != qe)
        return KS_MALFORMED;
    if (oid.len != sizeof(ko_oid_basic) || memcmp(oid.val, ko_oid_basic, oid.len) != 0) return KS_UNSUPPORTED;
    *basic = octets.val;
    *basic_len = octets.len;
    return KS_OK;
}

static int ko_resp_parse(const unsigned char *data, size_t len, const ks_limits *lim, ko_resp *r) {
    const unsigned char *basic, *p;
    size_t basic_len;
    unsigned char *enc = NULL;
    int rc, reason = -1, critical = 0, critical_single = 0, st, encoded;
    int64_t produced, this_update, next_update, revoked;
    ASN1_GENERALIZEDTIME *rev = NULL, *thisu = NULL, *nextu = NULL;
    OCSP_CERTID *id;

    memset(r, 0, sizeof(*r));
    if (!data || len == 0) return KS_MALFORMED;
    if (len > lim->v[KS_LIM_MAX_INPUT]) return KS_LIMIT;
    rc = ks_der_check(data, len, lim->v[KS_LIM_MAX_DEPTH]);
    if (rc != KS_OK) return rc;
    rc = ko_resp_outer(data, len, &r->status, &basic, &basic_len);
    if (rc != KS_OK || r->status != 0) return rc;
    rc = ks_der_check(basic, basic_len, lim->v[KS_LIM_MAX_DEPTH]);
    if (rc != KS_OK) return rc;
    p = basic;
    r->bs = d2i_OCSP_BASICRESP(NULL, &p, (long)basic_len);
    rc = KS_MALFORMED;
    if (!r->bs || p != basic + basic_len) goto fail;
    encoded = i2d_OCSP_BASICRESP(r->bs, &enc);
    if (!ko_same_encoding(encoded, enc, basic, basic_len)) goto fail;
    if (ko_time(OCSP_resp_get0_produced_at(r->bs), &produced) != KS_OK) goto fail;
    if (OCSP_resp_count(r->bs) < 1) goto fail;
    r->single = OCSP_resp_get0(r->bs, 0);
    if (!r->single) goto fail;
    id = (OCSP_CERTID *)OCSP_SINGLERESP_get0_id(r->single);
    st = OCSP_single_get0_status(r->single, &reason, &rev, &thisu, &nextu);
    if (st < 0 || st > 2) goto fail;
    if (ko_time(thisu, &this_update) != KS_OK) goto fail;
    if (nextu && (ko_time(nextu, &next_update) != KS_OK || next_update < this_update)) goto fail;
    if (st == V_OCSP_CERTSTATUS_REVOKED && ko_time(rev, &revoked) != KS_OK) goto fail;
    if (reason < -1 || reason == 7 || reason > 10) goto fail;
    if (!id) goto fail;
    rc = ko_check_id(id);
    if (rc != KS_OK && rc != KS_UNSUPPORTED) goto fail;
    rc = ko_exts(r->bs, OCSP_BASICRESP_get_ext_count(r->bs), ko_ext_basic, &critical, &r->nonce, &r->nonce_len);
    if (rc != KS_OK) goto fail;
    rc = ko_exts(r->single, OCSP_SINGLERESP_get_ext_count(r->single), ko_ext_single, &critical_single, NULL, NULL);
    if (rc != KS_OK) goto fail;
    r->semantics = OCSP_resp_count(r->bs) != 1 ? KO_SEM_RESPONSE_COUNT
        : critical ? KO_SEM_CRITICAL_EXTENSION
        : critical_single ? KO_SEM_CRITICAL_SINGLE_EXTENSION : KO_SEM_OK;
    OPENSSL_free(enc);
    return KS_OK;
fail:
    OPENSSL_free(enc);
    ko_resp_free(r);
    return rc;
}

static int ko_pss_hash_ok(const X509_ALGOR *alg) {
    int ptype;
    const void *pval;
    const ASN1_STRING *params;
    const unsigned char *p, *end;
    ko_tlv seq, hash;
    X509_ALGOR *hash_alg;
    const unsigned char *q;
    int nid, ok;

    X509_ALGOR_get0(NULL, &ptype, &pval, alg);
    if (ptype != V_ASN1_SEQUENCE || !pval) return 0;
    params = pval;
    p = ASN1_STRING_get0_data(params);
    end = p + ASN1_STRING_length(params);
    if (!ko_next(&p, end, &seq) || seq.tag != 0x30) return 0;
    p = seq.val;
    if (!ko_next(&p, seq.val + seq.len, &hash) || hash.tag != 0xA0) return 0;
    q = hash.val;
    hash_alg = d2i_X509_ALGOR(NULL, &q, (long)hash.len);
    if (!hash_alg) return 0;
    nid = OBJ_obj2nid(hash_alg->algorithm);
    ok = nid == NID_sha224 || nid == NID_sha256 || nid == NID_sha384 || nid == NID_sha512;
    X509_ALGOR_free(hash_alg);
    return ok;
}

/* Allowed response signatures: EdDSA, ECDSA and RSA PKCS#1 / PSS with SHA-2. */
static int ko_sigalg_ok(const X509_ALGOR *alg) {
    const ASN1_OBJECT *obj;
    X509_ALGOR_get0(&obj, NULL, NULL, alg);
    switch (OBJ_obj2nid(obj)) {
    case NID_ED25519:
    case NID_ED448:
    case NID_ecdsa_with_SHA224:
    case NID_ecdsa_with_SHA256:
    case NID_ecdsa_with_SHA384:
    case NID_ecdsa_with_SHA512:
    case NID_sha224WithRSAEncryption:
    case NID_sha256WithRSAEncryption:
    case NID_sha384WithRSAEncryption:
    case NID_sha512WithRSAEncryption: return 1;
    case NID_rsassaPss: return ko_pss_hash_ok(alg);
    default: return 0;
    }
}

static int ko_resp_verify(ko_args *a, ko_resp *r) {
    X509 *issuer = ko_cert(a->data2, a->len2);
    EVP_PKEY *key;
    const X509_ALGOR *alg = OCSP_resp_get0_tbs_sigalg(r->bs);
    const ASN1_OCTET_STRING *sig = OCSP_resp_get0_signature(r->bs);
    int rc;
    a->num = 0;
    if (!issuer) return KS_INVALID;
    key = X509_get_pubkey(issuer);
    X509_free(issuer);
    if (!key) return KS_MALFORMED;
    rc = ks_pkey_validate(key, KS_ROLE_PUBLIC, &a->lim);
    if (rc == KS_OK && !ko_sigalg_ok(alg)) rc = KS_UNSUPPORTED;
    if (rc == KS_OK && (sig->flags & ASN1_STRING_FLAG_BITS_LEFT) && (sig->flags & 7) != 0) rc = KS_MALFORMED;
    if (rc == KS_OK) {
        a->num = ASN1_item_verify(ASN1_ITEM_rptr(OCSP_RESPDATA), (X509_ALGOR *)alg,
                                  (ASN1_BIT_STRING *)sig, (void *)OCSP_resp_get0_respdata(r->bs), key) == 1;
    }
    EVP_PKEY_free(key);
    return rc;
}

/* num = 1 when the responder ID names the issuer (by subject name or SHA-1 of its key bits). */
static int ko_resp_responder_match(ko_args *a, ko_resp *r) {
    X509 *issuer = ko_cert(a->data2, a->len2);
    const ASN1_OCTET_STRING *kid = NULL;
    const X509_NAME *name = NULL;
    int rc = KS_OK;
    a->num = 0;
    if (!issuer) return KS_INVALID;
    if (!OCSP_resp_get0_id(r->bs, &kid, &name)) {
        rc = KS_MALFORMED;
    } else if (name) {
        unsigned char *x = NULL, *y = NULL;
        int nx = i2d_X509_NAME((X509_NAME *)name, &x);
        int ny = i2d_X509_NAME(X509_get_subject_name(issuer), &y);
        a->num = nx > 0 && nx == ny && memcmp(x, y, (size_t)nx) == 0;
        OPENSSL_free(x);
        OPENSSL_free(y);
    } else if (kid) {
        unsigned char md[EVP_MAX_MD_SIZE];
        unsigned int n = 0;
        if (X509_pubkey_digest(issuer, EVP_sha1(), md, &n) != 1) rc = KS_FAILURE;
        else a->num = (size_t)ASN1_STRING_length(kid) == n && memcmp(ASN1_STRING_get0_data(kid), md, n) == 0;
    } else {
        rc = KS_MALFORMED;
    }
    X509_free(issuer);
    return rc;
}

static int ko_resp_op(ko_args *a) {
    ko_resp r;
    int64_t t;
    int rc, reason = -1, st;
    ASN1_GENERALIZEDTIME *rev = NULL, *thisu = NULL, *nextu = NULL;

    rc = ko_resp_parse(a->data, a->len, &a->lim, &r);
    if (rc != KS_OK) return rc;
    if (a->op == KO_OP_RESP_LOAD) {
        rc = ko_emit(a, a->data, a->len);
        goto done;
    }
    if (a->op == KO_OP_RESP_STATUS) {
        a->num = r.status;
        goto done;
    }
    if (a->op == KO_OP_RESP_SEMANTICS) {
        a->num = r.status == 0 ? r.semantics : 0;
        goto done;
    }
    if (r.status != 0) {
        rc = KS_INVALID;
        goto done;
    }
    st = OCSP_single_get0_status(r.single, &reason, &rev, &thisu, &nextu);
    switch (a->op) {
    case KO_OP_RESP_PRODUCED_AT:
        rc = ko_time(OCSP_resp_get0_produced_at(r.bs), &t);
        a->num = (long)t;
        break;
    case KO_OP_RESP_THIS_UPDATE:
        rc = ko_time(thisu, &t);
        a->num = (long)t;
        break;
    case KO_OP_RESP_NEXT_UPDATE:
        a->num2 = nextu != NULL;
        if (nextu) {
            rc = ko_time(nextu, &t);
            a->num = (long)t;
        }
        break;
    case KO_OP_RESP_CERT_STATUS: a->num = st; break;
    case KO_OP_RESP_REV_TIME:
        if (st != V_OCSP_CERTSTATUS_REVOKED) {
            rc = KS_INVALID;
        } else {
            rc = ko_time(rev, &t);
            a->num = (long)t;
        }
        break;
    case KO_OP_RESP_REASON:
        a->num = reason < 0 ? 0 : reason;
        a->num2 = st == V_OCSP_CERTSTATUS_REVOKED && reason >= 0;
        break;
    case KO_OP_RESP_NONCE:
        a->num = r.nonce != NULL;
        if (r.nonce) rc = ko_emit(a, r.nonce, r.nonce_len);
        break;
    case KO_OP_RESP_RESPONDER: {
        const ASN1_OCTET_STRING *kid = NULL;
        const X509_NAME *name = NULL;
        if (!OCSP_resp_get0_id(r.bs, &kid, &name)) {
            rc = KS_MALFORMED;
        } else if (name) {
            unsigned char *der = NULL;
            int n = i2d_X509_NAME((X509_NAME *)name, &der);
            rc = n > 0 ? ko_emit(a, der, (size_t)n) : KS_FAILURE;
            OPENSSL_free(der);
        } else if (kid) {
            a->num = 1;
            rc = ko_emit(a, ASN1_STRING_get0_data(kid), (size_t)ASN1_STRING_length(kid));
        } else {
            rc = KS_MALFORMED;
        }
        break;
    }
    case KO_OP_RESP_CERTID: {
        unsigned char *der = NULL;
        int n = i2d_OCSP_CERTID((OCSP_CERTID *)OCSP_SINGLERESP_get0_id(r.single), &der);
        rc = n > 0 ? ko_emit(a, der, (size_t)n) : KS_FAILURE;
        OPENSSL_free(der);
        break;
    }
    case KO_OP_RESP_SIG_ALG: {
        unsigned char *der = NULL;
        int n = i2d_X509_ALGOR(OCSP_resp_get0_tbs_sigalg(r.bs), &der);
        rc = n > 0 ? ko_emit(a, der, (size_t)n) : KS_FAILURE;
        OPENSSL_free(der);
        break;
    }
    case KO_OP_RESP_SIGNATURE: {
        const ASN1_OCTET_STRING *sig = OCSP_resp_get0_signature(r.bs);
        rc = ko_emit(a, ASN1_STRING_get0_data(sig), (size_t)ASN1_STRING_length(sig));
        break;
    }
    case KO_OP_RESP_CERT_COUNT: {
        const STACK_OF(X509) *certs = OCSP_resp_get0_certs(r.bs);
        a->num = certs ? sk_X509_num(certs) : 0;
        break;
    }
    case KO_OP_RESP_VERIFY: rc = ko_resp_verify(a, &r); break;
    case KO_OP_RESP_RESPONDER_MATCH: rc = ko_resp_responder_match(a, &r); break;
    case KO_OP_RESP_MATCH: {
        X509 *cert = ko_cert(a->data2, a->len2), *issuer = ko_cert(a->data3, a->len3);
        OCSP_CERTID *id = (OCSP_CERTID *)OCSP_SINGLERESP_get0_id(r.single), *want;
        ASN1_OCTET_STRING *nh, *kh;
        ASN1_INTEGER *serial;
        int nid;
        if (!cert || !issuer || !ko_id_info(id, &nid, &nh, &kh, &serial)) {
            rc = KS_INVALID;
        } else if (!ko_md_of_nid(nid)) {
            rc = KS_UNSUPPORTED;
        } else {
            want = OCSP_cert_to_id(ko_md_of_nid(nid), cert, issuer);
            if (!want) rc = KS_FAILURE;
            else a->num = ko_id_equal(id, want, 1);
            OCSP_CERTID_free(want);
        }
        X509_free(cert);
        X509_free(issuer);
        break;
    }
    default: rc = KS_INVALID; break;
    }
done:
    ko_resp_free(&r);
    return rc;
}

static void ko_run_op(ko_args *a) {
    a->num = 0;
    a->num2 = 0;
    if (a->op == KO_OP_REQ_BUILD) a->status = ko_req_build(a);
    else if (a->op >= KO_OP_REQ_LOAD && a->op <= KO_OP_REQ_ISSUER_MATCH) a->status = ko_req_op(a);
    else if (a->op >= KO_OP_RESP_LOAD && a->op <= KO_OP_RESP_RESPONDER_MATCH) a->status = ko_resp_op(a);
    else a->status = KS_INVALID;
}

static void ko_run(void *p) {
    ko_args *a = p;
    int marked = ks_err_begin();
    ko_run_op(a);
    ks_err_end(marked, a->status);
}

static void ko_undo(void *p) {
    ko_args *a = p;
    if (a->buf) __k_ser_buf_release(a->buf);
    a->buf = NULL;
}

/*
 * OCSP operations (see KO_OP_*). data is the request or response DER (the certificate for
 * KO_OP_REQ_BUILD); data2 and data3 are certificates, a nonce or empty depending on the
 * operation. Scalars come back through *num and *num2.
 */
ks_buf *__k_x509_ocsp(int op, const unsigned char *data, unsigned long len, const unsigned char *data2,
                      unsigned long len2, const unsigned char *data3, unsigned long len3,
                      const unsigned long *limits, unsigned long a1, long *num, long *num2, int *status) {
    ko_args a;
    memset(&a, 0, sizeof(a));
    a.op = op;
    a.data = data;
    a.len = (size_t)len;
    a.data2 = data2;
    a.len2 = (size_t)len2;
    a.data3 = data3;
    a.len3 = (size_t)len3;
    a.a = a1;
    ks_limits_from_array(&a.lim, limits);
    if (k_serialization_error_queue_run(ko_run, ko_undo, &a) != K_ERRQ_STARTED) {
        ko_undo(&a);
        a.status = KS_FAILURE;
    }
    *num = a.num;
    *num2 = a.num2;
    *status = a.status;
    if (a.status != KS_OK) {
        ko_undo(&a);
        return NULL;
    }
    return a.buf;
}
