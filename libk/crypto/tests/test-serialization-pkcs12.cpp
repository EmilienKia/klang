/*
 * K Language native PKCS#12 archive codec tests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <catch2/catch_all.hpp>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pkcs12.h>
#include <openssl/x509.h>

#include "../src/serialization_pkcs12.h"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<unsigned char>;
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using Archive = std::unique_ptr<ks_p12_archive, decltype(&ks_p12_archive_free)>;

constexpr unsigned long fastIterations = 1000;

Key makeKey(const char *kind) {
    if (std::strcmp(kind, "P-256") == 0) return Key(EVP_EC_gen("P-256"), EVP_PKEY_free);
    return Key(EVP_PKEY_Q_keygen(nullptr, nullptr, kind), EVP_PKEY_free);
}

ks_p12_secret secret(const std::string &s) {
    return ks_p12_secret{reinterpret_cast<const unsigned char *>(s.data()), s.size(), 1};
}

const ks_p12_secret absent{nullptr, 0, 0};

Bytes exportKeys(const std::vector<ks_p12_entry> &entries, const std::string &encPw,
                 const std::string &macPw, int *status = nullptr) {
    ks_p12_export_params params{fastIterations, fastIterations};
    ks_p12_secret e = secret(encPw), m = secret(macPw);
    ks_p12_bytes out{};
    int rc = ks_p12_export(entries.data(), entries.size(), &params, &e, &m, nullptr, &out);
    if (status) *status = rc;
    Bytes bytes;
    if (rc == KS_OK) bytes.assign(out.data, out.data + out.len);
    ks_p12_bytes_free(&out);
    return bytes;
}

int loadArchive(const Bytes &data, const ks_p12_secret &enc, const ks_p12_secret &mac, Archive &out,
                const unsigned long *limits = nullptr) {
    ks_p12_archive *a = nullptr;
    int rc = ks_p12_load(data.data(), data.size(), &enc, &mac, limits, &a);
    out.reset(a);
    return rc;
}

unsigned long cpuLimit(unsigned long cpu, unsigned long flags = 0) {
    return cpu | flags; // helper kept trivial for readability at call sites
}

} // namespace

TEST_CASE("pkcs12 round trips multiple keys with attributes and distinct passwords", "[crypto][pkcs12]") {
    Key ec = makeKey("P-256"), ed = makeKey("ED25519"), x = makeKey("X25519");
    REQUIRE(ec);
    REQUIRE(ed);
    REQUIRE(x);
    const unsigned char id1[] = {1, 2, 3, 4};
    const unsigned char id2[] = {0, 255};
    std::vector<ks_p12_entry> entries = {
        {ec.get(), "cl\xC3\xA9 principale", id1, sizeof(id1)},
        {ed.get(), "signing", id2, sizeof(id2)},
        {x.get(), nullptr, nullptr, 0},
    };
    const std::string encPw = "p\xC3\xA4ssw\xC3\xB6rd", macPw = "integrity";
    int status = 0;
    Bytes pfx = exportKeys(entries, encPw, macPw, &status);
    REQUIRE(status == KS_OK);

    SECTION("inspect reports the standard algorithms without any secret") {
        unsigned long limits[KS_LIM_COUNT] = {};
        ks_p12_info info;
        REQUIRE(ks_p12_inspect(pfx.data(), pfx.size(), limits, &info) == KS_OK);
        CHECK(info.mac_present);
        CHECK(info.mac_digest == KS_PRF_SHA256);
        CHECK(info.mac_iterations == fastIterations);
        CHECK(info.needs_mac_secret);
        CHECK(info.needs_encryption_secret);
        CHECK(info.shrouded_key_count == 3);
        CHECK(info.kdf == KS_KDF_PBKDF2);
        CHECK(info.prf == KS_PRF_SHA256);
        CHECK(info.cipher == KS_CIPHER_AES256_CBC);
        CHECK(info.max_iterations == fastIterations);
    }

    SECTION("load restores keys, order and attributes") {
        Archive a(nullptr, ks_p12_archive_free);
        REQUIRE(loadArchive(pfx, secret(encPw), secret(macPw), a) == KS_OK);
        REQUIRE(ks_p12_archive_count(a.get()) == 3);
        const Key *originals[] = {&ec, &ed, &x};
        for (size_t i = 0; i < 3; i++) {
            Key k(ks_p12_archive_key(a.get(), i), EVP_PKEY_free);
            REQUIRE(k);
            CHECK(EVP_PKEY_eq(k.get(), originals[i]->get()) == 1);
        }
        CHECK(std::string(ks_p12_archive_friendly_name(a.get(), 0)) == "cl\xC3\xA9 principale");
        CHECK(std::string(ks_p12_archive_friendly_name(a.get(), 1)) == "signing");
        CHECK(ks_p12_archive_friendly_name(a.get(), 2) == nullptr);
        size_t n = 0;
        const unsigned char *id = ks_p12_archive_local_id(a.get(), 0, &n);
        REQUIRE(id);
        CHECK(Bytes(id, id + n) == Bytes(id1, id1 + sizeof(id1)));
        id = ks_p12_archive_local_id(a.get(), 1, &n);
        CHECK(Bytes(id, id + n) == Bytes(id2, id2 + sizeof(id2)));
        CHECK(ks_p12_archive_local_id(a.get(), 2, &n) == nullptr);
        CHECK(ks_p12_archive_key(a.get(), 3) == nullptr);
    }

    SECTION("wrong, swapped or missing credentials are refused") {
        Archive a(nullptr, ks_p12_archive_free);
        CHECK(loadArchive(pfx, secret("wrong"), secret(macPw), a) == KS_AUTH);
        CHECK(!a);
        CHECK(loadArchive(pfx, secret(encPw), secret("wrong"), a) == KS_AUTH);
        CHECK(loadArchive(pfx, secret(macPw), secret(encPw), a) == KS_AUTH);
        CHECK(loadArchive(pfx, secret(encPw), absent, a) == KS_NEEDS_SECRET);
        CHECK(loadArchive(pfx, absent, secret(macPw), a) == KS_NEEDS_SECRET);
        CHECK(!a);
    }

    SECTION("MAC is verified before the encryption credential matters") {
        Archive a(nullptr, ks_p12_archive_free);
        // Wrong MAC password and missing encryption password: the MAC decides.
        CHECK(loadArchive(pfx, absent, secret("wrong"), a) == KS_AUTH);
    }

    SECTION("credentials must be strict UTF-8 without NUL") {
        Archive a(nullptr, ks_p12_archive_free);
        CHECK(loadArchive(pfx, secret(std::string("a\0b", 3)), secret(macPw), a) == KS_INVALID);
        CHECK(loadArchive(pfx, secret(encPw), secret("\xC0\xAF"), a) == KS_INVALID);
        CHECK(loadArchive(pfx, secret("\xED\xA0\x80"), secret(macPw), a) == KS_INVALID);
        int rc = 0;
        exportKeys(entries, std::string("x\0y", 3), macPw, &rc);
        CHECK(rc == KS_INVALID);
    }

    SECTION("tampering, truncation and trailing bytes are never accepted") {
        Archive a(nullptr, ks_p12_archive_free);
        Bytes tampered = pfx;
        tampered[tampered.size() / 2] ^= 0x40;
        CHECK(loadArchive(tampered, secret(encPw), secret(macPw), a) != KS_OK);
        Bytes truncated(pfx.begin(), pfx.end() - 5);
        CHECK(loadArchive(truncated, secret(encPw), secret(macPw), a) == KS_MALFORMED);
        Bytes trailing = pfx;
        trailing.push_back(0);
        CHECK(loadArchive(trailing, secret(encPw), secret(macPw), a) == KS_MALFORMED);
        CHECK(!a);
    }

    SECTION("an independent OpenSSL reader accepts a same-password export") {
        Bytes shared = exportKeys({entries[0]}, "same", "same", &status);
        REQUIRE(status == KS_OK);
        const unsigned char *p = shared.data();
        std::unique_ptr<PKCS12, decltype(&PKCS12_free)> p12(d2i_PKCS12(nullptr, &p, (long)shared.size()),
                                                            PKCS12_free);
        REQUIRE(p12);
        EVP_PKEY *pk = nullptr;
        REQUIRE(PKCS12_parse(p12.get(), "same", &pk, nullptr, nullptr) == 1);
        Key parsed(pk, EVP_PKEY_free);
        CHECK(EVP_PKEY_eq(parsed.get(), ec.get()) == 1);
    }
}

TEST_CASE("pkcs12 supports empty credentials", "[crypto][pkcs12]") {
    Key k = makeKey("ED25519");
    std::vector<ks_p12_entry> entries = {{k.get(), nullptr, nullptr, 0}};
    int status = 0;
    Bytes pfx = exportKeys(entries, "", "", &status);
    REQUIRE(status == KS_OK);
    Archive a(nullptr, ks_p12_archive_free);
    REQUIRE(loadArchive(pfx, secret(""), secret(""), a) == KS_OK);
    CHECK(ks_p12_archive_count(a.get()) == 1);
}

TEST_CASE("pkcs12 hostile costs are refused before any secret is used", "[crypto][pkcs12]") {
    Key k = makeKey("P-256");
    std::vector<ks_p12_entry> entries = {{k.get(), nullptr, nullptr, 0}};
    int status = 0;
    Bytes pfx = exportKeys(entries, "e", "m", &status);
    REQUIRE(status == KS_OK);

    unsigned long limits[KS_LIM_COUNT] = {};
    limits[KS_LIM_MAX_CPU] = fastIterations - 1;
    ks_p12_info info;
    CHECK(ks_p12_inspect(pfx.data(), pfx.size(), limits, &info) == KS_LIMIT);
    Archive a(nullptr, ks_p12_archive_free);
    CHECK(loadArchive(pfx, absent, absent, a, limits) == KS_LIMIT);

    // MAC alone fits, MAC + payload does not.
    limits[KS_LIM_MAX_CPU] = fastIterations + fastIterations / 2;
    CHECK(ks_p12_inspect(pfx.data(), pfx.size(), limits, &info) == KS_LIMIT);

    limits[KS_LIM_MAX_CPU] = 0;
    limits[KS_LIM_MAX_INPUT] = pfx.size() - 1;
    CHECK(ks_p12_inspect(pfx.data(), pfx.size(), limits, &info) == KS_LIMIT);

    limits[KS_LIM_MAX_INPUT] = 0;
    limits[KS_LIM_MAX_MEMORY] = pfx.size() * 8 - 1;
    CHECK(ks_p12_inspect(pfx.data(), pfx.size(), limits, &info) == KS_LIMIT);

    limits[KS_LIM_MAX_MEMORY] = 0;
    limits[KS_LIM_MAX_DEPTH] = 2;
    CHECK(ks_p12_inspect(pfx.data(), pfx.size(), limits, &info) == KS_LIMIT);

    limits[KS_LIM_MAX_DEPTH] = 0;
    limits[KS_LIM_MAX_DECODED] = 8;
    CHECK(ks_p12_inspect(pfx.data(), pfx.size(), limits, &info) == KS_LIMIT);

    limits[KS_LIM_MAX_DECODED] = 0;
    CHECK(ks_p12_inspect(pfx.data(), pfx.size(), limits, &info) == KS_OK);

    SECTION("export refuses costs above the limit") {
        unsigned long lim[KS_LIM_COUNT] = {};
        lim[KS_LIM_MAX_CPU] = cpuLimit(10);
        ks_p12_export_params params{fastIterations, 1};
        ks_p12_secret e = secret("e"), m = secret("m");
        ks_p12_bytes out{};
        CHECK(ks_p12_export(entries.data(), 1, &params, &e, &m, lim, &out) == KS_LIMIT);
        CHECK(out.data == nullptr);
    }

    SECTION("entry count limit") {
        unsigned long lim[KS_LIM_COUNT] = {};
        lim[KS_LIM_MAX_ENTRIES] = 1;
        std::vector<ks_p12_entry> two = {entries[0], entries[0]};
        ks_p12_export_params params{fastIterations, fastIterations};
        ks_p12_secret e = secret("e"), m = secret("m");
        ks_p12_bytes out{};
        CHECK(ks_p12_export(two.data(), 2, &params, &e, &m, lim, &out) == KS_INVALID);
    }

    SECTION("garbage is malformed") {
        Bytes junk = {0x30, 0x80, 0x00, 0x00};
        CHECK(ks_p12_inspect(junk.data(), junk.size(), nullptr, &info) == KS_MALFORMED);
    }
}

TEST_CASE("pkcs12 rejects certificate bags rather than discarding them", "[crypto][pkcs12]") {
    Key k = makeKey("P-256");
    REQUIRE(k);
    std::unique_ptr<X509, decltype(&X509_free)> cert(X509_new(), X509_free);
    REQUIRE(cert);
    X509_set_version(cert.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1);
    X509_gmtime_adj(X509_getm_notBefore(cert.get()), 0);
    X509_gmtime_adj(X509_getm_notAfter(cert.get()), 3600);
    X509_set_pubkey(cert.get(), k.get());
    X509_NAME *name = X509_get_subject_name(cert.get());
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>("t"), -1, -1, 0);
    X509_set_issuer_name(cert.get(), name);
    REQUIRE(X509_sign(cert.get(), k.get(), EVP_sha256()) > 0);

    PKCS12 *raw = PKCS12_create("pw", "with cert", k.get(), cert.get(), nullptr, 0, 0, 0, 1000, 0);
    REQUIRE(raw);
    std::unique_ptr<PKCS12, decltype(&PKCS12_free)> p12(raw, PKCS12_free);
    unsigned char *der = nullptr;
    int len = i2d_PKCS12(p12.get(), &der);
    REQUIRE(len > 0);
    Bytes pfx(der, der + len);
    OPENSSL_free(der);

    Archive a(nullptr, ks_p12_archive_free);
    CHECK(loadArchive(pfx, secret("pw"), secret("pw"), a) == KS_UNSUPPORTED);
    CHECK(!a);
    CHECK(loadArchive(pfx, secret("bad"), secret("bad"), a) == KS_AUTH);
}

TEST_CASE("pkcs12 loads a key-only archive produced by OpenSSL", "[crypto][pkcs12]") {
    Key k = makeKey("P-256");
    REQUIRE(k);
    PKCS12 *raw = PKCS12_create("pw", "openssl key", k.get(), nullptr, nullptr, 0, 0, 0, 1000, 0);
    if (!raw) {
        ERR_clear_error();
        SKIP("OpenSSL cannot build a key-only PFX here");
    }
    std::unique_ptr<PKCS12, decltype(&PKCS12_free)> p12(raw, PKCS12_free);
    unsigned char *der = nullptr;
    int len = i2d_PKCS12(p12.get(), &der);
    REQUIRE(len > 0);
    Bytes pfx(der, der + len);
    OPENSSL_free(der);

    ks_p12_info info;
    int rc = ks_p12_inspect(pfx.data(), pfx.size(), nullptr, &info);
    if (rc == KS_UNSUPPORTED) {
        // Older default algorithms need the explicit legacy policy.
        unsigned long limits[KS_LIM_COUNT] = {};
        limits[KS_LIM_FLAGS] = KS_LIMF_LEGACY_PRF;
        Archive a(nullptr, ks_p12_archive_free);
        REQUIRE(loadArchive(pfx, secret("pw"), secret("pw"), a, limits) == KS_OK);
        CHECK(ks_p12_archive_count(a.get()) == 1);
        return;
    }
    REQUIRE(rc == KS_OK);
    Archive a(nullptr, ks_p12_archive_free);
    REQUIRE(loadArchive(pfx, secret("pw"), secret("pw"), a) == KS_OK);
    REQUIRE(ks_p12_archive_count(a.get()) == 1);
    Key loaded(ks_p12_archive_key(a.get(), 0), EVP_PKEY_free);
    CHECK(EVP_PKEY_eq(loaded.get(), k.get()) == 1);
    CHECK(std::string(ks_p12_archive_friendly_name(a.get(), 0)) == "openssl key");
}

TEST_CASE("pkcs12 preserves the caller error queue and masks decryption diagnostics", "[crypto][pkcs12]") {
    Key k = makeKey("ED25519");
    std::vector<ks_p12_entry> entries = {{k.get(), nullptr, nullptr, 0}};
    int status = 0;
    Bytes pfx = exportKeys(entries, "e", "m", &status);
    REQUIRE(status == KS_OK);

    ERR_clear_error();
    ERR_raise(ERR_LIB_USER, 42);
    Archive a(nullptr, ks_p12_archive_free);
    CHECK(loadArchive(pfx, secret("bad"), secret("m"), a) == KS_AUTH);
    CHECK(loadArchive(pfx, secret("e"), secret("bad"), a) == KS_AUTH);
    CHECK(loadArchive(pfx, secret("e"), secret("m"), a) == KS_OK);
    unsigned long first = ERR_get_error();
    CHECK(ERR_GET_REASON(first) == 42);
    CHECK(ERR_peek_error() == 0);
}

TEST_CASE("pkcs12 keeps a nearly full caller error queue when bag decryption fails", "[crypto][pkcs12]") {
    Key k = makeKey("ED25519");
    std::vector<ks_p12_entry> entries = {{k.get(), nullptr, nullptr, 0}};
    int status = 0;
    Bytes pfx = exportKeys(entries, "bag-pw", "mac-pw", &status);
    REQUIRE(status == KS_OK);

    // The MAC password is right, so the failure comes from the CBC decrypt of the bag
    // and queues provider errors on top of the caller's 15 entries plus its own mark.
    constexpr int callerErrors = 15;
    ERR_clear_error();
    for (int i = 1; i <= callerErrors; i++) ERR_raise(ERR_LIB_USER, i);
    ERR_set_mark();

    Archive a(nullptr, ks_p12_archive_free);
    CHECK(loadArchive(pfx, secret("wrong-bag-pw"), secret("mac-pw"), a) == KS_AUTH);
    CHECK(!a);

    // The caller's mark must still be reachable and everything above it discarded.
    CHECK(ERR_pop_to_mark() == 1);
    for (int i = 1; i <= callerErrors; i++) {
        unsigned long e = ERR_get_error();
        REQUIRE(e != 0);
        CHECK(ERR_GET_LIB(e) == ERR_LIB_USER);
        CHECK(ERR_GET_REASON(e) == i);
    }
    CHECK(ERR_peek_error() == 0);
}

TEST_CASE("pkcs12 export rejects public-only keys", "[crypto][pkcs12]") {
    Key k = makeKey("P-256");
    unsigned char *spki = nullptr;
    int n = i2d_PUBKEY(k.get(), &spki);
    REQUIRE(n > 0);
    const unsigned char *p = spki;
    Key pub(d2i_PUBKEY(nullptr, &p, n), EVP_PKEY_free);
    OPENSSL_free(spki);
    REQUIRE(pub);
    int status = 0;
    exportKeys({{pub.get(), nullptr, nullptr, 0}}, "e", "m", &status);
    CHECK(status == KS_MISMATCH);
}
