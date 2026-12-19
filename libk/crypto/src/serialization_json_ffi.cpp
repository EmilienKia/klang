/*
 * K Language standard library -- K entry points of the native JSON/JOSE core
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Thin flat-ABI adapter over serialization_json.h:
 *  - Results are opaque handles (JoseBuf, JoseSet, JoseInfo, JoseParams, JoseBuilder)
 *    owned by the caller and released by the matching __k_jose_*_free/release.
 *  - Statuses use the K-side serCheck() convention: 0 ok, -3 malformed/invalid,
 *    -7 unsupported, -2 operation failure, -4 authentication, -5 limit, -6 mismatch.
 *  - Limits arrive as unsigned long[13] (0 = native default), see joseLimits().
 *  - The handle contents are wiped when released.
 * This file defines no private native key layout: EVP_PKEY handles are borrowed
 * or share-counted only.
 */
#include "serialization_json.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <vector>

namespace {

enum { ST_OK = 0, ST_FAILURE = -2, ST_MALFORMED = -3, ST_AUTH = -4, ST_LIMIT = -5,
       ST_MISMATCH = -6, ST_UNSUPPORTED = -7 };

int translate(int rc) {
    switch (rc) {
    case K_SER_OK: return ST_OK;
    case K_SER_INVALID: return ST_MALFORMED;
    case K_SER_UNSUPPORTED: return ST_UNSUPPORTED;
    case K_SER_AUTH: return ST_AUTH;
    case K_SER_LIMIT: return ST_LIMIT;
    default: return ST_FAILURE;
    }
}

void setStatus(int *status, int value) {
    if (status) *status = value;
}

const unsigned char kNoBytes[1] = {0};

const unsigned char *orDummy(const unsigned char *p, size_t n) {
    return (p == nullptr && n == 0) ? kNoBytes : p;
}

// Layout of the limits array: see the k_ser_limits fields of the same names.
enum { L_INPUT, L_PLAINTEXT, L_DEPTH, L_MEMBERS, L_ENTRIES, L_SECRET, L_PASSWORD, L_MIN_RSA,
       L_MAX_RSA, L_MIN_P2C, L_MAX_P2C, L_MIN_P2S, L_MAX_P2S, L_COUNT };

void joseLimits(const unsigned long *a, k_ser_limits *L) {
    k_ser_limits_default(L);
    if (!a) return;
    if (a[L_INPUT]) L->max_input = a[L_INPUT];
    if (a[L_PLAINTEXT]) L->max_plaintext = a[L_PLAINTEXT];
    if (a[L_DEPTH]) L->max_depth = a[L_DEPTH];
    if (a[L_MEMBERS]) L->max_members = a[L_MEMBERS];
    if (a[L_ENTRIES]) L->max_entries = a[L_ENTRIES];
    if (a[L_SECRET]) L->max_secret = a[L_SECRET];
    if (a[L_PASSWORD]) L->max_password = a[L_PASSWORD];
    if (a[L_MIN_RSA]) L->min_rsa_bits = static_cast<uint32_t>(a[L_MIN_RSA]);
    if (a[L_MAX_RSA]) L->max_rsa_bits = static_cast<uint32_t>(a[L_MAX_RSA]);
    if (a[L_MIN_P2C]) L->min_p2c = static_cast<uint32_t>(a[L_MIN_P2C]);
    if (a[L_MAX_P2C]) L->max_p2c = static_cast<uint32_t>(a[L_MAX_P2C]);
    if (a[L_MIN_P2S]) L->min_p2s = static_cast<uint32_t>(a[L_MIN_P2S]);
    if (a[L_MAX_P2S]) L->max_p2s = static_cast<uint32_t>(a[L_MAX_P2S]);
}

struct Bytes {
    std::vector<unsigned char> v;
    Bytes() = default;
    Bytes(const Bytes &) = delete;
    Bytes &operator=(const Bytes &) = delete;
    ~Bytes() { wipe(); }
    void wipe() {
        if (!v.empty()) OPENSSL_cleanse(v.data(), v.size());
    }
};

} // namespace

struct JoseBuf {
    Bytes b;
};

namespace {

// Moves a native buffer into a handle; the native buffer is always released.
JoseBuf *take(k_ser_buffer &native, int rc, int *status) {
    int st = translate(rc);
    JoseBuf *h = nullptr;
    if (rc == K_SER_OK) {
        h = new (std::nothrow) JoseBuf();
        if (h) {
            try {
                if (native.size) h->b.v.assign(native.data, native.data + native.size);
            } catch (...) {
                delete h;
                h = nullptr;
            }
        }
        if (!h) st = ST_FAILURE;
    }
    k_ser_buffer_free(&native);
    setStatus(status, st);
    return h;
}

JoseBuf *fromString(const std::string &s, int *status) {
    JoseBuf *h = new (std::nothrow) JoseBuf();
    if (h) {
        try {
            h->b.v.assign(s.begin(), s.end());
        } catch (...) {
            delete h;
            h = nullptr;
        }
    }
    setStatus(status, h ? ST_OK : ST_FAILURE);
    return h;
}

} // namespace

extern "C" {

unsigned long __k_jose_buf_size(const JoseBuf *b) { return b ? b->b.v.size() : 0; }

void __k_jose_buf_copy(const JoseBuf *b, unsigned char *out) {
    if (b && out && !b->b.v.empty()) std::memcpy(out, b->b.v.data(), b->b.v.size());
}

/* Copies size + 1 bytes: the text and a NUL terminator. */
void __k_jose_buf_copy_text(const JoseBuf *b, unsigned char *out) {
    if (!b || !out) return;
    if (!b->b.v.empty()) std::memcpy(out, b->b.v.data(), b->b.v.size());
    out[b->b.v.size()] = 0;
}

void __k_jose_buf_release(JoseBuf *b) { delete b; }

/* ---- JWK ------------------------------------------------------------------ */

EVP_PKEY *__k_jose_jwk_import_pkey(const unsigned char *json, unsigned long len,
                                   const unsigned long *limits, int *has_private, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    EVP_PKEY *key = nullptr;
    int priv = 0;
    int rc = k_jwk_import_pkey(json, len, &L, &key, &priv);
    if (has_private) *has_private = priv;
    setStatus(status, translate(rc));
    if (rc != K_SER_OK) {
        EVP_PKEY_free(key);
        return nullptr;
    }
    return key;
}

JoseBuf *__k_jose_jwk_import_oct(const unsigned char *json, unsigned long len,
                                 const unsigned long *limits, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    k_ser_buffer out = {nullptr, 0};
    int rc = k_jwk_import_oct(json, len, &L, &out);
    return take(out, rc, status);
}

JoseBuf *__k_jose_jwk_export_pkey(EVP_PKEY *key, int include_private, const char *kid,
                                  int *status) {
    k_ser_buffer out = {nullptr, 0};
    int rc = k_jwk_export_pkey(key, include_private, kid, &out);
    return take(out, rc, status);
}

JoseBuf *__k_jose_jwk_export_oct(const unsigned char *key, unsigned long len, const char *kid,
                                 int *status) {
    k_ser_buffer out = {nullptr, 0};
    int rc = k_jwk_export_oct(orDummy(key, len), len, kid, &out);
    return take(out, rc, status);
}

/* Returns the kid text (possibly empty); *kty receives K_JWK_KTY_*. */
JoseBuf *__k_jose_jwk_peek(const unsigned char *json, unsigned long len,
                           const unsigned long *limits, int *kty, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    k_ser_buffer kid = {nullptr, 0};
    int k = 0;
    int rc = k_jwk_peek(json, len, &L, &k, &kid);
    if (kty) *kty = k;
    return take(kid, rc, status);
}

/* ---- JWK Set: import view ------------------------------------------------- */

} // extern "C"

struct JoseSet {
    k_jwks_entry *entries = nullptr;
    size_t count = 0;
    ~JoseSet() { k_jwks_entries_free(entries, count); }
};

extern "C" {

JoseSet *__k_jose_set_import(const unsigned char *json, unsigned long len,
                             const unsigned long *limits, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    JoseSet *s = new (std::nothrow) JoseSet();
    if (!s) {
        setStatus(status, ST_FAILURE);
        return nullptr;
    }
    int rc = k_jwks_import(json, len, &L, &s->entries, &s->count);
    setStatus(status, translate(rc));
    if (rc != K_SER_OK) {
        delete s;
        return nullptr;
    }
    return s;
}

unsigned long __k_jose_set_count(const JoseSet *s) { return s ? s->count : 0; }

int __k_jose_set_kty(const JoseSet *s, unsigned long i) {
    return (s && i < s->count) ? s->entries[i].kty : 0;
}

int __k_jose_set_private(const JoseSet *s, unsigned long i) {
    return (s && i < s->count) ? s->entries[i].has_private : 0;
}

/* The kid text (possibly empty). */
JoseBuf *__k_jose_set_kid(const JoseSet *s, unsigned long i, int *status) {
    if (!s || i >= s->count) {
        setStatus(status, ST_MALFORMED);
        return nullptr;
    }
    const k_ser_buffer &k = s->entries[i].kid;
    return fromString(k.size ? std::string(reinterpret_cast<const char *>(k.data), k.size)
                             : std::string(),
                      status);
}

/* A new owner of the asymmetric key (EVP_PKEY_up_ref), NULL for oct entries. */
EVP_PKEY *__k_jose_set_pkey(const JoseSet *s, unsigned long i) {
    if (!s || i >= s->count || !s->entries[i].key) return nullptr;
    if (EVP_PKEY_up_ref(s->entries[i].key) != 1) return nullptr;
    return s->entries[i].key;
}

/* A copy of the oct key bytes, NULL for asymmetric entries. */
JoseBuf *__k_jose_set_oct(const JoseSet *s, unsigned long i, int *status) {
    if (!s || i >= s->count || s->entries[i].key) {
        setStatus(status, ST_MISMATCH);
        return nullptr;
    }
    const k_ser_buffer &o = s->entries[i].oct;
    JoseBuf *h = new (std::nothrow) JoseBuf();
    if (h) {
        try {
            if (o.size) h->b.v.assign(o.data, o.data + o.size);
        } catch (...) {
            delete h;
            h = nullptr;
        }
    }
    setStatus(status, h ? ST_OK : ST_FAILURE);
    return h;
}

void __k_jose_set_free(JoseSet *s) { delete s; }

/* Canonical JWK text of item `index`; *count receives the number of keys. */
JoseBuf *__k_jose_set_item(const unsigned char *json, unsigned long len,
                           const unsigned long *limits, unsigned long index,
                           unsigned long *count, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    size_t n = 0;
    k_ser_buffer out = {nullptr, 0};
    int rc = k_jwks_get(json, len, &L, index, &n, &out);
    if (count) *count = n;
    return take(out, rc, status);
}

} // extern "C"

/* ---- JWK Set: export builder ----------------------------------------------- */

namespace {
struct BuilderEntry {
    EVP_PKEY *key = nullptr;
    bool priv = false;
    std::vector<unsigned char> oct;
    std::string kid;
    bool hasKid = false;
};
} // namespace

struct JoseBuilder {
    std::vector<BuilderEntry> e;
    ~JoseBuilder() {
        for (auto &x : e) {
            EVP_PKEY_free(x.key);
            if (!x.oct.empty()) OPENSSL_cleanse(x.oct.data(), x.oct.size());
        }
    }
};

extern "C" {

JoseBuilder *__k_jose_builder_new() { return new (std::nothrow) JoseBuilder(); }

void __k_jose_builder_free(JoseBuilder *b) { delete b; }

unsigned long __k_jose_builder_count(const JoseBuilder *b) { return b ? b->e.size() : 0; }

/* The key is share-counted, not consumed. */
int __k_jose_builder_add_pkey(JoseBuilder *b, EVP_PKEY *key, int is_private, const char *kid) {
    if (!b || !key) return ST_MALFORMED;
    try {
        BuilderEntry x;
        if (kid) {
            x.kid = kid;
            x.hasKid = !x.kid.empty();
        }
        if (EVP_PKEY_up_ref(key) != 1) return ST_FAILURE;
        x.key = key;
        x.priv = is_private != 0;
        b->e.push_back(std::move(x));
    } catch (...) {
        return ST_FAILURE;
    }
    return ST_OK;
}

int __k_jose_builder_add_oct(JoseBuilder *b, const unsigned char *key, unsigned long len,
                             const char *kid) {
    if (!b || !key || len == 0) return ST_MALFORMED;
    try {
        BuilderEntry x;
        x.oct.assign(key, key + len);
        if (kid) {
            x.kid = kid;
            x.hasKid = !x.kid.empty();
        }
        b->e.push_back(std::move(x));
    } catch (...) {
        return ST_FAILURE;
    }
    return ST_OK;
}

/*
 * include_private == 0: every entry is exported as a public JWK; an oct entry makes
 * the export fail with ST_MISMATCH. include_private != 0: private entries include their
 * private members, public entries stay public and oct entries are exported.
 */
JoseBuf *__k_jose_builder_export(const JoseBuilder *b, int include_private,
                                 const unsigned long *limits, int *status) {
    if (!b) {
        setStatus(status, ST_MALFORMED);
        return nullptr;
    }
    k_ser_limits L;
    joseLimits(limits, &L);
    size_t n = b->e.size();
    if (n > L.max_entries) {
        setStatus(status, ST_LIMIT);
        return nullptr;
    }
    std::vector<k_ser_buffer> items(n, k_ser_buffer{nullptr, 0});
    int rc = K_SER_OK;
    for (size_t i = 0; i < n && rc == K_SER_OK; ++i) {
        const BuilderEntry &x = b->e[i];
        const char *kid = x.hasKid ? x.kid.c_str() : nullptr;
        if (x.key) {
            rc = k_jwk_export_pkey(x.key, (include_private && x.priv) ? 1 : 0, kid, &items[i]);
        } else if (!include_private) {
            for (auto &it : items) k_ser_buffer_free(&it);
            setStatus(status, ST_MISMATCH);
            return nullptr;
        } else {
            rc = k_jwk_export_oct(x.oct.data(), x.oct.size(), kid, &items[i]);
        }
    }
    k_ser_buffer out = {nullptr, 0};
    if (rc == K_SER_OK) rc = k_jwks_build(items.data(), n, &L, &out);
    for (auto &it : items) k_ser_buffer_free(&it);
    return take(out, rc, status);
}

/* ---- AES key wrap ---------------------------------------------------------- */

JoseBuf *__k_jose_aes_kw(int unwrap, int padded, const unsigned long *limits,
                         const unsigned char *kek, unsigned long kek_len,
                         const unsigned char *in, unsigned long in_len, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    k_ser_buffer out = {nullptr, 0};
    int rc = unwrap ? k_aes_kw_unwrap(&L, orDummy(kek, kek_len), kek_len, orDummy(in, in_len),
                                      in_len, padded, &out)
                    : k_aes_kw_wrap(&L, orDummy(kek, kek_len), kek_len, orDummy(in, in_len),
                                    in_len, padded, &out);
    return take(out, rc, status);
}

/* ---- JWE ------------------------------------------------------------------- */

} // extern "C"

struct JoseInfo {
    k_jwe_info info;
    JoseInfo() { std::memset(&info, 0, sizeof(info)); }
    ~JoseInfo() { k_jwe_info_free(&info); }
};

extern "C" {

/* nums: unsigned long[4] = alg, flattened, p2c, p2s_len. No key, KDF or callback. */
JoseInfo *__k_jose_jwe_inspect(const unsigned char *jwe, unsigned long len,
                               const unsigned long *limits, unsigned long *nums, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    JoseInfo *h = new (std::nothrow) JoseInfo();
    if (!h) {
        setStatus(status, ST_FAILURE);
        return nullptr;
    }
    int rc = k_jwe_inspect(jwe, len, &L, &h->info);
    setStatus(status, translate(rc));
    if (rc != K_SER_OK) {
        delete h;
        return nullptr;
    }
    if (nums) {
        nums[0] = static_cast<unsigned long>(h->info.alg);
        nums[1] = static_cast<unsigned long>(h->info.flattened);
        nums[2] = h->info.p2c;
        nums[3] = h->info.p2s_len;
    }
    return h;
}

/* which: 0 kid, 1 cty, 2 typ. The text may be empty. */
JoseBuf *__k_jose_info_text(const JoseInfo *h, int which, int *status) {
    if (!h || which < 0 || which > 2) {
        setStatus(status, ST_MALFORMED);
        return nullptr;
    }
    const k_ser_buffer &t = which == 0 ? h->info.kid : which == 1 ? h->info.cty : h->info.typ;
    return fromString(t.size ? std::string(reinterpret_cast<const char *>(t.data), t.size)
                             : std::string(),
                      status);
}

void __k_jose_info_free(JoseInfo *h) { delete h; }

/*
 * p: unsigned long[6] = alg, flattened, p2c, p2s_len, iv_len, cek_len. kid/cty/typ are
 * NUL-terminated or NULL; p2s/iv/cek are NULL when absent. The key may be empty
 * (an empty PBES2 password); its absence is a K-level matter.
 */
JoseBuf *__k_jose_jwe_encrypt(const unsigned long *p, const char *kid, const char *cty,
                              const char *typ, const unsigned char *p2s, const unsigned char *iv,
                              const unsigned char *cek, const unsigned char *key,
                              unsigned long key_len, const unsigned char *plaintext,
                              unsigned long plaintext_len, const unsigned long *limits,
                              int *status) {
    if (!p) {
        setStatus(status, ST_MALFORMED);
        return nullptr;
    }
    k_ser_limits L;
    joseLimits(limits, &L);
    k_jwe_encrypt_params params;
    std::memset(&params, 0, sizeof(params));
    params.alg = static_cast<int>(p[0]);
    params.flattened = static_cast<int>(p[1]);
    params.kid = kid;
    params.cty = cty;
    params.typ = typ;
    params.p2c = static_cast<uint32_t>(p[2]);
    params.p2s = p2s;
    params.p2s_len = p[3];
    params.iv = iv;
    params.iv_len = p[4];
    params.cek = cek;
    params.cek_len = p[5];
    k_ser_buffer out = {nullptr, 0};
    int rc = k_jwe_encrypt(&params, orDummy(key, key_len), key_len,
                           orDummy(plaintext, plaintext_len), plaintext_len, &L, &out);
    return take(out, rc, status);
}

JoseBuf *__k_jose_jwe_decrypt(const unsigned char *jwe, unsigned long len,
                              const unsigned long *limits, int expected_alg,
                              const unsigned char *key, unsigned long key_len, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    k_ser_buffer out = {nullptr, 0};
    int rc = k_jwe_decrypt(jwe, len, &L, expected_alg, orDummy(key, key_len), key_len, &out,
                           nullptr);
    return take(out, rc, status);
}

} // extern "C"

/* ---- Library records (secret / configuration) -------------------------------- */

namespace {

// Flat view of a record "parameters" object: scalar members, and one nesting level
// addressed as "outer.inner". Unsigned integers, booleans and ASCII strings only.
enum { P_STRING = 1, P_UINT = 2, P_BOOL = 3 };

struct PEntry {
    std::string path;
    int kind = 0;
    std::string str;
    uint64_t num = 0;
};

} // namespace

struct JoseParams {
    std::vector<PEntry> e;
    std::string kind;                  // set by the record decoders
    std::vector<unsigned char> material; // secret record material, wiped on release
    ~JoseParams() {
        if (!material.empty()) OPENSSL_cleanse(material.data(), material.size());
    }
    PEntry *find(const std::string &path) {
        for (auto &x : e)
            if (x.path == path) return &x;
        return nullptr;
    }
};

namespace {

bool asciiText(const char *s) {
    if (!s) return false;
    for (; *s; ++s)
        if (static_cast<unsigned char>(*s) >= 0x80) return false;
    return true;
}

PEntry *slot(JoseParams *p, const char *path) {
    if (!p || !path || !*path || !asciiText(path)) return nullptr;
    std::string name(path);
    size_t dots = 0;
    for (char c : name) {
        if (c == '.') ++dots;
        if (c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x20) return nullptr;
    }
    if (dots > 1 || name.front() == '.' || name.back() == '.') return nullptr;
    if (dots == 1 && p->find(name.substr(0, name.find('.')))) return nullptr;
    if (PEntry *x = p->find(name)) return x;
    if (p->e.size() >= 64) return nullptr;
    try {
        p->e.emplace_back();
    } catch (...) {
        return nullptr;
    }
    p->e.back().path = name;
    return &p->e.back();
}

void quote(std::string &o, const std::string &s) {
    static const char hex[] = "0123456789abcdef";
    o.push_back('"');
    for (char c : s) {
        unsigned char u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            o.push_back('\\');
            o.push_back(c);
        } else if (u < 0x20) {
            o += "\\u00";
            o.push_back(hex[u >> 4]);
            o.push_back(hex[u & 15]);
        } else {
            o.push_back(c);
        }
    }
    o.push_back('"');
}

void scalar(std::string &o, const PEntry &x) {
    if (x.kind == P_STRING) quote(o, x.str);
    else if (x.kind == P_UINT) o += std::to_string(x.num);
    else o += x.num ? "true" : "false";
}

struct Parser {
    const unsigned char *p;
    size_t n;
    size_t i = 0;
    JoseParams *out;
    bool fail = false;

    void ws() {
        while (i < n && (p[i] == ' ' || p[i] == '\t' || p[i] == '\n' || p[i] == '\r')) ++i;
    }
    bool eat(char c) {
        ws();
        if (i < n && p[i] == static_cast<unsigned char>(c)) {
            ++i;
            return true;
        }
        return false;
    }
    bool str(std::string &s) {
        ws();
        if (i >= n || p[i] != '"') return false;
        ++i;
        while (i < n && p[i] != '"') {
            unsigned char c = p[i];
            if (c < 0x20 || c >= 0x80) return false;
            if (c == '\\') {
                if (++i >= n) return false;
                switch (p[i]) {
                case '"': s.push_back('"'); break;
                case '\\': s.push_back('\\'); break;
                case '/': s.push_back('/'); break;
                case 'u': {
                    if (i + 4 >= n) return false;
                    unsigned v = 0;
                    for (int k = 1; k <= 4; ++k) {
                        unsigned char h = p[i + k];
                        v <<= 4;
                        if (h >= '0' && h <= '9') v |= h - '0';
                        else if (h >= 'a' && h <= 'f') v |= h - 'a' + 10;
                        else if (h >= 'A' && h <= 'F') v |= h - 'A' + 10;
                        else return false;
                    }
                    if (v == 0 || v >= 0x80) return false;
                    s.push_back(static_cast<char>(v));
                    i += 4;
                    break;
                }
                default: return false;
                }
                ++i;
            } else {
                s.push_back(static_cast<char>(c));
                ++i;
            }
        }
        if (i >= n) return false;
        ++i;
        return !s.empty() || true;
    }
    bool object(const std::string &prefix, int depth) {
        if (!eat('{')) return false;
        if (eat('}')) return true;
        for (;;) {
            std::string key;
            if (!str(key) || key.empty() || key.find('.') != std::string::npos) return false;
            if (!eat(':')) return false;
            std::string path = prefix.empty() ? key : prefix + "." + key;
            ws();
            if (i >= n) return false;
            if (p[i] == '{') {
                if (depth >= 1 || out->find(path)) return false;
                if (!object(path, depth + 1)) return false;
            } else {
                if (out->find(path) || out->e.size() >= 64) return false;
                PEntry x;
                x.path = path;
                if (p[i] == '"') {
                    x.kind = P_STRING;
                    if (!str(x.str)) return false;
                } else if (p[i] == 't' && i + 4 <= n && std::memcmp(p + i, "true", 4) == 0) {
                    x.kind = P_BOOL;
                    x.num = 1;
                    i += 4;
                } else if (p[i] == 'f' && i + 5 <= n && std::memcmp(p + i, "false", 5) == 0) {
                    x.kind = P_BOOL;
                    i += 5;
                } else if (p[i] >= '0' && p[i] <= '9') {
                    x.kind = P_UINT;
                    size_t start = i;
                    uint64_t v = 0;
                    while (i < n && p[i] >= '0' && p[i] <= '9') {
                        unsigned d = p[i] - '0';
                        if (v > (UINT64_MAX - d) / 10) return false;
                        v = v * 10 + d;
                        ++i;
                    }
                    if (p[start] == '0' && i - start > 1) return false;
                    if (i < n && (p[i] == '.' || p[i] == 'e' || p[i] == 'E')) return false;
                    x.num = v;
                } else {
                    return false;
                }
                out->e.push_back(std::move(x));
            }
            if (eat(',')) continue;
            return eat('}');
        }
    }
};

bool allowed(const std::string &path, const std::string &list) {
    size_t pos = 0;
    while (pos <= list.size()) {
        size_t end = list.find(',', pos);
        if (end == std::string::npos) end = list.size();
        if (list.compare(pos, end - pos, path) == 0 && end - pos == path.size()) return true;
        pos = end + 1;
    }
    return false;
}

} // namespace

extern "C" {

JoseParams *__k_jose_params_new() { return new (std::nothrow) JoseParams(); }

void __k_jose_params_free(JoseParams *p) { delete p; }

int __k_jose_params_set_string(JoseParams *p, const char *path, const char *value) {
    if (!asciiText(value)) return ST_MALFORMED;
    PEntry *x = slot(p, path);
    if (!x) return ST_MALFORMED;
    try {
        x->kind = P_STRING;
        x->str = value;
    } catch (...) {
        return ST_FAILURE;
    }
    return ST_OK;
}

int __k_jose_params_set_uint(JoseParams *p, const char *path, unsigned long value) {
    PEntry *x = slot(p, path);
    if (!x) return ST_MALFORMED;
    x->kind = P_UINT;
    x->num = value;
    return ST_OK;
}

int __k_jose_params_set_bool(JoseParams *p, const char *path, int value) {
    PEntry *x = slot(p, path);
    if (!x) return ST_MALFORMED;
    x->kind = P_BOOL;
    x->num = value ? 1 : 0;
    return ST_OK;
}

/* Compact JSON object text of the parameters. */
JoseBuf *__k_jose_params_json(const JoseParams *p, int *status) {
    if (!p) {
        setStatus(status, ST_MALFORMED);
        return nullptr;
    }
    try {
        std::string o = "{";
        std::vector<std::string> done;
        bool first = true;
        for (const PEntry &x : p->e) {
            size_t dot = x.path.find('.');
            if (dot == std::string::npos) {
                if (!first) o.push_back(',');
                first = false;
                quote(o, x.path);
                o.push_back(':');
                scalar(o, x);
                continue;
            }
            std::string outer = x.path.substr(0, dot);
            bool seen = false;
            for (const auto &d : done)
                if (d == outer) seen = true;
            if (seen) continue;
            done.push_back(outer);
            if (!first) o.push_back(',');
            first = false;
            quote(o, outer);
            o += ":{";
            bool inner = true;
            for (const PEntry &y : p->e) {
                if (y.path.compare(0, outer.size() + 1, outer + ".") != 0) continue;
                if (!inner) o.push_back(',');
                inner = false;
                quote(o, y.path.substr(outer.size() + 1));
                o.push_back(':');
                scalar(o, y);
            }
            o.push_back('}');
        }
        o.push_back('}');
        return fromString(o, status);
    } catch (...) {
        setStatus(status, ST_FAILURE);
        return nullptr;
    }
}

/* Parses the "parameters" JSON text of a record (already NUL-free, size bounded). */
JoseParams *__k_jose_params_parse(const unsigned char *json, unsigned long len, int *status) {
    if (!json || len > 65536) {
        setStatus(status, len > 65536 ? ST_LIMIT : ST_MALFORMED);
        return nullptr;
    }
    JoseParams *h = new (std::nothrow) JoseParams();
    if (!h) {
        setStatus(status, ST_FAILURE);
        return nullptr;
    }
    bool ok = false;
    try {
        Parser ps{json, len, 0, h, false};
        ok = ps.object("", 0);
        if (ok) {
            ps.ws();
            ok = ps.i == len;
        }
    } catch (...) {
        delete h;
        setStatus(status, ST_FAILURE);
        return nullptr;
    }
    if (!ok) {
        delete h;
        setStatus(status, ST_MALFORMED);
        return nullptr;
    }
    setStatus(status, ST_OK);
    return h;
}

/* 0 absent, 1 string, 2 unsigned integer, 3 boolean. */
int __k_jose_params_kind(const JoseParams *p, const char *path) {
    if (!p || !path) return 0;
    for (const auto &x : p->e)
        if (x.path == path) return x.kind;
    return 0;
}

JoseBuf *__k_jose_params_string(const JoseParams *p, const char *path, int *status) {
    if (p && path)
        for (const auto &x : p->e)
            if (x.path == path && x.kind == P_STRING) return fromString(x.str, status);
    setStatus(status, ST_MALFORMED);
    return nullptr;
}

unsigned long __k_jose_params_uint(const JoseParams *p, const char *path) {
    if (p && path)
        for (const auto &x : p->e)
            if (x.path == path && x.kind == P_UINT) return static_cast<unsigned long>(x.num);
    return 0;
}

int __k_jose_params_bool(const JoseParams *p, const char *path) {
    if (p && path)
        for (const auto &x : p->e)
            if (x.path == path && x.kind == P_BOOL) return static_cast<int>(x.num);
    return 0;
}

/* 1 when every member path is in the comma-separated allow list (schema is closed). */
int __k_jose_params_only(const JoseParams *p, const char *list) {
    if (!p || !list) return 0;
    std::string l(list);
    for (const auto &x : p->e)
        if (!allowed(x.path, l)) return 0;
    return 1;
}

/* kind: "symmetric-key", "hmac-key" or "hkdf-prk". The material must be non-empty. */
JoseBuf *__k_jose_secret_encode(const char *kind, const JoseParams *params,
                                const unsigned char *material, unsigned long material_len,
                                const unsigned long *limits, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    k_ser_buffer out = {nullptr, 0};
    // The native encoder needs one material byte. An empty HMAC key is encoded with a
    // placeholder byte whose canonical text is then replaced by the empty string.
    bool emptyKey = material_len == 0;
    if (emptyKey && (!kind || std::strcmp(kind, "hmac-key") != 0)) {
        setStatus(status, ST_MALFORMED);
        return nullptr;
    }
    static const unsigned char kPlaceholder[1] = {0};
    const unsigned char *src = emptyKey ? kPlaceholder : material;
    unsigned long srcLen = emptyKey ? 1 : material_len;
    int rc;
    if (!params) {
        rc = k_secret_record_encode(kind, nullptr, src, srcLen, &L, &out);
    } else {
        int st = 0;
        JoseBuf *json = __k_jose_params_json(params, &st);
        if (!json) {
            setStatus(status, st);
            return nullptr;
        }
        std::string text(json->b.v.begin(), json->b.v.end());
        delete json;
        rc = k_secret_record_encode(kind, text.c_str(), src, srcLen, &L, &out);
    }
    if (emptyKey && rc == K_SER_OK) {
        static const char kTail[] = "\"material\":\"AA\"}";
        std::string s(reinterpret_cast<const char *>(out.data), out.size);
        k_ser_buffer_free(&out);
        out = {nullptr, 0};
        size_t pos = s.rfind(kTail);
        if (pos == std::string::npos || pos + sizeof(kTail) - 1 != s.size()) {
            setStatus(status, ST_FAILURE);
            return nullptr;
        }
        s.replace(pos, sizeof(kTail) - 1, "\"material\":\"\"}");
        return fromString(s, status);
    }
    return take(out, rc, status);
}

/*
 * Decodes a secret record. The parameters come back as a flat view that also carries
 * the record kind (__k_jose_params_record_kind) and the material (__k_jose_params_material).
 */
JoseParams *__k_jose_secret_decode(const unsigned char *json, unsigned long len,
                                   const unsigned long *limits, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    k_ser_buffer kind = {nullptr, 0}, params = {nullptr, 0}, material = {nullptr, 0};
    int rc = k_secret_record_decode(json, len, &L, &kind, &params, &material);
    // An empty HMAC key is stored as "material":"" (last member), which the native
    // decoder rejects: validate the document with a placeholder byte instead.
    bool empty = false;
    if (rc == K_SER_INVALID && json) {
        static const char kEmpty[] = ",\"material\":\"\"}";
        size_t n = len;
        while (n > 0 && (json[n - 1] == ' ' || json[n - 1] == '\n' || json[n - 1] == '\r' ||
                         json[n - 1] == '\t'))
            --n;
        if (n >= sizeof(kEmpty) - 1 &&
            std::memcmp(json + n - (sizeof(kEmpty) - 1), kEmpty, sizeof(kEmpty) - 1) == 0) {
            std::string patched(reinterpret_cast<const char *>(json), n - 2);
            patched += "AA\"}";
            k_ser_buffer_free(&kind);
            k_ser_buffer_free(&params);
            k_ser_buffer_free(&material);
            kind = {nullptr, 0};
            params = {nullptr, 0};
            material = {nullptr, 0};
            rc = k_secret_record_decode(reinterpret_cast<const unsigned char *>(patched.data()),
                                        patched.size(), &L, &kind, &params, &material);
            if (rc == K_SER_OK) {
                if (kind.size != 8 || std::memcmp(kind.data, "hmac-key", 8) != 0) {
                    k_ser_buffer_free(&kind);
                    k_ser_buffer_free(&params);
                    k_ser_buffer_free(&material);
                    setStatus(status, ST_MALFORMED);
                    return nullptr;
                }
                empty = true;
            }
        }
    }
    int st = translate(rc);
    JoseParams *result = nullptr;
    if (rc == K_SER_OK) {
        result = __k_jose_params_parse(params.data, params.size, &st);
        if (result) {
            try {
                result->kind.assign(reinterpret_cast<const char *>(kind.data), kind.size);
                if (!empty && material.size)
                    result->material.assign(material.data, material.data + material.size);
            } catch (...) {
                delete result;
                result = nullptr;
                st = ST_FAILURE;
            }
        }
    }
    k_ser_buffer_free(&kind);
    k_ser_buffer_free(&params);
    k_ser_buffer_free(&material);
    setStatus(status, st);
    return result;
}

/* kind: "hkdf", "password-kdf" or "symmetric-cipher". */
JoseBuf *__k_jose_config_encode(const char *kind, const JoseParams *params,
                                const unsigned long *limits, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    int st = 0;
    JoseBuf *json = __k_jose_params_json(params, &st);
    if (!json) {
        setStatus(status, st);
        return nullptr;
    }
    std::string text(json->b.v.begin(), json->b.v.end());
    delete json;
    k_ser_buffer out = {nullptr, 0};
    int rc = k_config_record_encode(kind, text.c_str(), &L, &out);
    return take(out, rc, status);
}

JoseParams *__k_jose_config_decode(const unsigned char *json, unsigned long len,
                                   const unsigned long *limits, int *status) {
    k_ser_limits L;
    joseLimits(limits, &L);
    k_ser_buffer kind = {nullptr, 0}, params = {nullptr, 0};
    int rc = k_config_record_decode(json, len, &L, &kind, &params);
    int st = translate(rc);
    JoseParams *result = nullptr;
    if (rc == K_SER_OK) {
        result = __k_jose_params_parse(params.data, params.size, &st);
        if (result) {
            try {
                result->kind.assign(reinterpret_cast<const char *>(kind.data), kind.size);
            } catch (...) {
                delete result;
                result = nullptr;
                st = ST_FAILURE;
            }
        }
    }
    k_ser_buffer_free(&kind);
    k_ser_buffer_free(&params);
    setStatus(status, st);
    return result;
}

/* The record kind text ("hmac-key", "hkdf"...) of a decoded record. */
JoseBuf *__k_jose_params_record_kind(const JoseParams *p, int *status) {
    if (!p) {
        setStatus(status, ST_MALFORMED);
        return nullptr;
    }
    return fromString(p->kind, status);
}

/* A copy of the decoded secret material (possibly empty). */
JoseBuf *__k_jose_params_material(const JoseParams *p, int *status) {
    if (!p) {
        setStatus(status, ST_MALFORMED);
        return nullptr;
    }
    JoseBuf *h = new (std::nothrow) JoseBuf();
    if (h) {
        try {
            h->b.v = p->material;
        } catch (...) {
            delete h;
            h = nullptr;
        }
    }
    setStatus(status, h ? ST_OK : ST_FAILURE);
    return h;
}

} // extern "C"
