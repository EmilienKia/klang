/*
 * K Language standard library -- key archive and OpenSSH serialization bridge
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Thin K adapter over serialization_pkcs12.c and serialization_ssh.c.
 *   - Keys cross as EVP_PKEY* and are shared by reference counting, never re-encoded.
 *   - ka_archive owns its keys (one reference each) and copies of the bag attributes.
 *     It is both the builder (export) and the result of a PKCS#12 load.
 *   - Statuses are KS_* (serialization_ffi.h). OpenSSH statuses are mapped here.
 *   - Variable-size outputs are ks_buf, read with __k_ser_buf_size/_copy/_release.
 *   - Credentials are borrowed with an explicit presence flag, so an empty credential
 *     is never confused with an absent one.
 *   - Native code never calls back into K.
 */
#include <stdlib.h>
#include <string.h>

#include <openssl/err.h>
#include <openssl/rand.h>

#include "serialization_ffi.h"
#include "serialization_pkcs12.h"
#include "serialization_ssh.h"

typedef struct {
    EVP_PKEY *key;
    unsigned char *name; /* NUL-terminated, or NULL */
    size_t name_len;
    unsigned char *id; /* or NULL */
    size_t id_len;
} ka_entry;

typedef struct {
    ka_entry *entries;
    size_t count;
    size_t cap;
} ka_archive;

typedef struct {
    EVP_PKEY *priv;
    EVP_PKEY *pub;
    ks_buf comment;
    unsigned long info[8];
} ka_ssh;

/* Same bounds as the PKCS#12 codec. */
#define KA_MAX_ATTR 1024u
#define KA_DEFAULT_ITERATIONS 600000u

static void ka_entry_clear(ka_entry *e) {
    EVP_PKEY_free(e->key);
    if (e->name) {
        ks_cleanse(e->name, e->name_len);
        free(e->name);
    }
    if (e->id) {
        ks_cleanse(e->id, e->id_len);
        free(e->id);
    }
    memset(e, 0, sizeof(*e));
}

ka_archive *__k_arc_new(void) { return calloc(1, sizeof(ka_archive)); }

void __k_arc_free(ka_archive *a) {
    size_t i;
    if (!a) return;
    for (i = 0; i < a->count; ++i) ka_entry_clear(&a->entries[i]);
    free(a->entries);
    free(a);
}

unsigned long __k_arc_count(const ka_archive *a) { return a ? (unsigned long)a->count : 0; }

static const ka_entry *ka_at(const ka_archive *a, unsigned long index) {
    return a && index < a->count ? &a->entries[index] : NULL;
}

static int utf8_strict(const unsigned char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = s[i];
        size_t n;
        unsigned long cp;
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
        for (size_t k = 1; k <= n; ++k) {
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

static unsigned char *dup_bytes(const unsigned char *src, size_t len, size_t extra) {
    unsigned char *p = malloc((len + extra) ? (len + extra) : 1);
    if (!p) return NULL;
    if (len) memcpy(p, src, len);
    if (extra) memset(p + len, 0, extra);
    return p;
}

static int ka_push(ka_archive *a, EVP_PKEY *key, const unsigned char *name, size_t name_len,
                   const unsigned char *id, size_t id_len) {
    if (a->count == a->cap) {
        size_t cap = a->cap ? a->cap * 2 : 4;
        ka_entry *grown = realloc(a->entries, cap * sizeof(*grown));
        if (!grown) return KS_FAILURE;
        a->entries = grown;
        a->cap = cap;
    }
    ka_entry e;
    memset(&e, 0, sizeof(e));
    if (name) {
        e.name = dup_bytes(name, name_len, 1);
        if (!e.name) return KS_FAILURE;
        e.name_len = name_len;
    }
    if (id) {
        e.id = dup_bytes(id, id_len, 0);
        if (!e.id) {
            ka_entry_clear(&e);
            return KS_FAILURE;
        }
        e.id_len = id_len;
    }
    if (EVP_PKEY_up_ref(key) != 1) {
        ka_entry_clear(&e);
        return KS_FAILURE;
    }
    e.key = key;
    a->entries[a->count++] = e;
    return KS_OK;
}

/*
 * Appends a private key with optional bag attributes. name is strict UTF-8 without a
 * terminator (name_len bytes); an absent attribute is has_* == 0, distinct from empty.
 * Validates family, curve, RSA size and role before anything is retained.
 */
int __k_arc_add(ka_archive *a, EVP_PKEY *key, const unsigned char *name, unsigned long name_len,
                int has_name, const unsigned char *id, unsigned long id_len, int has_id,
                const unsigned long *limits) {
    ks_limits lim;
    int marked, rc;
    if (!a || !key) return KS_INVALID;
    ks_limits_from_array(&lim, limits);
    if (lim.v[KS_LIM_MAX_ENTRIES] == 0) lim.v[KS_LIM_MAX_ENTRIES] = 64;
    if (a->count >= lim.v[KS_LIM_MAX_ENTRIES]) return KS_LIMIT;
    if (has_name && ((name_len && !name) || name_len > KA_MAX_ATTR || !utf8_strict(name, name_len)))
        return KS_INVALID;
    if (has_id && (!id || id_len == 0 || id_len > KA_MAX_ATTR)) return KS_INVALID;
    marked = ks_err_begin();
    rc = ks_pkey_validate(key, KS_ROLE_PRIVATE, &lim);
    ks_err_end(marked, rc);
    if (rc != KS_OK) return rc;
    return ka_push(a, key, has_name ? name : NULL, name_len, has_id ? id : NULL, id_len);
}

/* New reference, release with __k_asym_free; NULL when out of range. */
EVP_PKEY *__k_arc_key(const ka_archive *a, unsigned long index) {
    const ka_entry *e = ka_at(a, index);
    if (!e || EVP_PKEY_up_ref(e->key) != 1) return NULL;
    return e->key;
}

static ks_buf *ka_copy_buf(const unsigned char *data, size_t len) {
    ks_buf *b = malloc(sizeof(*b));
    if (!b) return NULL;
    ks_buf_init(b);
    if (len && !ks_buf_append(b, data, len)) {
        __k_ser_buf_release(b);
        return NULL;
    }
    return b;
}

int __k_arc_has_name(const ka_archive *a, unsigned long index) {
    const ka_entry *e = ka_at(a, index);
    return e && e->name ? 1 : 0;
}

int __k_arc_has_id(const ka_archive *a, unsigned long index) {
    const ka_entry *e = ka_at(a, index);
    return e && e->id ? 1 : 0;
}

/* The name including its NUL terminator (the K String source layout); NULL if absent. */
ks_buf *__k_arc_name(const ka_archive *a, unsigned long index) {
    const ka_entry *e = ka_at(a, index);
    return e && e->name ? ka_copy_buf(e->name, e->name_len + 1) : NULL;
}

ks_buf *__k_arc_id(const ka_archive *a, unsigned long index) {
    const ka_entry *e = ka_at(a, index);
    return e && e->id ? ka_copy_buf(e->id, e->id_len) : NULL;
}

/* 1 when the bytes are strict UTF-8 without NUL (comment and attribute text). */
int __k_arc_utf8_valid(const unsigned char *data, unsigned long len) {
    return len == 0 || (data && utf8_strict(data, (size_t)len));
}

/* ---- PKCS#12 ---- */

static ks_p12_secret p12_secret(const unsigned char *data, unsigned long len, int present) {
    ks_p12_secret s;
    s.data = present && len ? data : NULL;
    s.len = present ? (size_t)len : 0;
    s.present = present ? 1 : 0;
    return s;
}

/*
 * info (unsigned long[12]): 0 mac_present, 1 mac_iterations, 2 needs_encryption_secret,
 * 3 safe_count, 4 encrypted_safe_count, 5 shrouded_key_count, 6 plain_key_count,
 * 7 legacy_pbe, 8 max_iterations, 9 total_iterations, 10 kdf, 11 mac_salt_len.
 */
int __k_arc_p12_inspect(const unsigned char *data, unsigned long len, const unsigned long *limits,
                        unsigned long *info) {
    ks_p12_info in;
    int rc, i;
    for (i = 0; i < 12; ++i) info[i] = 0;
    memset(&in, 0, sizeof(in));
    rc = ks_p12_inspect(data, (size_t)len, limits, &in);
    if (rc != KS_OK) return rc;
    info[0] = (unsigned long)in.mac_present;
    info[1] = (unsigned long)in.mac_iterations;
    info[2] = (unsigned long)in.needs_encryption_secret;
    info[3] = in.safe_count;
    info[4] = in.encrypted_safe_count;
    info[5] = in.shrouded_key_count;
    info[6] = in.plain_key_count;
    info[7] = (unsigned long)in.legacy_pbe;
    info[8] = (unsigned long)in.max_iterations;
    info[9] = (unsigned long)in.total_iterations;
    info[10] = (unsigned long)in.kdf;
    info[11] = in.mac_salt_len;
    return KS_OK;
}

/* Verifies, decrypts and publishes the whole archive, or returns NULL with *status set. */
ka_archive *__k_arc_p12_load(const unsigned char *data, unsigned long len,
                             const unsigned char *enc, unsigned long enc_len, int enc_present,
                             const unsigned char *mac, unsigned long mac_len, int mac_present,
                             const unsigned long *limits, int *status) {
    ks_p12_secret e = p12_secret(enc, enc_len, enc_present);
    ks_p12_secret m = p12_secret(mac, mac_len, mac_present);
    ks_p12_archive *loaded = NULL;
    ka_archive *out = NULL;
    size_t i, n;
    *status = ks_p12_load(data, (size_t)len, &e, &m, limits, &loaded);
    if (*status != KS_OK) return NULL;
    out = __k_arc_new();
    if (!out) {
        ks_p12_archive_free(loaded);
        *status = KS_FAILURE;
        return NULL;
    }
    n = ks_p12_archive_count(loaded);
    for (i = 0; i < n && *status == KS_OK; ++i) {
        EVP_PKEY *key = ks_p12_archive_key(loaded, i);
        const char *name = ks_p12_archive_friendly_name(loaded, i);
        size_t id_len = 0;
        const unsigned char *id = ks_p12_archive_local_id(loaded, i, &id_len);
        if (!key) {
            *status = KS_FAILURE;
            break;
        }
        *status = ka_push(out, key, (const unsigned char *)name, name ? strlen(name) : 0, id, id_len);
        EVP_PKEY_free(key); /* ka_push took its own reference */
    }
    ks_p12_archive_free(loaded);
    if (*status != KS_OK) {
        __k_arc_free(out);
        return NULL;
    }
    return out;
}

static int p12_check_cost(size_t count, unsigned long enc_iter, unsigned long mac_iter,
                          const ks_limits *lim) {
    uint64_t max_cpu = lim->v[KS_LIM_MAX_CPU] ? lim->v[KS_LIM_MAX_CPU] : 20000000;
    uint64_t max_entries = lim->v[KS_LIM_MAX_ENTRIES] ? lim->v[KS_LIM_MAX_ENTRIES] : 64;
    uint64_t e = enc_iter ? enc_iter : KA_DEFAULT_ITERATIONS;
    uint64_t m = mac_iter ? mac_iter : KA_DEFAULT_ITERATIONS;
    if (count == 0 || count > max_entries) return KS_INVALID;
    if (e > INT32_MAX || m > INT32_MAX || e > max_cpu || m > max_cpu || m + e * count > max_cpu)
        return KS_LIMIT;
    return KS_OK;
}

/* Validates shape and cost before any credential is resolved. */
int __k_arc_p12_check_export(const ka_archive *a, unsigned long enc_iter, unsigned long mac_iter,
                             const unsigned long *limits) {
    ks_limits lim;
    ks_limits_from_array(&lim, limits);
    return p12_check_cost(a ? a->count : 0, enc_iter, mac_iter, &lim);
}

ks_buf *__k_arc_p12_export(const ka_archive *a, unsigned long enc_iter, unsigned long mac_iter,
                           const unsigned char *enc, unsigned long enc_len, int enc_present,
                           const unsigned char *mac, unsigned long mac_len, int mac_present,
                           const unsigned long *limits, int *status) {
    ks_limits lim;
    ks_p12_entry *entries;
    ks_p12_export_params params;
    ks_p12_secret e = p12_secret(enc, enc_len, enc_present);
    ks_p12_secret m = p12_secret(mac, mac_len, mac_present);
    ks_p12_bytes bytes = {NULL, 0};
    ks_buf *out = NULL;
    size_t i;
    ks_limits_from_array(&lim, limits);
    *status = p12_check_cost(a ? a->count : 0, enc_iter, mac_iter, &lim);
    if (*status != KS_OK) return NULL;
    entries = calloc(a->count, sizeof(*entries));
    if (!entries) {
        *status = KS_FAILURE;
        return NULL;
    }
    for (i = 0; i < a->count; ++i) {
        entries[i].key = a->entries[i].key;
        entries[i].friendly_name = (const char *)a->entries[i].name;
        entries[i].local_id = a->entries[i].id;
        entries[i].local_id_len = a->entries[i].id_len;
    }
    params.enc_iterations = enc_iter;
    params.mac_iterations = mac_iter;
    *status = ks_p12_export(entries, a->count, &params, &e, &m, limits, &bytes);
    free(entries);
    if (*status == KS_OK) {
        out = ka_copy_buf(bytes.data, bytes.len);
        if (!out) *status = KS_FAILURE;
    }
    ks_p12_bytes_free(&bytes);
    return out;
}

/* ---- OpenSSH ---- */

/* limits (unsigned long[6]): max_input, max_rounds, max_salt, max_password, min_rsa, max_rsa. */
static void ssh_limits(klang_ssh_limits *l, const unsigned long *a) {
    memset(l, 0, sizeof(*l));
    if (!a) return;
    l->max_input = (size_t)a[0];
    l->max_rounds = (uint32_t)a[1];
    l->max_salt = (uint32_t)a[2];
    l->max_password = (size_t)a[3];
    l->min_rsa_bits = (uint32_t)a[4];
    l->max_rsa_bits = (uint32_t)a[5];
}

static int ssh_map(int rc) {
    switch (rc) {
    case KLANG_SSH_OK: return KS_OK;
    case KLANG_SSH_INVALID: return KS_MALFORMED;
    case KLANG_SSH_UNSUPPORTED: return KS_UNSUPPORTED;
    case KLANG_SSH_LIMIT: return KS_LIMIT;
    case KLANG_SSH_AUTH: return KS_AUTH;
    case KLANG_SSH_NEED_PASSWORD: return KS_NEEDS_SECRET;
    case KLANG_SSH_MISMATCH: return KS_MISMATCH;
    case KLANG_SSH_KEY_REJECTED: return KS_MALFORMED;
    case KLANG_SSH_ARGUMENT:
    case KLANG_SSH_NOT_PRIVATE: return KS_INVALID;
    default: return KS_FAILURE; /* OPENSSL, MEMORY, KDF */
    }
}

static void ssh_info_fill(unsigned long *dst, const klang_ssh_info *in) {
    dst[0] = (unsigned long)in->key_type;
    dst[1] = in->bits;
    dst[2] = (unsigned long)in->encrypted;
    dst[3] = (unsigned long)in->cipher;
    dst[4] = (unsigned long)in->kdf;
    dst[5] = in->rounds;
    dst[6] = in->salt_len;
    dst[7] = 0;
}

static void ssh_free(ka_ssh *r) {
    if (!r) return;
    EVP_PKEY_free(r->priv);
    EVP_PKEY_free(r->pub);
    ks_buf_free(&r->comment);
    free(r);
}

static ka_ssh *ssh_new(void) {
    ka_ssh *r = calloc(1, sizeof(*r));
    if (r) ks_buf_init(&r->comment);
    return r;
}

static int ssh_take_comment(ka_ssh *r, uint8_t *comment, size_t len) {
    int ok = !len || ks_buf_append(&r->comment, comment, len);
    klang_ssh_free(comment, len);
    return ok ? KS_OK : KS_FAILURE;
}

void __k_arc_ssh_result_free(ka_ssh *r) { ssh_free(r); }

/* New references, release with __k_asym_free; priv is NULL for public imports. */
EVP_PKEY *__k_arc_ssh_result_priv(const ka_ssh *r) {
    if (!r || !r->priv || EVP_PKEY_up_ref(r->priv) != 1) return NULL;
    return r->priv;
}

EVP_PKEY *__k_arc_ssh_result_pub(const ka_ssh *r) {
    if (!r || !r->pub || EVP_PKEY_up_ref(r->pub) != 1) return NULL;
    return r->pub;
}

ks_buf *__k_arc_ssh_result_comment(const ka_ssh *r) {
    return r ? ka_copy_buf(r->comment.data, r->comment.len) : NULL;
}

/* info: 0 key_type, 1 bits, 2 encrypted, 3 cipher, 4 kdf, 5 rounds, 6 salt_len. */
unsigned long __k_arc_ssh_result_info(const ka_ssh *r, int which) {
    return r && which >= 0 && which < 8 ? r->info[which] : 0;
}

/* Public text line (text != 0) or RFC 4253 blob. */
ka_ssh *__k_arc_ssh_parse_public(const unsigned char *data, unsigned long len, int text,
                                 const unsigned long *limits, int *status) {
    klang_ssh_limits lim;
    klang_ssh_info info;
    ka_ssh *r = ssh_new();
    uint8_t *comment = NULL;
    size_t comment_len = 0;
    int marked, rc;
    if (!r) {
        *status = KS_FAILURE;
        return NULL;
    }
    ssh_limits(&lim, limits);
    memset(&info, 0, sizeof(info));
    marked = ks_err_begin();
    if (text)
        rc = klang_ssh_public_parse_text(data, (size_t)len, &lim, &r->pub, &info, &comment, &comment_len);
    else
        rc = klang_ssh_public_parse_blob(data, (size_t)len, &lim, &r->pub, &info);
    *status = ssh_map(rc);
    if (*status == KS_OK) *status = ssh_take_comment(r, comment, comment_len);
    ks_err_end(marked, *status);
    if (*status != KS_OK) {
        ssh_free(r);
        return NULL;
    }
    ssh_info_fill(r->info, &info);
    return r;
}

/* Cost and public metadata only; info as ka_ssh result info, no password needed. */
int __k_arc_ssh_inspect(const unsigned char *data, unsigned long len, const unsigned long *limits,
                        unsigned long *info) {
    klang_ssh_limits lim;
    klang_ssh_info in;
    int marked, rc, i;
    for (i = 0; i < 8; ++i) info[i] = 0;
    memset(&in, 0, sizeof(in));
    ssh_limits(&lim, limits);
    marked = ks_err_begin();
    rc = ssh_map(klang_ssh_private_inspect(data, (size_t)len, &lim, &in, NULL));
    ks_err_end(marked, rc);
    if (rc == KS_OK) ssh_info_fill(info, &in);
    return rc;
}

ka_ssh *__k_arc_ssh_decode_private(const unsigned char *data, unsigned long len,
                                   const unsigned char *password, unsigned long password_len,
                                   int has_password, const unsigned long *limits, int *status) {
    klang_ssh_limits lim;
    klang_ssh_info info;
    ka_ssh *r = ssh_new();
    uint8_t *comment = NULL;
    size_t comment_len = 0;
    int marked, rc;
    if (!r) {
        *status = KS_FAILURE;
        return NULL;
    }
    ssh_limits(&lim, limits);
    memset(&info, 0, sizeof(info));
    marked = ks_err_begin();
    if (has_password && password_len == 0) {
        rc = KLANG_SSH_ARGUMENT; /* OpenSSH passphrases are never empty */
    } else {
        rc = klang_ssh_private_decode(data, (size_t)len, has_password ? password : NULL,
                                      (size_t)password_len, &lim, &r->priv, &r->pub, &comment,
                                      &comment_len, &info);
    }
    *status = ssh_map(rc);
    if (*status == KS_OK) *status = ssh_take_comment(r, comment, comment_len);
    ks_err_end(marked, *status);
    if (*status != KS_OK) {
        ssh_free(r);
        return NULL;
    }
    ssh_info_fill(r->info, &info);
    return r;
}

ks_buf *__k_arc_ssh_export_public(EVP_PKEY *key, int text, const unsigned char *comment,
                                  unsigned long comment_len, const unsigned long *limits,
                                  int *status) {
    klang_ssh_limits lim;
    uint8_t *out = NULL;
    size_t out_len = 0;
    ks_buf *buf = NULL;
    int marked;
    ssh_limits(&lim, limits);
    marked = ks_err_begin();
    *status = ssh_map(klang_ssh_public_encode(key, text, comment, (size_t)comment_len, &lim, &out,
                                              &out_len));
    ks_err_end(marked, *status);
    if (*status != KS_OK) return NULL;
    buf = ka_copy_buf(out, out_len);
    klang_ssh_free(out, out_len);
    if (!buf) *status = KS_FAILURE;
    return buf;
}

/* Family, curve and cost checks without any secret; password handling is explicit. */
int __k_arc_ssh_check_export(EVP_PKEY *key, int encrypted, unsigned long rounds,
                             unsigned long salt_len, const unsigned long *limits) {
    klang_ssh_limits lim;
    char curve[32];
    int kind, marked, rc = KS_OK;
    uint32_t max_rounds, max_salt;
    ssh_limits(&lim, limits);
    max_rounds = lim.max_rounds ? lim.max_rounds : 1024;
    max_salt = lim.max_salt ? lim.max_salt : 256;
    marked = ks_err_begin();
    kind = ks_pkey_kind(key);
    if (ks_pkey_role(key) != KS_ROLE_PRIVATE) {
        rc = KS_INVALID;
    } else if (kind == KS_KIND_EC) {
        rc = ks_pkey_curve(key, curve, sizeof(curve));
        if (rc == KS_OK && strcmp(curve, "P-256") != 0 && strcmp(curve, "P-384") != 0 &&
            strcmp(curve, "P-521") != 0)
            rc = KS_UNSUPPORTED;
    } else if (kind != KS_KIND_RSA && kind != KS_KIND_ED25519) {
        rc = KS_UNSUPPORTED;
    }
    ks_err_end(marked, rc);
    if (rc != KS_OK || !encrypted) return rc;
    if (rounds == 0) return KS_INVALID;
    if (rounds > max_rounds) return KS_LIMIT;
    if (salt_len < 8) return KS_INVALID;
    if (salt_len > max_salt) return KS_LIMIT;
    return KS_OK;
}

/*
 * encrypted == 0 writes a cleartext file; otherwise a non-empty password is required
 * (an empty one is KS_INVALID, never a silent downgrade). salt NULL = generate salt_len
 * random bytes.
 */
ks_buf *__k_arc_ssh_export_private(EVP_PKEY *key, const unsigned char *comment,
                                   unsigned long comment_len, int encrypted,
                                   const unsigned char *password, unsigned long password_len,
                                   const unsigned char *salt, unsigned long salt_len,
                                   unsigned long rounds, const unsigned long *limits,
                                   int *status) {
    klang_ssh_limits lim;
    uint8_t *out = NULL, *generated = NULL;
    size_t out_len = 0;
    ks_buf *buf = NULL;
    int marked;
    ssh_limits(&lim, limits);
    if (encrypted && password_len == 0) {
        *status = KS_INVALID;
        return NULL;
    }
    marked = ks_err_begin();
    if (encrypted && !salt) {
        generated = malloc(salt_len ? (size_t)salt_len : 1);
        if (!generated || RAND_bytes(generated, (int)salt_len) != 1) {
            free(generated);
            *status = KS_FAILURE;
            ks_err_end(marked, *status);
            return NULL;
        }
        salt = generated;
    }
    *status = ssh_map(klang_ssh_private_encode(key, comment, (size_t)comment_len,
                                               encrypted ? password : NULL, (size_t)password_len,
                                               encrypted ? salt : NULL, (size_t)salt_len,
                                               (uint32_t)rounds, &lim, &out, &out_len));
    ks_err_end(marked, *status);
    free(generated);
    if (*status != KS_OK) return NULL;
    buf = ka_copy_buf(out, out_len);
    klang_ssh_free(out, out_len);
    if (!buf) *status = KS_FAILURE;
    return buf;
}
