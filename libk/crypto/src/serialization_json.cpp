/*
 * K Language standard library -- private native JSON/JOSE serialization core
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#include "serialization_json.h"

#include "serialization_error_queue.h"

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

struct Fail {
    int status;
};

[[noreturn]] void fail(int status) { throw Fail{status}; }

// Caller error-queue preservation is handled by run() via serialization_error_queue.h.

struct Sec {
    std::vector<unsigned char> v;
    Sec() = default;
    explicit Sec(size_t n) : v(n) {}
    Sec(const Sec &) = delete;
    Sec &operator=(const Sec &) = delete;
    Sec(Sec &&) = default;
    Sec &operator=(Sec &&) = default;
    ~Sec() { wipe(); }
    void wipe() {
        if (!v.empty()) OPENSSL_cleanse(v.data(), v.size());
    }
    unsigned char *data() { return v.data(); }
    const unsigned char *data() const { return v.data(); }
    size_t size() const { return v.size(); }
};

struct SecStr {
    std::string s;
    SecStr() = default;
    explicit SecStr(size_t reserve) { s.reserve(reserve); }
    explicit SecStr(std::string &&o) : s(std::move(o)) {}
    SecStr(const SecStr &) = delete;
    SecStr &operator=(const SecStr &) = delete;
    ~SecStr() {
        if (!s.empty()) OPENSSL_cleanse(&s[0], s.size());
    }
};

struct BnDel {
    void operator()(BIGNUM *b) const { BN_clear_free(b); }
};
struct PkeyDel {
    void operator()(EVP_PKEY *k) const { EVP_PKEY_free(k); }
};
struct CtxDel {
    void operator()(EVP_PKEY_CTX *c) const { EVP_PKEY_CTX_free(c); }
};
struct CipherDel {
    void operator()(EVP_CIPHER_CTX *c) const { EVP_CIPHER_CTX_free(c); }
};
struct BldDel {
    void operator()(OSSL_PARAM_BLD *b) const { OSSL_PARAM_BLD_free(b); }
};
using BnPtr = std::unique_ptr<BIGNUM, BnDel>;
using PkeyPtr = std::unique_ptr<EVP_PKEY, PkeyDel>;
using CtxPtr = std::unique_ptr<EVP_PKEY_CTX, CtxDel>;
using CipherPtr = std::unique_ptr<EVP_CIPHER_CTX, CipherDel>;
using BldPtr = std::unique_ptr<OSSL_PARAM_BLD, BldDel>;

const k_ser_limits &limitsOf(const k_ser_limits *p) {
    static const k_ser_limits defaults = [] {
        k_ser_limits l;
        k_ser_limits_default(&l);
        return l;
    }();
    return p ? *p : defaults;
}

void zero(k_ser_buffer *b) {
    if (b) {
        b->data = nullptr;
        b->size = 0;
    }
}

void emit(k_ser_buffer *o, const unsigned char *p, size_t n) {
    if (!o) return;
    zero(o);
    if (n == 0) return;
    auto *m = static_cast<unsigned char *>(OPENSSL_malloc(n));
    if (!m) fail(K_SER_NOMEM);
    std::memcpy(m, p, n);
    o->data = m;
    o->size = n;
}

void emitText(k_ser_buffer *o, const std::string &s) {
    if (!o) return;
    zero(o);
    auto *m = static_cast<unsigned char *>(OPENSSL_malloc(s.size() + 1));
    if (!m) fail(K_SER_NOMEM);
    std::memcpy(m, s.data(), s.size());
    m[s.size()] = 0;
    o->data = m;
    o->size = s.size();
}

void emitSec(k_ser_buffer *o, const Sec &s) { emit(o, s.data(), s.size()); }

void discard(k_ser_buffer *b) { k_ser_buffer_free(b); }
void discard(EVP_PKEY **k) {
    if (!k) return;
    EVP_PKEY_free(*k);
    *k = nullptr;
}
void discard(int *v) {
    if (v) *v = 0;
}
void discard(size_t *v) {
    if (v) *v = 0;
}
void discard(k_jwe_info *i) { k_jwe_info_free(i); }

// Runs `f` isolated from the caller's OpenSSL error queue. `outs` are the entry point's
// outputs: they are discarded whenever scheduling fails, so nothing is half published.
// Scheduler failures map to K_SER_OPERATION, distinct from the operation's own status.
template <class F, class... Outs>
int run(F &&f, Outs... outs) {
    int rc = K_SER_OPERATION;
    auto body = [&] {
        try {
            f();
            rc = K_SER_OK;
        } catch (const Fail &e) {
            rc = e.status;
        } catch (const std::bad_alloc &) {
            rc = K_SER_NOMEM;
        } catch (...) {
            rc = K_SER_OPERATION;
        }
        // The body always starts on an empty queue: drop whatever it raised.
        ERR_clear_error();
    };
    auto undo = [&] { (discard(outs), ...); };
    struct Ctx {
        decltype(body) *body_fn;
        decltype(undo) *undo_fn;
    } ctx{&body, &undo};
    int sched = k_serialization_error_queue_run(
        +[](void *a) { (*static_cast<Ctx *>(a)->body_fn)(); },
        +[](void *a) { (*static_cast<Ctx *>(a)->undo_fn)(); }, &ctx);
    return sched == K_ERRQ_STARTED ? rc : K_SER_OPERATION;
}

// ---- base64url (no padding, canonical) ------------------------------------

const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

void b64enc(std::string &o, const unsigned char *p, size_t n) {
    size_t i = 0;
    for (; i + 2 < n; i += 3) {
        uint32_t v = (uint32_t(p[i]) << 16) | (uint32_t(p[i + 1]) << 8) | p[i + 2];
        o.push_back(B64[v >> 18]);
        o.push_back(B64[(v >> 12) & 63]);
        o.push_back(B64[(v >> 6) & 63]);
        o.push_back(B64[v & 63]);
    }
    if (n - i == 1) {
        uint32_t v = uint32_t(p[i]) << 16;
        o.push_back(B64[v >> 18]);
        o.push_back(B64[(v >> 12) & 63]);
    } else if (n - i == 2) {
        uint32_t v = (uint32_t(p[i]) << 16) | (uint32_t(p[i + 1]) << 8);
        o.push_back(B64[v >> 18]);
        o.push_back(B64[(v >> 12) & 63]);
        o.push_back(B64[(v >> 6) & 63]);
    }
}

int b64val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-') return 62;
    if (c == '_') return 63;
    return -1;
}

Sec b64dec(const char *s, size_t n, size_t maxBytes) {
    size_t rem = n % 4;
    if (rem == 1) fail(K_SER_INVALID);
    for (size_t k = 0; k < n; ++k)
        if (b64val(s[k]) < 0) fail(K_SER_INVALID);
    size_t outLen = (n / 4) * 3 + (rem == 2 ? 1 : rem == 3 ? 2 : 0);
    if (outLen > maxBytes) fail(K_SER_LIMIT);
    Sec out(outLen);
    size_t o = 0;
    size_t i = 0;
    for (; i + 3 < n; i += 4) {
        int a = b64val(s[i]), b = b64val(s[i + 1]), c = b64val(s[i + 2]), d = b64val(s[i + 3]);
        if ((a | b | c | d) < 0) fail(K_SER_INVALID);
        uint32_t v = (uint32_t(a) << 18) | (uint32_t(b) << 12) | (uint32_t(c) << 6) | uint32_t(d);
        out.data()[o++] = v >> 16;
        out.data()[o++] = (v >> 8) & 0xff;
        out.data()[o++] = v & 0xff;
    }
    if (rem == 2) {
        int a = b64val(s[i]), b = b64val(s[i + 1]);
        if ((a | b) < 0 || (b & 0x0f)) fail(K_SER_INVALID);
        out.data()[o++] = uint32_t((a << 6) | b) >> 4;
    } else if (rem == 3) {
        int a = b64val(s[i]), b = b64val(s[i + 1]), c = b64val(s[i + 2]);
        if ((a | b | c) < 0 || (c & 0x03)) fail(K_SER_INVALID);
        uint32_t v = (uint32_t(a) << 12) | (uint32_t(b) << 6) | uint32_t(c);
        out.data()[o++] = (v >> 10) & 0xff;
        out.data()[o++] = (v >> 2) & 0xff;
    }
    return out;
}

// ---- strict JSON ----------------------------------------------------------

// Minimal strict JSON model. Parsed text never goes through a general-purpose
// parser: string values (which may hold key material) are reserved once, written
// in place and wiped on destruction, so no uncontrolled temporary copy exists.
// Only integers are supported as numbers.
struct json {
    enum Type { Null, Bool, Int, Str, Arr, Obj };
    Type t = Null;
    bool b = false;
    std::string s; // string value or integer token
    std::vector<std::unique_ptr<json>> a;
    std::vector<std::pair<std::string, std::unique_ptr<json>>> o;

    json() = default;
    json(json &&) = default;
    json &operator=(json &&) = default;
    json(const json &) = delete;
    json &operator=(const json &) = delete;
    ~json() {
        if (!s.empty()) OPENSSL_cleanse(&s[0], s.size());
    }

    static json object() {
        json j;
        j.t = Obj;
        return j;
    }

    struct It {
        const json *j;
        size_t i;
        bool operator==(const It &x) const { return i == x.i; }
        bool operator!=(const It &x) const { return i != x.i; }
        It &operator++() {
            ++i;
            return *this;
        }
        const json &operator*() const { return j->t == Obj ? *j->o[i].second : *j->a[i]; }
        const json *operator->() const { return &**this; }
        const std::string &key() const { return j->o[i].first; }
        const json &value() const { return **this; }
    };

    bool is_object() const { return t == Obj; }
    bool is_array() const { return t == Arr; }
    bool is_string() const { return t == Str; }
    bool is_boolean() const { return t == Bool; }
    bool is_number_unsigned() const { return t == Int && !s.empty() && s[0] != '-'; }
    size_t size() const { return t == Obj ? o.size() : t == Arr ? a.size() : 0; }
    bool empty() const { return size() == 0; }
    It begin() const { return {this, 0}; }
    It end() const { return {this, size()}; }
    It find(const char *k) const {
        if (t == Obj)
            for (size_t i = 0; i < o.size(); ++i)
                if (o[i].first == k) return {this, i};
        return end();
    }
    bool contains(const char *k) const { return find(k) != end(); }
    const json &at(const char *k) const {
        It it = find(k);
        if (it == end()) fail(K_SER_INVALID);
        return *it;
    }
    const json &operator[](const char *k) const { return at(k); }
    const json &operator[](size_t i) const { return *a[i]; }

    template <class T>
    const std::string &get_ref() const {
        return s;
    }
    template <class T>
    T get() const {
        if constexpr (std::is_same_v<T, std::string>) {
            return s;
        } else {
            uint64_t v = 0;
            for (char c : s) v = v * 10 + static_cast<uint64_t>(c - '0');
            return static_cast<T>(v);
        }
    }

    static void escape(std::string &r, const std::string &v) {
        static const char hex[] = "0123456789abcdef";
        r.push_back('"');
        for (unsigned char c : v) {
            if (c == '"' || c == '\\') {
                r.push_back('\\');
                r.push_back(static_cast<char>(c));
            } else if (c == '\n' || c == '\r' || c == '\t' || c == '\b' || c == '\f') {
                r.push_back('\\');
                r.push_back(c == '\n' ? 'n' : c == '\r' ? 'r' : c == '\t' ? 't' : c == '\b' ? 'b' : 'f');
            } else if (c < 0x20) {
                r += "\\u00";
                r.push_back(hex[c >> 4]);
                r.push_back(hex[c & 15]);
            } else {
                r.push_back(static_cast<char>(c));
            }
        }
        r.push_back('"');
    }

    // Canonical text: members sorted by name, no insignificant whitespace.
    void dumpTo(std::string &r) const {
        switch (t) {
        case Null: r += "null"; break;
        case Bool: r += b ? "true" : "false"; break;
        case Int: r += s; break;
        case Str: escape(r, s); break;
        case Arr:
            r.push_back('[');
            for (size_t i = 0; i < a.size(); ++i) {
                if (i) r.push_back(',');
                a[i]->dumpTo(r);
            }
            r.push_back(']');
            break;
        case Obj: {
            std::vector<size_t> idx(o.size());
            for (size_t i = 0; i < idx.size(); ++i) idx[i] = i;
            std::sort(idx.begin(), idx.end(), [&](size_t x, size_t y) { return o[x].first < o[y].first; });
            r.push_back('{');
            for (size_t i = 0; i < idx.size(); ++i) {
                if (i) r.push_back(',');
                escape(r, o[idx[i]].first);
                r.push_back(':');
                o[idx[i]].second->dumpTo(r);
            }
            r.push_back('}');
            break;
        }
        }
    }
    std::string dump() const {
        std::string r;
        dumpTo(r);
        return r;
    }
};

size_t utf8Len(const unsigned char *p, const unsigned char *end) {
    unsigned char c = *p;
    auto cont = [&](size_t i, unsigned char lo, unsigned char hi) {
        return p + i < end && p[i] >= lo && p[i] <= hi;
    };
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) return cont(1, 0x80, 0xBF) ? 2 : 0;
    if (c >= 0xE0 && c <= 0xEF) {
        unsigned char lo = c == 0xE0 ? 0xA0 : 0x80, hi = c == 0xED ? 0x9F : 0xBF;
        return cont(1, lo, hi) && cont(2, 0x80, 0xBF) ? 3 : 0;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        unsigned char lo = c == 0xF0 ? 0x90 : 0x80, hi = c == 0xF4 ? 0x8F : 0xBF;
        return cont(1, lo, hi) && cont(2, 0x80, 0xBF) && cont(3, 0x80, 0xBF) ? 4 : 0;
    }
    return 0;
}

void appendUtf8(std::string &o, uint32_t cp) {
    if (cp < 0x80) {
        o.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        o.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        o.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        o.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        o.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        o.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        o.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        o.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        o.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        o.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

struct Parser {
    const unsigned char *p;
    const unsigned char *end;
    const k_ser_limits &L;
    size_t depthLimit;
    size_t members = 0;

    void ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }

    uint32_t hex4() {
        if (end - p < 4) fail(K_SER_INVALID);
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i, ++p) {
            int d = *p >= '0' && *p <= '9'   ? *p - '0'
                    : *p >= 'a' && *p <= 'f' ? *p - 'a' + 10
                    : *p >= 'A' && *p <= 'F' ? *p - 'A' + 10
                                             : -1;
            if (d < 0) fail(K_SER_INVALID);
            v = (v << 4) | static_cast<uint32_t>(d);
        }
        return v;
    }

    void string(std::string &out) {
        ++p; // opening quote
        const unsigned char *q = p;
        while (q < end && *q != '"') q += *q == '\\' ? 2 : 1;
        if (q >= end) fail(K_SER_INVALID);
        out.reserve(static_cast<size_t>(q - p)); // decoded text is never longer: no reallocation
        while (p < end && *p != '"') {
            unsigned char c = *p;
            if (c < 0x20) fail(K_SER_INVALID);
            if (c != '\\') {
                size_t n = utf8Len(p, end);
                if (!n) fail(K_SER_INVALID);
                out.append(reinterpret_cast<const char *>(p), n);
                p += n;
                continue;
            }
            if (++p >= end) fail(K_SER_INVALID);
            switch (*p++) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                uint32_t cp = hex4();
                if (cp >= 0xDC00 && cp <= 0xDFFF) fail(K_SER_INVALID);
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (end - p < 2 || p[0] != '\\' || p[1] != 'u') fail(K_SER_INVALID);
                    p += 2;
                    uint32_t lo = hex4();
                    if (lo < 0xDC00 || lo > 0xDFFF) fail(K_SER_INVALID);
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                appendUtf8(out, cp);
                break;
            }
            default: fail(K_SER_INVALID);
            }
        }
        if (p >= end) fail(K_SER_INVALID);
        ++p; // closing quote
    }

    bool literal(const char *w) {
        size_t n = std::strlen(w);
        if (static_cast<size_t>(end - p) < n || std::memcmp(p, w, n) != 0) return false;
        p += n;
        return true;
    }

    void value(json &v, size_t depth) {
        ws();
        if (p >= end) fail(K_SER_INVALID);
        switch (*p) {
        case '{': {
            if (depth + 1 > depthLimit) fail(K_SER_LIMIT);
            v.t = json::Obj;
            ++p;
            ws();
            if (p < end && *p == '}') {
                ++p;
                return;
            }
            std::set<std::string> seen;
            for (;;) {
                ws();
                if (p >= end || *p != '"') fail(K_SER_INVALID);
                std::string key;
                string(key);
                if (!seen.insert(key).second) fail(K_SER_INVALID);
                if (++members > L.max_members) fail(K_SER_LIMIT);
                ws();
                if (p >= end || *p != ':') fail(K_SER_INVALID);
                ++p;
                auto child = std::make_unique<json>();
                value(*child, depth + 1);
                v.o.emplace_back(std::move(key), std::move(child));
                ws();
                if (p < end && *p == ',') {
                    ++p;
                    continue;
                }
                if (p < end && *p == '}') {
                    ++p;
                    return;
                }
                fail(K_SER_INVALID);
            }
        }
        case '[': {
            if (depth + 1 > depthLimit) fail(K_SER_LIMIT);
            v.t = json::Arr;
            ++p;
            ws();
            if (p < end && *p == ']') {
                ++p;
                return;
            }
            for (;;) {
                if (++members > L.max_members) fail(K_SER_LIMIT);
                auto child = std::make_unique<json>();
                value(*child, depth + 1);
                v.a.push_back(std::move(child));
                ws();
                if (p < end && *p == ',') {
                    ++p;
                    continue;
                }
                if (p < end && *p == ']') {
                    ++p;
                    return;
                }
                fail(K_SER_INVALID);
            }
        }
        case '"':
            v.t = json::Str;
            string(v.s);
            return;
        case 't':
            if (!literal("true")) fail(K_SER_INVALID);
            v.t = json::Bool;
            v.b = true;
            return;
        case 'f':
            if (!literal("false")) fail(K_SER_INVALID);
            v.t = json::Bool;
            return;
        case 'n':
            if (!literal("null")) fail(K_SER_INVALID);
            return;
        default: {
            const unsigned char *st = p;
            if (*p == '-') ++p;
            if (p >= end || *p < '0' || *p > '9') fail(K_SER_INVALID);
            if (*p == '0') ++p;
            else
                while (p < end && *p >= '0' && *p <= '9') ++p;
            if (p - st > 18) fail(K_SER_LIMIT);
            if (p < end && (*p == '.' || *p == 'e' || *p == 'E')) fail(K_SER_UNSUPPORTED);
            v.t = json::Int;
            v.s.assign(reinterpret_cast<const char *>(st), static_cast<size_t>(p - st));
            return;
        }
        }
    }
};

json parseStrict(const unsigned char *d, size_t n, const k_ser_limits &L, size_t maxDepth) {
    if (!d || n == 0) fail(K_SER_INVALID);
    if (n > L.max_input) fail(K_SER_LIMIT);
    size_t depthLimit = std::min<size_t>(std::min(maxDepth, L.max_depth), 64);
    json root;
    Parser ps{d, d + n, L, depthLimit};
    ps.value(root, 0);
    ps.ws();
    if (ps.p != ps.end) fail(K_SER_INVALID);
    return root;
}

const std::string &strMember(const json &o, const char *k) {
    auto it = o.find(k);
    if (it == o.end() || !it->is_string()) fail(K_SER_INVALID);
    return it->get_ref<const std::string &>();
}

Sec bytesMember(const json &o, const char *k, size_t exact, size_t maxLen) {
    const std::string &s = strMember(o, k);
    Sec r = b64dec(s.data(), s.size(), maxLen);
    if (r.size() == 0 || (exact && r.size() != exact)) fail(K_SER_INVALID);
    return r;
}

void checkText(const char *s, size_t max) {
    if (!s) fail(K_SER_INVALID);
    size_t n = std::strlen(s);
    if (n == 0 || n > max) fail(K_SER_INVALID);
    for (size_t i = 0; i < n; ++i)
        if (static_cast<unsigned char>(s[i]) < 0x20 || static_cast<unsigned char>(s[i]) > 0x7e)
            fail(K_SER_INVALID);
}

void appendEscaped(std::string &o, const char *s) {
    o.push_back('"');
    for (; *s; ++s) {
        if (*s == '"' || *s == '\\') o.push_back('\\');
        o.push_back(*s);
    }
    o.push_back('"');
}

struct JsonOut {
    SecStr out;
    bool first = true;
    explicit JsonOut(size_t reserve) : out(reserve) { out.s.push_back('{'); }
    void name(const char *n) {
        if (!first) out.s.push_back(',');
        first = false;
        out.s.push_back('"');
        out.s += n;
        out.s += "\":";
    }
    void str(const char *n, const char *v) {
        name(n);
        appendEscaped(out.s, v);
    }
    void bytes(const char *n, const unsigned char *p, size_t len) {
        name(n);
        out.s.push_back('"');
        b64enc(out.s, p, len);
        out.s.push_back('"');
    }
    void bytes(const char *n, const Sec &b) { bytes(n, b.data(), b.size()); }
    const std::string &finish() {
        out.s.push_back('}');
        return out.s;
    }
};

// ---- JWK common ------------------------------------------------------------

const char *const kKnownOps[] = {"sign",    "verify",    "encrypt",   "decrypt",
                                 "wrapKey", "unwrapKey", "deriveKey", "deriveBits"};

bool inList(const char *k, std::initializer_list<const char *> l) {
    for (const char *x : l)
        if (std::strcmp(k, x) == 0) return true;
    return false;
}

void checkCommon(const json &o, std::initializer_list<const char *> specific) {
    if (!o.is_object()) fail(K_SER_INVALID);
    for (auto it = o.begin(); it != o.end(); ++it) {
        const std::string k = it.key();
        if (!inList(k.c_str(), {"kty", "kid", "use", "key_ops", "alg", "ext"}) &&
            !inList(k.c_str(), specific))
            fail(K_SER_INVALID);
    }
    strMember(o, "kty");
    if (o.contains("kid")) {
        const auto &s = strMember(o, "kid");
        if (s.empty() || s.size() > 256) fail(K_SER_INVALID);
    }
    if (o.contains("use")) {
        const auto &s = strMember(o, "use");
        if (s != "sig" && s != "enc") fail(K_SER_INVALID);
    }
    if (o.contains("alg")) {
        if (strMember(o, "alg").size() > 64) fail(K_SER_INVALID);
    }
    if (o.contains("ext") && !o.at("ext").is_boolean()) fail(K_SER_INVALID);
    if (o.contains("key_ops")) {
        const json &ops = o.at("key_ops");
        if (!ops.is_array() || ops.empty()) fail(K_SER_INVALID);
        std::set<std::string> seen;
        for (const auto &op : ops) {
            if (!op.is_string()) fail(K_SER_INVALID);
            bool known = false;
            for (const char *k : kKnownOps) known = known || op.get_ref<const std::string &>() == k;
            if (!known || !seen.insert(op.get<std::string>()).second) fail(K_SER_INVALID);
        }
    }
}

BnPtr bnFrom(const Sec &s) {
    if (s.size() == 0 || s.data()[0] == 0) fail(K_SER_INVALID); // minimal encoding
    BnPtr b(BN_bin2bn(s.data(), static_cast<int>(s.size()), nullptr));
    if (!b) fail(K_SER_OPERATION);
    return b;
}

BnPtr getBn(EVP_PKEY *k, const char *name) {
    BIGNUM *b = nullptr;
    if (!EVP_PKEY_get_bn_param(k, name, &b) || !b) return nullptr;
    return BnPtr(b);
}

Sec bnBytes(const BIGNUM *b, size_t padTo) {
    int n = BN_num_bytes(b);
    size_t len = padTo ? padTo : static_cast<size_t>(n);
    if (n <= 0 || static_cast<size_t>(n) > len) fail(K_SER_OPERATION);
    Sec s(len);
    if (BN_bn2binpad(b, s.data(), static_cast<int>(len)) != static_cast<int>(len))
        fail(K_SER_OPERATION);
    return s;
}

struct Curve {
    const char *jwk;
    const char *group;
    size_t coord;
};
const Curve kEcCurves[] = {{"P-256", "prime256v1", 32},
                           {"P-384", "secp384r1", 48},
                           {"P-521", "secp521r1", 66},
                           {"secp256k1", "secp256k1", 32}};

struct Okp {
    const char *jwk;
    const char *name;
    size_t len;
};
const Okp kOkp[] = {{"Ed25519", "ED25519", 32},
                    {"Ed448", "ED448", 57},
                    {"X25519", "X25519", 32},
                    {"X448", "X448", 56}};

const Curve *ecByGroup(const char *g) {
    for (const auto &c : kEcCurves) {
        if (std::strcmp(c.group, g) == 0) return &c;
    }
    if (std::strcmp(g, "P-256") == 0) return &kEcCurves[0];
    if (std::strcmp(g, "P-384") == 0) return &kEcCurves[1];
    if (std::strcmp(g, "P-521") == 0) return &kEcCurves[2];
    return nullptr;
}

void exportPkey(EVP_PKEY *k, bool priv, const char *kid, k_ser_buffer *out) {
    if (!k || !out) fail(K_SER_INVALID);
    if (kid) checkText(kid, 256);
    JsonOut j(32768);
    if (EVP_PKEY_is_a(k, "RSA")) {
        BnPtr n = getBn(k, OSSL_PKEY_PARAM_RSA_N), e = getBn(k, OSSL_PKEY_PARAM_RSA_E);
        if (!n || !e) fail(K_SER_OPERATION);
        BnPtr d = getBn(k, OSSL_PKEY_PARAM_RSA_D);
        if (priv && !d) fail(K_SER_INVALID);
        j.str("kty", "RSA");
        j.bytes("n", bnBytes(n.get(), 0));
        j.bytes("e", bnBytes(e.get(), 0));
        if (priv) {
            if (getBn(k, OSSL_PKEY_PARAM_RSA_FACTOR3)) fail(K_SER_UNSUPPORTED);
            BnPtr p = getBn(k, OSSL_PKEY_PARAM_RSA_FACTOR1), q = getBn(k, OSSL_PKEY_PARAM_RSA_FACTOR2),
                  dp = getBn(k, OSSL_PKEY_PARAM_RSA_EXPONENT1),
                  dq = getBn(k, OSSL_PKEY_PARAM_RSA_EXPONENT2),
                  qi = getBn(k, OSSL_PKEY_PARAM_RSA_COEFFICIENT1);
            if (!p || !q || !dp || !dq || !qi) fail(K_SER_UNSUPPORTED);
            j.bytes("d", bnBytes(d.get(), 0));
            j.bytes("p", bnBytes(p.get(), 0));
            j.bytes("q", bnBytes(q.get(), 0));
            j.bytes("dp", bnBytes(dp.get(), 0));
            j.bytes("dq", bnBytes(dq.get(), 0));
            j.bytes("qi", bnBytes(qi.get(), 0));
        }
    } else if (EVP_PKEY_is_a(k, "EC")) {
        char grp[64] = {0};
        size_t gl = 0;
        if (!EVP_PKEY_get_utf8_string_param(k, OSSL_PKEY_PARAM_GROUP_NAME, grp, sizeof grp, &gl))
            fail(K_SER_UNSUPPORTED);
        const Curve *c = ecByGroup(grp);
        if (!c) fail(K_SER_UNSUPPORTED);
        BnPtr x = getBn(k, OSSL_PKEY_PARAM_EC_PUB_X), y = getBn(k, OSSL_PKEY_PARAM_EC_PUB_Y);
        if (!x || !y) fail(K_SER_OPERATION);
        BnPtr d = getBn(k, OSSL_PKEY_PARAM_PRIV_KEY);
        if (priv && !d) fail(K_SER_INVALID);
        j.str("kty", "EC");
        j.str("crv", c->jwk);
        j.bytes("x", bnBytes(x.get(), c->coord));
        j.bytes("y", bnBytes(y.get(), c->coord));
        if (priv) j.bytes("d", bnBytes(d.get(), c->coord));
    } else {
        const Okp *t = nullptr;
        for (const auto &o : kOkp)
            if (EVP_PKEY_is_a(k, o.name)) t = &o;
        if (!t) fail(K_SER_UNSUPPORTED);
        Sec x(t->len);
        size_t xl = x.size();
        if (!EVP_PKEY_get_raw_public_key(k, x.data(), &xl) || xl != t->len) fail(K_SER_OPERATION);
        j.str("kty", "OKP");
        j.str("crv", t->jwk);
        j.bytes("x", x);
        if (priv) {
            Sec d(t->len);
            size_t dl = d.size();
            if (!EVP_PKEY_get_raw_private_key(k, d.data(), &dl) || dl != t->len)
                fail(K_SER_INVALID);
            j.bytes("d", d);
        }
    }
    if (kid) j.str("kid", kid);
    emitText(out, j.finish());
}

PkeyPtr buildKey(const char *alg, OSSL_PARAM_BLD *b, int selection) {
    OSSL_PARAM *ps = OSSL_PARAM_BLD_to_param(b);
    if (!ps) fail(K_SER_OPERATION);
    struct PF {
        OSSL_PARAM *p;
        ~PF() { OSSL_PARAM_free(p); }
    } pf{ps};
    CtxPtr c(EVP_PKEY_CTX_new_from_name(nullptr, alg, nullptr));
    if (!c) fail(K_SER_UNSUPPORTED);
    if (EVP_PKEY_fromdata_init(c.get()) <= 0) fail(K_SER_OPERATION);
    EVP_PKEY *k = nullptr;
    if (EVP_PKEY_fromdata(c.get(), &k, selection, ps) <= 0 || !k) fail(K_SER_INVALID);
    return PkeyPtr(k);
}

void checkKey(EVP_PKEY *k, bool priv) {
    CtxPtr c(EVP_PKEY_CTX_new_from_pkey(nullptr, k, nullptr));
    if (!c) fail(K_SER_OPERATION);
    int r = priv ? EVP_PKEY_check(c.get()) : EVP_PKEY_public_check(c.get());
    if (r != 1) fail(K_SER_INVALID);
}

void pushBn(OSSL_PARAM_BLD *b, const char *name, const BIGNUM *v) {
    if (!OSSL_PARAM_BLD_push_BN(b, name, v)) fail(K_SER_OPERATION);
}

PkeyPtr importRsa(const json &o, const k_ser_limits &L, bool &priv) {
    checkCommon(o, {"n", "e", "d", "p", "q", "dp", "dq", "qi", "oth"});
    if (o.contains("oth")) fail(K_SER_UNSUPPORTED);
    const size_t maxLen = L.max_rsa_bits / 8 + 1;
    Sec nb = bytesMember(o, "n", 0, maxLen), eb = bytesMember(o, "e", 0, 32);
    BnPtr n = bnFrom(nb), e = bnFrom(eb);
    int bits = BN_num_bits(n.get());
    if (bits < 0 || static_cast<uint32_t>(bits) < L.min_rsa_bits ||
        static_cast<uint32_t>(bits) > L.max_rsa_bits)
        fail(K_SER_LIMIT);
    if (!BN_is_odd(n.get()) || !BN_is_odd(e.get()) || BN_num_bits(e.get()) < 2) fail(K_SER_INVALID);
    static const char *const priv_names[] = {"d", "p", "q", "dp", "dq", "qi"};
    int present = 0;
    for (const char *p : priv_names) present += o.contains(p) ? 1 : 0;
    if (present != 0 && present != 6) fail(K_SER_INVALID);
    priv = present == 6;
    BldPtr b(OSSL_PARAM_BLD_new());
    if (!b) fail(K_SER_NOMEM);
    pushBn(b.get(), OSSL_PKEY_PARAM_RSA_N, n.get());
    pushBn(b.get(), OSSL_PKEY_PARAM_RSA_E, e.get());
    if (priv) {
        BnPtr d = bnFrom(bytesMember(o, "d", 0, nb.size())), p = bnFrom(bytesMember(o, "p", 0, nb.size())),
              q = bnFrom(bytesMember(o, "q", 0, nb.size())), dp = bnFrom(bytesMember(o, "dp", 0, nb.size())),
              dq = bnFrom(bytesMember(o, "dq", 0, nb.size())), qi = bnFrom(bytesMember(o, "qi", 0, nb.size()));
        pushBn(b.get(), OSSL_PKEY_PARAM_RSA_D, d.get());
        pushBn(b.get(), OSSL_PKEY_PARAM_RSA_FACTOR1, p.get());
        pushBn(b.get(), OSSL_PKEY_PARAM_RSA_FACTOR2, q.get());
        pushBn(b.get(), OSSL_PKEY_PARAM_RSA_EXPONENT1, dp.get());
        pushBn(b.get(), OSSL_PKEY_PARAM_RSA_EXPONENT2, dq.get());
        pushBn(b.get(), OSSL_PKEY_PARAM_RSA_COEFFICIENT1, qi.get());
        PkeyPtr k = buildKey("RSA", b.get(), EVP_PKEY_KEYPAIR);
        checkKey(k.get(), true);
        return k;
    }
    PkeyPtr k = buildKey("RSA", b.get(), EVP_PKEY_PUBLIC_KEY);
    checkKey(k.get(), false);
    return k;
}

PkeyPtr importEc(const json &o, bool &priv) {
    checkCommon(o, {"crv", "x", "y", "d"});
    const std::string &crv = strMember(o, "crv");
    const Curve *c = nullptr;
    for (const auto &x : kEcCurves)
        if (crv == x.jwk) c = &x;
    if (!c) fail(K_SER_UNSUPPORTED);
    Sec x = bytesMember(o, "x", c->coord, c->coord), y = bytesMember(o, "y", c->coord, c->coord);
    Sec pub(1 + 2 * c->coord);
    pub.data()[0] = 0x04;
    std::memcpy(pub.data() + 1, x.data(), c->coord);
    std::memcpy(pub.data() + 1 + c->coord, y.data(), c->coord);
    priv = o.contains("d");
    BldPtr b(OSSL_PARAM_BLD_new());
    if (!b) fail(K_SER_NOMEM);
    if (!OSSL_PARAM_BLD_push_utf8_string(b.get(), OSSL_PKEY_PARAM_GROUP_NAME, c->group, 0) ||
        !OSSL_PARAM_BLD_push_octet_string(b.get(), OSSL_PKEY_PARAM_PUB_KEY, pub.data(), pub.size()))
        fail(K_SER_OPERATION);
    BnPtr d;
    if (priv) {
        Sec db = bytesMember(o, "d", c->coord, c->coord);
        d.reset(BN_bin2bn(db.data(), static_cast<int>(db.size()), nullptr));
        if (!d) fail(K_SER_OPERATION);
        pushBn(b.get(), OSSL_PKEY_PARAM_PRIV_KEY, d.get());
    }
    PkeyPtr k = buildKey("EC", b.get(), priv ? EVP_PKEY_KEYPAIR : EVP_PKEY_PUBLIC_KEY);
    checkKey(k.get(), priv);
    return k;
}

PkeyPtr importOkp(const json &o, bool &priv) {
    checkCommon(o, {"crv", "x", "d"});
    const std::string &crv = strMember(o, "crv");
    const Okp *t = nullptr;
    for (const auto &x : kOkp)
        if (crv == x.jwk) t = &x;
    if (!t) fail(K_SER_UNSUPPORTED);
    Sec x = bytesMember(o, "x", t->len, t->len);
    priv = o.contains("d");
    if (!priv) {
        PkeyPtr k(EVP_PKEY_new_raw_public_key_ex(nullptr, t->name, nullptr, x.data(), x.size()));
        if (!k) fail(K_SER_INVALID);
        return k;
    }
    Sec d = bytesMember(o, "d", t->len, t->len);
    PkeyPtr k(EVP_PKEY_new_raw_private_key_ex(nullptr, t->name, nullptr, d.data(), d.size()));
    if (!k) fail(K_SER_INVALID);
    Sec derived(t->len);
    size_t dl = derived.size();
    if (!EVP_PKEY_get_raw_public_key(k.get(), derived.data(), &dl) || dl != t->len)
        fail(K_SER_OPERATION);
    if (CRYPTO_memcmp(derived.data(), x.data(), t->len) != 0) fail(K_SER_INVALID);
    return k;
}

int ktyOf(const json &o) {
    if (!o.is_object()) fail(K_SER_INVALID);
    const std::string &t = strMember(o, "kty");
    if (t == "RSA") return K_JWK_KTY_RSA;
    if (t == "EC") return K_JWK_KTY_EC;
    if (t == "OKP") return K_JWK_KTY_OKP;
    if (t == "oct") return K_JWK_KTY_OCT;
    fail(K_SER_UNSUPPORTED);
}

// ---- crypto helpers ----------------------------------------------------------

struct Ecb {
    EVP_CIPHER_CTX *c = nullptr;
    Ecb(const unsigned char *k, size_t kl, bool enc) {
        const EVP_CIPHER *ci = kl == 16   ? EVP_aes_128_ecb()
                               : kl == 24 ? EVP_aes_192_ecb()
                               : kl == 32 ? EVP_aes_256_ecb()
                                          : nullptr;
        if (!ci || !k) fail(K_SER_INVALID);
        c = EVP_CIPHER_CTX_new();
        if (!c) fail(K_SER_NOMEM);
        if (EVP_CipherInit_ex(c, ci, nullptr, k, nullptr, enc ? 1 : 0) != 1) {
            EVP_CIPHER_CTX_free(c);
            fail(K_SER_OPERATION);
        }
        EVP_CIPHER_CTX_set_padding(c, 0);
    }
    Ecb(const Ecb &) = delete;
    Ecb &operator=(const Ecb &) = delete;
    ~Ecb() { EVP_CIPHER_CTX_free(c); }
    void blk(const unsigned char *in, unsigned char *out) {
        unsigned char t[16];
        int l = 0;
        if (EVP_CipherUpdate(c, t, &l, in, 16) != 1 || l != 16) {
            OPENSSL_cleanse(t, sizeof t);
            fail(K_SER_OPERATION);
        }
        std::memcpy(out, t, 16);
        OPENSSL_cleanse(t, sizeof t);
    }
};

void xorCounter(unsigned char *a, uint64_t t) {
    for (int k = 0; k < 8; ++k) a[7 - k] ^= static_cast<unsigned char>((t >> (8 * k)) & 0xff);
}

void kwWrapCore(Ecb &e, unsigned char *A, unsigned char *R, size_t n) {
    unsigned char B[16];
    for (uint64_t j = 0; j < 6; ++j)
        for (size_t i = 1; i <= n; ++i) {
            std::memcpy(B, A, 8);
            std::memcpy(B + 8, R + 8 * (i - 1), 8);
            e.blk(B, B);
            std::memcpy(A, B, 8);
            xorCounter(A, n * j + i);
            std::memcpy(R + 8 * (i - 1), B + 8, 8);
        }
    OPENSSL_cleanse(B, sizeof B);
}

void kwUnwrapCore(Ecb &e, unsigned char *A, unsigned char *R, size_t n) {
    unsigned char B[16];
    for (int j = 5; j >= 0; --j)
        for (size_t i = n; i >= 1; --i) {
            xorCounter(A, static_cast<uint64_t>(n) * static_cast<uint64_t>(j) + i);
            std::memcpy(B, A, 8);
            std::memcpy(B + 8, R + 8 * (i - 1), 8);
            e.blk(B, B);
            std::memcpy(A, B, 8);
            std::memcpy(R + 8 * (i - 1), B + 8, 8);
        }
    OPENSSL_cleanse(B, sizeof B);
}

const unsigned char kKwIv[8] = {0xA6, 0xA6, 0xA6, 0xA6, 0xA6, 0xA6, 0xA6, 0xA6};
const unsigned char kKwpPrefix[4] = {0xA6, 0x59, 0x59, 0xA6};

Sec kwWrap(const k_ser_limits &L, const unsigned char *kek, size_t kl, const unsigned char *in,
           size_t len, bool padded) {
    if (!in) fail(K_SER_INVALID);
    if (len > L.max_plaintext) fail(K_SER_LIMIT);
    if (!padded) {
        if (len < 16 || len % 8) fail(K_SER_INVALID);
        size_t n = len / 8;
        Sec out(len + 8);
        std::memcpy(out.data(), kKwIv, 8);
        std::memcpy(out.data() + 8, in, len);
        Ecb e(kek, kl, true);
        kwWrapCore(e, out.data(), out.data() + 8, n);
        return out;
    }
    if (len < 1) fail(K_SER_INVALID);
    size_t n = (len + 7) / 8;
    Sec out((n + 1) * 8);
    std::memcpy(out.data(), kKwpPrefix, 4);
    out.data()[4] = static_cast<unsigned char>(len >> 24);
    out.data()[5] = static_cast<unsigned char>(len >> 16);
    out.data()[6] = static_cast<unsigned char>(len >> 8);
    out.data()[7] = static_cast<unsigned char>(len);
    std::memcpy(out.data() + 8, in, len);
    Ecb e(kek, kl, true);
    if (n == 1) {
        e.blk(out.data(), out.data());
    } else {
        kwWrapCore(e, out.data(), out.data() + 8, n);
    }
    return out;
}

Sec kwUnwrap(const k_ser_limits &L, const unsigned char *kek, size_t kl, const unsigned char *in,
             size_t len, bool padded) {
    if (!in) fail(K_SER_INVALID);
    if (len > L.max_plaintext + 16) fail(K_SER_LIMIT);
    if (len % 8 || len < (padded ? 16u : 24u)) fail(K_SER_INVALID);
    Ecb e(kek, kl, false);
    size_t n = len / 8 - 1;
    Sec w(len);
    unsigned char *A = w.data();
    unsigned char *R = w.data() + 8;
    if (padded && n == 1) {
        e.blk(in, w.data());
    } else {
        std::memcpy(w.data(), in, len);
        kwUnwrapCore(e, A, R, n);
    }
    if (!padded) {
        if (CRYPTO_memcmp(A, kKwIv, 8) != 0) fail(K_SER_AUTH);
        Sec out(n * 8);
        std::memcpy(out.data(), R, n * 8);
        return out;
    }
    size_t mli = (size_t(A[4]) << 24) | (size_t(A[5]) << 16) | (size_t(A[6]) << 8) | A[7];
    bool bad = CRYPTO_memcmp(A, kKwpPrefix, 4) != 0;
    bad = bad || mli > n * 8 || mli + 8 <= n * 8 || mli == 0;
    if (!bad)
        for (size_t i = mli; i < n * 8; ++i) bad = bad || R[i] != 0;
    if (bad) fail(K_SER_AUTH);
    Sec out(mli);
    std::memcpy(out.data(), R, mli);
    return out;
}

void randomBytes(unsigned char *p, size_t n) {
    if (RAND_priv_bytes(p, static_cast<int>(n)) != 1) fail(K_SER_OPERATION);
}

Sec pbes2Kek(const unsigned char *pass, size_t pl, const Sec &p2s, uint32_t p2c) {
    static const char name[] = "PBES2-HS512+A256KW";
    Sec salt(sizeof(name) + p2s.size()); // includes the NUL separator
    std::memcpy(salt.data(), name, sizeof(name));
    std::memcpy(salt.data() + sizeof(name), p2s.data(), p2s.size());
    static const unsigned char dummy = 0;
    Sec kek(32);
    if (PKCS5_PBKDF2_HMAC(reinterpret_cast<const char *>(pl ? pass : &dummy), static_cast<int>(pl),
                          salt.data(), static_cast<int>(salt.size()), static_cast<int>(p2c),
                          EVP_sha512(), 32, kek.data()) != 1)
        fail(K_SER_OPERATION);
    return kek;
}

void gcmSeal(const unsigned char *cek, const unsigned char *iv, const std::string &aad,
             const unsigned char *pt, size_t n, Sec &ct, unsigned char *tag) {
    CipherPtr c(EVP_CIPHER_CTX_new());
    if (!c) fail(K_SER_NOMEM);
    int l = 0;
    unsigned char fin[16];
    if (EVP_EncryptInit_ex(c.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(c.get(), EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr) != 1 ||
        EVP_EncryptInit_ex(c.get(), nullptr, nullptr, cek, iv) != 1 ||
        EVP_EncryptUpdate(c.get(), nullptr, &l, reinterpret_cast<const unsigned char *>(aad.data()),
                          static_cast<int>(aad.size())) != 1)
        fail(K_SER_OPERATION);
    ct = Sec(n);
    if (n && EVP_EncryptUpdate(c.get(), ct.data(), &l, pt, static_cast<int>(n)) != 1)
        fail(K_SER_OPERATION);
    if (EVP_EncryptFinal_ex(c.get(), fin, &l) != 1 ||
        EVP_CIPHER_CTX_ctrl(c.get(), EVP_CTRL_AEAD_GET_TAG, 16, tag) != 1)
        fail(K_SER_OPERATION);
}

Sec gcmOpen(const unsigned char *cek, const Sec &iv, const std::string &aad, const Sec &ct,
            const Sec &tag) {
    CipherPtr c(EVP_CIPHER_CTX_new());
    if (!c) fail(K_SER_NOMEM);
    int l = 0;
    unsigned char fin[16];
    if (EVP_DecryptInit_ex(c.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(c.get(), EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr) != 1 ||
        EVP_DecryptInit_ex(c.get(), nullptr, nullptr, cek, iv.data()) != 1 ||
        EVP_DecryptUpdate(c.get(), nullptr, &l, reinterpret_cast<const unsigned char *>(aad.data()),
                          static_cast<int>(aad.size())) != 1)
        fail(K_SER_OPERATION);
    Sec pt(ct.size());
    if (ct.size() && EVP_DecryptUpdate(c.get(), pt.data(), &l, ct.data(), static_cast<int>(ct.size())) != 1)
        fail(K_SER_AUTH);
    unsigned char t[16];
    std::memcpy(t, tag.data(), 16);
    if (EVP_CIPHER_CTX_ctrl(c.get(), EVP_CTRL_AEAD_SET_TAG, 16, t) != 1 ||
        EVP_DecryptFinal_ex(c.get(), fin, &l) != 1)
        fail(K_SER_AUTH);
    return pt;
}

// ---- JWE ---------------------------------------------------------------------

const char *algName(int alg) {
    switch (alg) {
    case K_JWE_ALG_DIR: return "dir";
    case K_JWE_ALG_A256KW: return "A256KW";
    case K_JWE_ALG_PBES2_HS512_A256KW: return "PBES2-HS512+A256KW";
    default: fail(K_SER_UNSUPPORTED);
    }
}

struct Jwe {
    bool flat = false;
    int alg = 0;
    uint32_t p2c = 0;
    Sec p2s;
    std::string kid, cty, typ, prot;
    Sec ek, iv, ct, tag;
};

Jwe parseJwe(const unsigned char *d, size_t n, const k_ser_limits &L) {
    if (!d || n == 0) fail(K_SER_INVALID);
    if (n > L.max_input) fail(K_SER_LIMIT);
    const size_t maxCt = L.max_plaintext;
    Jwe j;
    std::string eks, ivs, cts, tags;
    if (d[0] == '{') {
        j.flat = true;
        json o = parseStrict(d, n, L, 2);
        for (auto it = o.begin(); it != o.end(); ++it) {
            const std::string k = it.key();
            if (k == "unprotected" || k == "header" || k == "aad" || k == "recipients")
                fail(K_SER_UNSUPPORTED);
            if (!inList(k.c_str(), {"protected", "encrypted_key", "iv", "ciphertext", "tag"}))
                fail(K_SER_INVALID);
        }
        j.prot = strMember(o, "protected");
        if (o.contains("encrypted_key")) eks = strMember(o, "encrypted_key");
        ivs = strMember(o, "iv");
        cts = strMember(o, "ciphertext");
        tags = strMember(o, "tag");
    } else {
        std::string_view all(reinterpret_cast<const char *>(d), n);
        std::string_view parts[5];
        size_t start = 0, idx = 0;
        for (size_t i = 0; i <= all.size(); ++i) {
            if (i == all.size() || all[i] == '.') {
                if (idx >= 5) fail(K_SER_INVALID);
                parts[idx++] = all.substr(start, i - start);
                start = i + 1;
            }
        }
        if (idx != 5) fail(K_SER_INVALID);
        j.prot = std::string(parts[0]);
        eks = std::string(parts[1]);
        ivs = std::string(parts[2]);
        cts = std::string(parts[3]);
        tags = std::string(parts[4]);
    }
    if (j.prot.empty() || j.prot.size() > 4096) fail(K_SER_INVALID);
    Sec hdr = b64dec(j.prot.data(), j.prot.size(), 4096);
    json h = parseStrict(hdr.data(), hdr.size(), L, 2);
    if (!h.is_object()) fail(K_SER_INVALID);
    for (auto it = h.begin(); it != h.end(); ++it) {
        const std::string k = it.key();
        if (!inList(k.c_str(), {"alg", "enc", "kid", "cty", "typ", "p2s", "p2c"}))
            fail(K_SER_UNSUPPORTED); // crit, zip, jku, jwk, x5u... and anything unknown
    }
    const std::string &alg = strMember(h, "alg");
    if (alg == "dir") j.alg = K_JWE_ALG_DIR;
    else if (alg == "A256KW") j.alg = K_JWE_ALG_A256KW;
    else if (alg == "PBES2-HS512+A256KW") j.alg = K_JWE_ALG_PBES2_HS512_A256KW;
    else fail(K_SER_UNSUPPORTED);
    if (strMember(h, "enc") != "A256GCM") fail(K_SER_UNSUPPORTED);
    for (const char *name : {"kid", "cty", "typ"}) {
        if (!h.contains(name)) continue;
        const std::string &v = strMember(h, name);
        if (v.empty() || v.size() > 256) fail(K_SER_INVALID);
        (std::strcmp(name, "kid") == 0 ? j.kid : std::strcmp(name, "cty") == 0 ? j.cty : j.typ) = v;
    }
    if (j.alg == K_JWE_ALG_PBES2_HS512_A256KW) {
        if (!h.contains("p2c") || !h.contains("p2s")) fail(K_SER_INVALID);
        const json &c = h.at("p2c");
        if (!c.is_number_unsigned()) fail(K_SER_INVALID);
        uint64_t v = c.get<uint64_t>();
        if (v < L.min_p2c || v > L.max_p2c) fail(K_SER_LIMIT);
        j.p2c = static_cast<uint32_t>(v);
        const std::string &s = strMember(h, "p2s");
        j.p2s = b64dec(s.data(), s.size(), L.max_p2s);
        if (j.p2s.size() < L.min_p2s) fail(K_SER_LIMIT);
    } else if (h.contains("p2c") || h.contains("p2s")) {
        fail(K_SER_INVALID);
    }
    j.ek = b64dec(eks.data(), eks.size(), 64);
    j.iv = b64dec(ivs.data(), ivs.size(), 12);
    j.ct = b64dec(cts.data(), cts.size(), maxCt);
    j.tag = b64dec(tags.data(), tags.size(), 16);
    if (j.iv.size() != 12 || j.tag.size() != 16) fail(K_SER_INVALID);
    if (j.alg == K_JWE_ALG_DIR ? j.ek.size() != 0 : j.ek.size() != 40) fail(K_SER_INVALID);
    return j;
}

void fillInfo(const Jwe &j, k_jwe_info *info) {
    if (!info) return;
    std::memset(info, 0, sizeof *info);
    try {
        info->alg = j.alg;
        info->flattened = j.flat ? 1 : 0;
        info->p2c = j.p2c;
        info->p2s_len = j.p2s.size();
        emitText(&info->kid, j.kid);
        emitText(&info->cty, j.cty);
        emitText(&info->typ, j.typ);
    } catch (...) {
        k_jwe_info_free(info);
        throw;
    }
}

} // namespace

extern "C" {

void k_ser_buffer_free(k_ser_buffer *b) {
    if (!b) return;
    if (b->data) OPENSSL_clear_free(b->data, b->size);
    b->data = nullptr;
    b->size = 0;
}

void k_ser_limits_default(k_ser_limits *l) {
    if (!l) return;
    l->max_input = 1u << 20;
    l->max_plaintext = 1u << 20;
    l->max_depth = 8;
    l->max_members = 4096;
    l->max_entries = 64;
    l->max_secret = 4096;
    l->max_password = 1024;
    l->min_rsa_bits = 2048;
    l->max_rsa_bits = 16384;
    l->min_p2c = 1000;
    l->max_p2c = 1000000;
    l->min_p2s = 8;
    l->max_p2s = 64;
}

const char *k_ser_status_name(int s) {
    switch (s) {
    case K_SER_OK: return "ok";
    case K_SER_INVALID: return "invalid";
    case K_SER_UNSUPPORTED: return "unsupported";
    case K_SER_OPERATION: return "operation";
    case K_SER_AUTH: return "authentication";
    case K_SER_LIMIT: return "limit";
    case K_SER_NOMEM: return "out-of-memory";
    default: return "unknown";
    }
}

int k_jwk_export_pkey(EVP_PKEY *key, int include_private, const char *kid, k_ser_buffer *out) {
    zero(out);
    return run([&] { exportPkey(key, include_private != 0, kid, out); }, out);
}

static void exportOct(const unsigned char *key, size_t key_len, const char *kid, k_ser_buffer *out) {
    if (!out || !key || key_len == 0) fail(K_SER_INVALID);
    if (kid) checkText(kid, 256);
    JsonOut j(key_len * 2 + 256);
    j.str("kty", "oct");
    j.bytes("k", key, key_len);
    if (kid) j.str("kid", kid);
    emitText(out, j.finish());
}

int k_jwk_export_oct(const unsigned char *key, size_t key_len, const char *kid, k_ser_buffer *out) {
    zero(out);
    return run([&] { exportOct(key, key_len, kid, out); }, out);
}

static void importKeyDoc(const json &doc, const k_ser_limits &L, PkeyPtr &k, bool &priv) {
    int kty = ktyOf(doc);
    if (kty == K_JWK_KTY_RSA) k = importRsa(doc, L, priv);
    else if (kty == K_JWK_KTY_EC) k = importEc(doc, priv);
    else if (kty == K_JWK_KTY_OKP) k = importOkp(doc, priv);
    else fail(K_SER_INVALID);
}

int k_jwk_import_pkey(const unsigned char *data, size_t len, const k_ser_limits *limits,
                      EVP_PKEY **out, int *has_private) {
    if (out) *out = nullptr;
    if (has_private) *has_private = 0;
    return run([&] {
        if (!out) fail(K_SER_INVALID);
        const k_ser_limits &L = limitsOf(limits);
        json doc = parseStrict(data, len, L, L.max_depth);
        bool priv = false;
        PkeyPtr k;
        importKeyDoc(doc, L, k, priv);
        *out = k.release();
        if (has_private) *has_private = priv ? 1 : 0;
    }, out, has_private);
}

int k_jwk_import_oct(const unsigned char *data, size_t len, const k_ser_limits *limits,
                     k_ser_buffer *out) {
    zero(out);
    return run([&] {
        if (!out) fail(K_SER_INVALID);
        const k_ser_limits &L = limitsOf(limits);
        json doc = parseStrict(data, len, L, L.max_depth);
        if (ktyOf(doc) != K_JWK_KTY_OCT) fail(K_SER_INVALID);
        checkCommon(doc, {"k"});
        Sec k = bytesMember(doc, "k", 0, L.max_secret);
        emitSec(out, k);
    }, out);
}

int k_jwk_peek(const unsigned char *data, size_t len, const k_ser_limits *limits, int *kty,
               k_ser_buffer *kid) {
    zero(kid);
    if (kty) *kty = 0;
    return run([&] {
        const k_ser_limits &L = limitsOf(limits);
        json doc = parseStrict(data, len, L, L.max_depth);
        int t = ktyOf(doc);
        if (kid && doc.contains("kid")) emitText(kid, strMember(doc, "kid"));
        if (kty) *kty = t;
    }, kid, kty);
}

int k_jwks_build(const k_ser_buffer *items, size_t count, const k_ser_limits *limits,
                 k_ser_buffer *out) {
    zero(out);
    return run([&] {
        const k_ser_limits &L = limitsOf(limits);
        if (!out || (count && !items)) fail(K_SER_INVALID);
        if (count > L.max_entries) fail(K_SER_LIMIT);
        size_t total = 0;
        for (size_t i = 0; i < count; ++i) {
            if (items[i].size > L.max_input) fail(K_SER_LIMIT);
            total += items[i].size;
        }
        if (total > L.max_input) fail(K_SER_LIMIT);
        SecStr s(total + count + 16); // exact reservation: no reallocation of secret text
        s.s += "{\"keys\":[";
        for (size_t i = 0; i < count; ++i) {
            json doc = parseStrict(items[i].data, items[i].size, L, L.max_depth);
            ktyOf(doc);
            if (i) s.s.push_back(',');
            s.s.append(reinterpret_cast<const char *>(items[i].data), items[i].size);
        }
        s.s += "]}";
        if (s.s.size() > L.max_input) fail(K_SER_LIMIT);
        emitText(out, s.s);
    }, out);
}

int k_jwks_get(const unsigned char *data, size_t len, const k_ser_limits *limits, size_t index,
               size_t *count, k_ser_buffer *item) {
    zero(item);
    if (count) *count = 0;
    return run([&] {
        const k_ser_limits &L = limitsOf(limits);
        json doc = parseStrict(data, len, L, L.max_depth);
        if (!doc.is_object() || doc.size() != 1 || !doc.contains("keys") || !doc.at("keys").is_array())
            fail(K_SER_INVALID);
        const json &keys = doc.at("keys");
        if (keys.size() > L.max_entries) fail(K_SER_LIMIT);
        for (const auto &k : keys) ktyOf(k);
        if (count) *count = keys.size();
        if (index >= keys.size()) fail(K_SER_INVALID);
        if (item) {
            SecStr t(len + 16); // canonical text is never longer than the input
            keys[index].dumpTo(t.s);
            emitText(item, t.s);
        }
    }, item, count);
}

static void exportOct(const unsigned char *key, size_t key_len, const char *kid, k_ser_buffer *out);

int k_jwks_import(const unsigned char *data, size_t len, const k_ser_limits *limits,
                  k_jwks_entry **entries, size_t *count) {
    if (entries) *entries = nullptr;
    if (count) *count = 0;
    k_jwks_entry *arr = nullptr;
    size_t n = 0;
    int rc = run([&] {
        const k_ser_limits &L = limitsOf(limits);
        if (!entries || !count) fail(K_SER_INVALID);
        json doc = parseStrict(data, len, L, L.max_depth);
        if (!doc.is_object() || doc.size() != 1 || !doc.contains("keys") || !doc.at("keys").is_array())
            fail(K_SER_INVALID);
        const json &keys = doc.at("keys");
        if (keys.size() > L.max_entries) fail(K_SER_LIMIT);
        if (keys.size() == 0) return;
        arr = static_cast<k_jwks_entry *>(OPENSSL_zalloc(keys.size() * sizeof(k_jwks_entry)));
        if (!arr) fail(K_SER_NOMEM);
        n = keys.size();
        for (size_t i = 0; i < n; ++i) {
            const json &kj = keys[i];
            int kty = ktyOf(kj);
            arr[i].kty = kty;
            if (kty == K_JWK_KTY_OCT) {
                checkCommon(kj, {"k"});
                Sec k = bytesMember(kj, "k", 0, L.max_secret);
                emitSec(&arr[i].oct, k);
            } else {
                PkeyPtr pk;
                bool priv = false;
                importKeyDoc(kj, L, pk, priv);
                arr[i].key = pk.release();
                arr[i].has_private = priv ? 1 : 0;
            }
            if (kj.contains("kid")) emitText(&arr[i].kid, strMember(kj, "kid"));
        }
    });
    if (rc != K_SER_OK) {
        k_jwks_entries_free(arr, n);
        return rc;
    }
    *entries = arr;
    *count = n;
    return K_SER_OK;
}

void k_jwks_entries_free(k_jwks_entry *entries, size_t count) {
    if (!entries) return;
    for (size_t i = 0; i < count; ++i) {
        EVP_PKEY_free(entries[i].key);
        k_ser_buffer_free(&entries[i].oct);
        k_ser_buffer_free(&entries[i].kid);
    }
    OPENSSL_free(entries);
}

int k_jwks_export(const k_jwks_entry *entries, size_t count, int include_private,
                  const k_ser_limits *limits, k_ser_buffer *out) {
    zero(out);
    return run([&] {
        const k_ser_limits &L = limitsOf(limits);
        if (!out || (count && !entries)) fail(K_SER_INVALID);
        if (count > L.max_entries) fail(K_SER_LIMIT);
        struct Items {
            std::vector<k_ser_buffer> v;
            ~Items() {
                for (auto &b : v) k_ser_buffer_free(&b);
            }
        } items;
        items.v.reserve(count);
        size_t total = 0;
        for (size_t i = 0; i < count; ++i) {
            const k_jwks_entry &e = entries[i];
            const char *kid = e.kid.size ? reinterpret_cast<const char *>(e.kid.data) : nullptr;
            items.v.push_back(k_ser_buffer{nullptr, 0});
            if (e.key) exportPkey(e.key, include_private != 0, kid, &items.v.back());
            else if (e.oct.size) exportOct(e.oct.data, e.oct.size, kid, &items.v.back());
            else fail(K_SER_INVALID);
            total += items.v.back().size;
            if (total > L.max_input) fail(K_SER_LIMIT);
        }
        SecStr s(total + count + 16);
        s.s += "{\"keys\":[";
        for (size_t i = 0; i < count; ++i) {
            if (i) s.s.push_back(',');
            s.s.append(reinterpret_cast<const char *>(items.v[i].data), items.v[i].size);
        }
        s.s += "]}";
        emitText(out, s.s);
    }, out);
}

namespace {

bool inKinds(const std::string &k, std::initializer_list<const char *> l) {
    for (const char *x : l)
        if (k == x) return true;
    return false;
}

void checkKind(const char *kind, std::initializer_list<const char *> kinds) {
    if (!kind || !inKinds(kind, kinds)) fail(K_SER_INVALID);
}

json parseParams(const char *text, const k_ser_limits &L) {
    if (!text) return json::object();
    json p = parseStrict(reinterpret_cast<const unsigned char *>(text), std::strlen(text), L,
                         L.max_depth);
    if (!p.is_object()) fail(K_SER_INVALID);
    return p;
}

bool hasSecretKey(const json &j) {
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (inList(it.key().c_str(), {"material", "key", "password", "secret", "k"}) ||
                hasSecretKey(it.value()))
                return true;
        }
    } else if (j.is_array()) {
        for (const auto &e : j)
            if (hasSecretKey(e)) return true;
    }
    return false;
}

void checkRecordHeader(const json &o, const char *format, std::initializer_list<const char *> kinds,
                       std::initializer_list<const char *> members) {
    if (!o.is_object()) fail(K_SER_INVALID);
    for (auto it = o.begin(); it != o.end(); ++it)
        if (!inList(it.key().c_str(), members)) fail(K_SER_INVALID);
    for (const char *m : members)
        if (!o.contains(m)) fail(K_SER_INVALID);
    if (strMember(o, "format") != format) fail(K_SER_INVALID);
    const json &v = o.at("version");
    if (!v.is_number_unsigned()) fail(K_SER_INVALID);
    if (v.get<uint64_t>() != 1) fail(K_SER_UNSUPPORTED);
    if (!inKinds(strMember(o, "kind"), kinds)) fail(K_SER_UNSUPPORTED);
    if (!o.at("parameters").is_object()) fail(K_SER_INVALID);
}

} // namespace

int k_secret_record_encode(const char *kind, const char *parameters_json,
                           const unsigned char *material, size_t material_len,
                           const k_ser_limits *limits, k_ser_buffer *out) {
    zero(out);
    return run([&] {
        const k_ser_limits &L = limitsOf(limits);
        if (!out || !material) fail(K_SER_INVALID);
        checkKind(kind, {"symmetric-key", "hmac-key", "hkdf-prk"});
        if (material_len == 0) fail(K_SER_INVALID);
        if (material_len > L.max_secret) fail(K_SER_LIMIT);
        json params = parseParams(parameters_json, L);
        JsonOut j(material_len * 2 + 512);
        j.str("format", "k.crypto.secret");
        j.name("version");
        j.out.s += "1";
        j.str("kind", kind);
        j.name("parameters");
        j.out.s += params.dump();
        j.bytes("material", material, material_len);
        const std::string &s = j.finish();
        if (s.size() > L.max_input) fail(K_SER_LIMIT);
        emitText(out, s);
    }, out);
}

int k_secret_record_decode(const unsigned char *data, size_t len, const k_ser_limits *limits,
                           k_ser_buffer *kind, k_ser_buffer *parameters_json,
                           k_ser_buffer *material) {
    zero(kind);
    zero(parameters_json);
    zero(material);
    return run([&] {
        const k_ser_limits &L = limitsOf(limits);
        json doc = parseStrict(data, len, L, L.max_depth);
        checkRecordHeader(doc, "k.crypto.secret", {"symmetric-key", "hmac-key", "hkdf-prk"},
                          {"format", "version", "kind", "parameters", "material"});
        Sec m = bytesMember(doc, "material", 0, L.max_secret);
        emitText(kind, strMember(doc, "kind"));
        emitText(parameters_json, doc.at("parameters").dump());
        emitSec(material, m);
    }, kind, parameters_json, material);
}

int k_config_record_encode(const char *kind, const char *parameters_json,
                           const k_ser_limits *limits, k_ser_buffer *out) {
    zero(out);
    return run([&] {
        const k_ser_limits &L = limitsOf(limits);
        if (!out) fail(K_SER_INVALID);
        checkKind(kind, {"hkdf", "password-kdf", "symmetric-cipher"});
        json params = parseParams(parameters_json, L);
        if (hasSecretKey(params)) fail(K_SER_INVALID);
        JsonOut j(512);
        j.str("format", "k.crypto.configuration");
        j.name("version");
        j.out.s += "1";
        j.str("kind", kind);
        j.name("parameters");
        j.out.s += params.dump();
        const std::string &s = j.finish();
        if (s.size() > L.max_input) fail(K_SER_LIMIT);
        emitText(out, s);
    }, out);
}

int k_config_record_decode(const unsigned char *data, size_t len, const k_ser_limits *limits,
                           k_ser_buffer *kind, k_ser_buffer *parameters_json) {
    zero(kind);
    zero(parameters_json);
    return run([&] {
        const k_ser_limits &L = limitsOf(limits);
        json doc = parseStrict(data, len, L, L.max_depth);
        checkRecordHeader(doc, "k.crypto.configuration", {"hkdf", "password-kdf", "symmetric-cipher"},
                          {"format", "version", "kind", "parameters"});
        if (hasSecretKey(doc.at("parameters"))) fail(K_SER_INVALID);
        emitText(kind, strMember(doc, "kind"));
        emitText(parameters_json, doc.at("parameters").dump());
    }, kind, parameters_json);
}

int k_aes_kw_wrap(const k_ser_limits *limits, const unsigned char *kek, size_t kek_len,
                  const unsigned char *in, size_t in_len, int padded, k_ser_buffer *out) {
    zero(out);
    return run([&] {
        if (!out) fail(K_SER_INVALID);
        Sec r = kwWrap(limitsOf(limits), kek, kek_len, in, in_len, padded != 0);
        emitSec(out, r);
    }, out);
}

int k_aes_kw_unwrap(const k_ser_limits *limits, const unsigned char *kek, size_t kek_len,
                    const unsigned char *in, size_t in_len, int padded, k_ser_buffer *out) {
    zero(out);
    return run([&] {
        if (!out) fail(K_SER_INVALID);
        Sec r = kwUnwrap(limitsOf(limits), kek, kek_len, in, in_len, padded != 0);
        emitSec(out, r);
    }, out);
}

int k_jwe_encrypt(const k_jwe_encrypt_params *p, const unsigned char *key, size_t key_len,
                  const unsigned char *pt, size_t pt_len, const k_ser_limits *limits,
                  k_ser_buffer *out) {
    zero(out);
    return run([&] {
        const k_ser_limits &L = limitsOf(limits);
        if (!p || !out || !key || (pt_len && !pt)) fail(K_SER_INVALID);
        if (pt_len > L.max_plaintext) fail(K_SER_LIMIT);
        const char *alg = algName(p->alg);
        if (p->kid) checkText(p->kid, 256);
        if (p->cty) checkText(p->cty, 256);
        if (p->typ) checkText(p->typ, 256);
        if (p->iv && p->iv_len != 12) fail(K_SER_INVALID);
        if (p->cek && p->cek_len != 32) fail(K_SER_INVALID);

        Sec cek(32), ek, p2s;
        uint32_t p2c = 0;
        if (p->alg == K_JWE_ALG_DIR) {
            if (key_len != 32 || p->cek) fail(K_SER_INVALID);
            std::memcpy(cek.data(), key, 32);
        } else {
            if (p->cek) std::memcpy(cek.data(), p->cek, 32);
            else randomBytes(cek.data(), 32);
            if (p->alg == K_JWE_ALG_A256KW) {
                if (key_len != 32) fail(K_SER_INVALID);
                ek = kwWrap(L, key, 32, cek.data(), 32, false);
            } else {
                p2c = p->p2c;
                if (p2c < L.min_p2c || p2c > L.max_p2c) fail(K_SER_LIMIT);
                if (key_len > L.max_password) fail(K_SER_LIMIT);
                if (p->p2s) {
                    if (p->p2s_len < L.min_p2s || p->p2s_len > L.max_p2s) fail(K_SER_LIMIT);
                    p2s = Sec(p->p2s_len);
                    std::memcpy(p2s.data(), p->p2s, p->p2s_len);
                } else {
                    p2s = Sec(L.min_p2s > 16 ? L.min_p2s : 16);
                    randomBytes(p2s.data(), p2s.size());
                }
                Sec kek = pbes2Kek(key, key_len, p2s, p2c);
                ek = kwWrap(L, kek.data(), 32, cek.data(), 32, false);
            }
        }
        unsigned char iv[12];
        if (p->iv) std::memcpy(iv, p->iv, 12);
        else if (RAND_bytes(iv, 12) != 1) fail(K_SER_OPERATION);

        std::string hdr = std::string("{\"alg\":\"") + alg + "\",\"enc\":\"A256GCM\"";
        if (p->alg == K_JWE_ALG_PBES2_HS512_A256KW) {
            hdr += ",\"p2c\":" + std::to_string(p2c) + ",\"p2s\":\"";
            b64enc(hdr, p2s.data(), p2s.size());
            hdr += "\"";
        }
        if (p->cty) {
            hdr += ",\"cty\":";
            appendEscaped(hdr, p->cty);
        }
        if (p->kid) {
            hdr += ",\"kid\":";
            appendEscaped(hdr, p->kid);
        }
        if (p->typ) {
            hdr += ",\"typ\":";
            appendEscaped(hdr, p->typ);
        }
        hdr += "}";
        std::string prot;
        b64enc(prot, reinterpret_cast<const unsigned char *>(hdr.data()), hdr.size());

        Sec ct;
        unsigned char tag[16];
        gcmSeal(cek.data(), iv, prot, pt, pt_len, ct, tag);

        std::string res;
        res.reserve(prot.size() + ct.size() * 2 + 256);
        if (p->flattened) {
            res += "{\"protected\":\"" + prot + "\"";
            if (ek.size()) {
                res += ",\"encrypted_key\":\"";
                b64enc(res, ek.data(), ek.size());
                res += "\"";
            }
            res += ",\"iv\":\"";
            b64enc(res, iv, 12);
            res += "\",\"ciphertext\":\"";
            b64enc(res, ct.data(), ct.size());
            res += "\",\"tag\":\"";
            b64enc(res, tag, 16);
            res += "\"}";
        } else {
            res += prot + '.';
            b64enc(res, ek.data(), ek.size());
            res += '.';
            b64enc(res, iv, 12);
            res += '.';
            b64enc(res, ct.data(), ct.size());
            res += '.';
            b64enc(res, tag, 16);
        }
        if (res.size() > L.max_input) fail(K_SER_LIMIT);
        emitText(out, res);
    }, out);
}

void k_jwe_info_free(k_jwe_info *i) {
    if (!i) return;
    k_ser_buffer_free(&i->kid);
    k_ser_buffer_free(&i->cty);
    k_ser_buffer_free(&i->typ);
    std::memset(i, 0, sizeof *i);
}

int k_jwe_inspect(const unsigned char *data, size_t len, const k_ser_limits *limits,
                  k_jwe_info *info) {
    if (info) std::memset(info, 0, sizeof *info);
    return run([&] {
        if (!info) fail(K_SER_INVALID);
        Jwe j = parseJwe(data, len, limitsOf(limits));
        fillInfo(j, info);
    }, info);
}

int k_jwe_decrypt(const unsigned char *data, size_t len, const k_ser_limits *limits,
                  int expected_alg, const unsigned char *key, size_t key_len,
                  k_ser_buffer *plaintext, k_jwe_info *info) {
    zero(plaintext);
    if (info) std::memset(info, 0, sizeof *info);
    return run([&] {
        const k_ser_limits &L = limitsOf(limits);
        if (!plaintext || !key) fail(K_SER_INVALID);
        Jwe j = parseJwe(data, len, L);
        if (expected_alg != 0 && expected_alg != j.alg) fail(K_SER_UNSUPPORTED);
        Sec cek;
        if (j.alg == K_JWE_ALG_DIR) {
            if (key_len != 32) fail(K_SER_INVALID);
            cek = Sec(32);
            std::memcpy(cek.data(), key, 32);
        } else if (j.alg == K_JWE_ALG_A256KW) {
            if (key_len != 32) fail(K_SER_INVALID);
            cek = kwUnwrap(L, key, 32, j.ek.data(), j.ek.size(), false);
        } else {
            if (key_len > L.max_password) fail(K_SER_LIMIT);
            Sec kek = pbes2Kek(key, key_len, j.p2s, j.p2c);
            cek = kwUnwrap(L, kek.data(), 32, j.ek.data(), j.ek.size(), false);
        }
        if (cek.size() != 32) fail(K_SER_AUTH);
        Sec pt = gcmOpen(cek.data(), j.iv, j.prot, j.ct, j.tag);
        fillInfo(j, info);
        try {
            emitSec(plaintext, pt);
        } catch (...) {
            k_jwe_info_free(info);
            throw;
        }
    }, plaintext, info);
}

} // extern "C"
