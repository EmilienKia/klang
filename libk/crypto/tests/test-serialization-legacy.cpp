/*
 * Native tests for traditional PEM key encryption (compatibility) and empty passwords
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */

#include <catch2/catch_all.hpp>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstring>
#include <memory>
#include <string>

#include "../src/serialization_ffi.h"

namespace {

struct PkeyDel { void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); } };
using Pkey = std::unique_ptr<EVP_PKEY, PkeyDel>;

const unsigned char* u(const std::string& s) { return reinterpret_cast<const unsigned char*>(s.data()); }

Pkey generate(const char* type, const char* curve = nullptr) {
    EVP_PKEY* key = nullptr;
    if (curve) key = EVP_PKEY_Q_keygen(nullptr, nullptr, type, curve);
    else key = EVP_PKEY_Q_keygen(nullptr, nullptr, type, (size_t)2048);
    REQUIRE(key);
    return Pkey(key);
}

// Traditional encrypted PEM written by OpenSSL itself.
std::string openssl_legacy_pem(EVP_PKEY* key, const EVP_CIPHER* cipher, const std::string& password) {
    BIO* bio = BIO_new(BIO_s_mem());
    REQUIRE(PEM_write_bio_PrivateKey_traditional(bio, key, cipher,
                reinterpret_cast<const unsigned char*>(password.data()),
                static_cast<int>(password.size()), nullptr, nullptr) == 1);
    char* data = nullptr;
    long n = BIO_get_mem_data(bio, &data);
    std::string out(data, static_cast<size_t>(n));
    BIO_free(bio);
    return out;
}

EVP_PKEY* legacy_load(const std::string& pem, const std::string& password, bool has, int* status,
                      int kind = KS_KIND_ANY) {
    return __k_ser_legacy_load_private(u(pem), pem.size(), kind, has ? u(password) : nullptr,
                                       password.size(), has ? 1 : 0, nullptr, status);
}

std::string legacy_export(EVP_PKEY* key, int cipher, const std::string& password,
                          const unsigned char* iv, int* status) {
    ks_buf* out = __k_ser_legacy_export_private(key, cipher, u(password), password.size(), iv,
                                                nullptr, status);
    std::string text;
    if (out) {
        text.assign(reinterpret_cast<char*>(out->data), out->len);
        __k_ser_buf_release(out);
    }
    return text;
}

bool same_key(EVP_PKEY* a, EVP_PKEY* b) { return EVP_PKEY_eq(a, b) == 1; }

}  // namespace

TEST_CASE("Generic loaders keep rejecting traditional encrypted PEM", "[serialization][legacy][native]") {
    Pkey key = generate("RSA");
    std::string pem = openssl_legacy_pem(key.get(), EVP_aes_128_cbc(), "pw");
    REQUIRE(pem.find("Proc-Type: 4,ENCRYPTED") != std::string::npos);
    int status = 0;
    Pkey loaded(__k_ser_load_private(u(pem), pem.size(), KS_ENC_AUTO, KS_FMT_AUTO, KS_KIND_ANY,
                                     reinterpret_cast<const unsigned char*>(""), u("pw"), 2, nullptr,
                                     &status));
    CHECK(status == KS_UNSUPPORTED);
    CHECK_FALSE(loaded);
}

TEST_CASE("Legacy loader reads OpenSSL RSA and EC traditional PEM with each AES size",
          "[serialization][legacy][native]") {
    struct Case { const EVP_CIPHER* cipher; } cases[] = {
        {EVP_aes_128_cbc()}, {EVP_aes_192_cbc()}, {EVP_aes_256_cbc()}};
    Pkey rsa = generate("RSA");
    Pkey ec = generate("EC", "P-256");
    for (auto& c : cases) {
        for (EVP_PKEY* key : {rsa.get(), ec.get()}) {
            std::string pem = openssl_legacy_pem(key, c.cipher, "secret");
            unsigned long info[KS_INFO_COUNT] = {0};
            REQUIRE(__k_ser_legacy_inspect(u(pem), pem.size(), nullptr, info) == KS_OK);
            CHECK(info[KS_INFO_ENCRYPTED] == 1);
            CHECK(info[KS_INFO_ROLE] == KS_ROLE_PRIVATE);
            int status = 0;
            Pkey loaded(legacy_load(pem, "secret", true, &status));
            REQUIRE(status == KS_OK);
            CHECK(same_key(loaded.get(), key));
        }
    }
}

TEST_CASE("Legacy export is readable by OpenSSL and deterministic for a fixed IV",
          "[serialization][legacy][native]") {
    Pkey rsa = generate("RSA");
    Pkey ec = generate("EC", "secp256k1");
    const unsigned char iv[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    for (EVP_PKEY* key : {rsa.get(), ec.get()}) {
        int status = 0;
        std::string pem = legacy_export(key, KS_CIPHER_AES256_CBC, "pw", iv, &status);
        REQUIRE(status == KS_OK);
        CHECK(pem.find("DEK-Info: AES-256-CBC,0102030405060708090A0B0C0D0E0F10") != std::string::npos);
        BIO* bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
        Pkey viaOpenSsl(PEM_read_bio_PrivateKey(bio, nullptr, nullptr, const_cast<char*>("pw")));
        BIO_free(bio);
        REQUIRE(viaOpenSsl);
        CHECK(same_key(viaOpenSsl.get(), key));
        CHECK(legacy_export(key, KS_CIPHER_AES256_CBC, "pw", iv, &status) == pem);
        CHECK(legacy_export(key, KS_CIPHER_AES256_CBC, "pw", nullptr, &status) != pem);
    }
}

TEST_CASE("Legacy empty password is a valid value distinct from absent", "[serialization][legacy][native]") {
    Pkey rsa = generate("RSA");
    int status = 0;
    std::string pem = legacy_export(rsa.get(), KS_CIPHER_AES128_CBC, "", nullptr, &status);
    REQUIRE(status == KS_OK);
    Pkey absent(legacy_load(pem, "", false, &status));
    CHECK(status == KS_NEEDS_SECRET);
    CHECK_FALSE(absent);
    Pkey empty(legacy_load(pem, "", true, &status));
    CHECK(status == KS_OK);
    REQUIRE(empty);
    CHECK(same_key(empty.get(), rsa.get()));
    Pkey wrong(legacy_load(pem, "x", true, &status));
    CHECK(status == KS_AUTH);
}

TEST_CASE("Standard PBES2 entry point distinguishes an empty password from an absent one",
          "[serialization][native]") {
    Pkey key = generate("EC", "P-256");
    unsigned long params[7] = {KS_KDF_PBKDF2, KS_PRF_SHA256, KS_CIPHER_AES256_CBC, 2000, 0, 0, 16};
    int status = 0;
    ks_buf* out = __k_ser_export_private(key.get(), KS_ENC_PEM, KS_FMT_PKCS8, KS_PROT_PBES2, params,
                                         nullptr, 0, nullptr, nullptr, nullptr, &status);
    REQUIRE(status == KS_OK);
    std::string pem(reinterpret_cast<char*>(out->data), out->len);
    __k_ser_buf_release(out);
    const unsigned char* curve = reinterpret_cast<const unsigned char*>("");
    static const unsigned char none = 0;
    Pkey absent(__k_ser_load_private_ex(u(pem), pem.size(), KS_ENC_AUTO, KS_FMT_AUTO, KS_KIND_ANY,
                                        curve, nullptr, 0, 0, nullptr, &status));
    CHECK(status == KS_NEEDS_SECRET);
    Pkey empty(__k_ser_load_private_ex(u(pem), pem.size(), KS_ENC_AUTO, KS_FMT_AUTO, KS_KIND_ANY,
                                       curve, nullptr, 0, 1, nullptr, &status));
    CHECK(status == KS_OK);
    Pkey emptyPtr(__k_ser_load_private_ex(u(pem), pem.size(), KS_ENC_AUTO, KS_FMT_AUTO, KS_KIND_ANY,
                                          curve, &none, 0, 1, nullptr, &status));
    CHECK(status == KS_OK);
    CHECK(empty);
    CHECK(emptyPtr);
}

TEST_CASE("Legacy parser is strict about headers and framing", "[serialization][legacy][native]") {
    Pkey rsa = generate("RSA");
    std::string pem = openssl_legacy_pem(rsa.get(), EVP_aes_128_cbc(), "pw");
    int status = 0;

    auto mutate = [&](const std::string& from, const std::string& to) {
        std::string m = pem;
        auto pos = m.find(from);
        REQUIRE(pos != std::string::npos);
        m.replace(pos, from.size(), to);
        return m;
    };
    Pkey a(legacy_load(mutate("DEK-Info: AES-128-CBC", "DEK-Info: DES-EDE3-CBC"), "pw", true, &status));
    CHECK(status == KS_UNSUPPORTED);
    Pkey b(legacy_load(mutate("Proc-Type: 4,ENCRYPTED", "Proc-Type: 4,MIC-ONLY"), "pw", true, &status));
    CHECK(status == KS_MALFORMED);
    Pkey c(legacy_load(mutate("CBC,", "CBC,ZZ"), "pw", true, &status));
    CHECK(status == KS_MALFORMED);
    Pkey d(legacy_load(mutate("\n\n", "\n"), "pw", true, &status));
    CHECK(status == KS_MALFORMED);
    Pkey e(legacy_load(pem + "trailing", "pw", true, &status));
    CHECK(status == KS_MALFORMED);

    // PKCS#8 labels cannot be traditionally encrypted.
    Pkey f(legacy_load(mutate("RSA PRIVATE KEY", "PRIVATE KEY"), "pw", true, &status));
    CHECK(status == KS_UNSUPPORTED);

    unsigned long limits[KS_LIM_COUNT] = {0};
    limits[KS_LIM_MAX_PASSWORD] = 1;
    Pkey g(__k_ser_legacy_load_private(u(pem), pem.size(), KS_KIND_ANY, u("pw"), 2, 1, limits, &status));
    CHECK(status == KS_LIMIT);
    Pkey h(legacy_load(pem, "pw", true, &status, KS_KIND_EC));
    CHECK(status == KS_MISMATCH);
}

TEST_CASE("Legacy export rejects non-RSA/EC families and invalid ciphers", "[serialization][legacy][native]") {
    EVP_PKEY* ed = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
    REQUIRE(ed);
    Pkey edKey(ed);
    int status = 0;
    legacy_export(ed, KS_CIPHER_AES128_CBC, "pw", nullptr, &status);
    CHECK(status == KS_UNSUPPORTED);
    Pkey rsa = generate("RSA");
    legacy_export(rsa.get(), 99, "pw", nullptr, &status);
    CHECK(status == KS_INVALID);
    CHECK(__k_ser_legacy_check_export(rsa.get(), KS_CIPHER_AES128_CBC, nullptr) == KS_OK);
}
