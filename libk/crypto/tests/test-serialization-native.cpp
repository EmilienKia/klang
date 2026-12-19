/*
 * Native tests for the key serialization bridge (PEM/DER, PBES2, limits)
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
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../src/serialization_ffi.h"

namespace {

struct PkeyDel { void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); } };
using Pkey = std::unique_ptr<EVP_PKEY, PkeyDel>;

struct Buf {
    ks_buf b{};
    Buf() { ks_buf_init(&b); }
    ~Buf() { ks_buf_free(&b); }
    std::string str() const { return std::string(reinterpret_cast<char*>(b.data), b.len); }
};

Pkey generate_ed25519() {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
    EVP_PKEY* key = nullptr;
    EVP_PKEY_keygen_init(ctx);
    EVP_PKEY_keygen(ctx, &key);
    EVP_PKEY_CTX_free(ctx);
    return Pkey(key);
}

const unsigned char* u(const std::string& s) { return reinterpret_cast<const unsigned char*>(s.data()); }

std::string encrypted_pem(EVP_PKEY* key, const std::string& password, unsigned long iterations,
                          const unsigned char* salt = nullptr, const unsigned char* iv = nullptr) {
    unsigned long params[7] = {KS_KDF_PBKDF2, KS_PRF_SHA256, KS_CIPHER_AES256_CBC, iterations, 0, 0, 16};
    int status = 0;
    ks_buf* out = __k_ser_export_private(key, KS_ENC_PEM, KS_FMT_PKCS8, KS_PROT_PBES2, params,
                                         u(password), password.size(), salt, iv, nullptr, &status);
    REQUIRE(status == KS_OK);
    std::string text(reinterpret_cast<char*>(out->data), out->len);
    __k_ser_buf_release(out);
    return text;
}

}  // namespace

TEST_CASE("PEM decoding is strict", "[serialization][native]") {
    Buf der;
    const unsigned char payload[] = {0x30, 0x03, 0x02, 0x01, 0x05};
    Buf pem;
    REQUIRE(ks_pem_encode("PRIVATE KEY", payload, sizeof(payload), &pem.b) == KS_OK);
    std::string text = pem.str();
    char label[64];

    CHECK(ks_pem_decode(u(text), text.size(), 1 << 20, label, sizeof(label), &der.b) == KS_OK);
    CHECK(std::string(label) == "PRIVATE KEY");

    std::string trailing = text + "junk";
    Buf d2;
    CHECK(ks_pem_decode(u(trailing), trailing.size(), 1 << 20, label, sizeof(label), &d2.b) == KS_MALFORMED);
    std::string noncanonical = text;
    noncanonical.replace(noncanonical.find("\n") + 1, 1, "!");
    Buf d3;
    CHECK(ks_pem_decode(u(noncanonical), noncanonical.size(), 1 << 20, label, sizeof(label), &d3.b) == KS_MALFORMED);
    std::string truncated = text.substr(0, text.size() - 10);
    Buf d4;
    CHECK(ks_pem_decode(u(truncated), truncated.size(), 1 << 20, label, sizeof(label), &d4.b) == KS_MALFORMED);
    Buf d5;
    CHECK(ks_pem_decode(u(text), text.size(), 2, label, sizeof(label), &d5.b) != KS_OK);
}

TEST_CASE("DER validation rejects indefinite lengths and excess depth", "[serialization][native]") {
    const unsigned char good[] = {0x30, 0x03, 0x02, 0x01, 0x05};
    const unsigned char indefinite[] = {0x30, 0x80, 0x02, 0x01, 0x05, 0x00, 0x00};
    const unsigned char trailing[] = {0x30, 0x03, 0x02, 0x01, 0x05, 0x00};
    const unsigned char nested[] = {0x30, 0x07, 0x30, 0x05, 0x30, 0x03, 0x02, 0x01, 0x05};
    CHECK(ks_der_check(good, sizeof(good), 16) == KS_OK);
    CHECK(ks_der_check(indefinite, sizeof(indefinite), 16) != KS_OK);
    CHECK(ks_der_check(trailing, sizeof(trailing), 16) != KS_OK);
    CHECK(ks_der_check(nested, sizeof(nested), 2) == KS_LIMIT);
}

TEST_CASE("Encrypted PKCS#8 interoperates with OpenSSL", "[serialization][native]") {
    Pkey key = generate_ed25519();
    REQUIRE(key);
    std::string pem = encrypted_pem(key.get(), "pass", 2000);
    CHECK(pem.find("BEGIN ENCRYPTED PRIVATE KEY") != std::string::npos);

    BIO* bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
    Pkey viaOpenSsl(PEM_read_bio_PrivateKey(bio, nullptr, nullptr, const_cast<char*>("pass")));
    BIO_free(bio);
    CHECK(viaOpenSsl);

    int status = 0;
    Pkey loaded(__k_ser_load_private(u(pem), pem.size(), KS_ENC_AUTO, KS_FMT_AUTO, KS_KIND_ANY,
                                     reinterpret_cast<const unsigned char*>(""), u("pass"), 4,
                                     nullptr, &status));
    CHECK(status == KS_OK);
    CHECK(loaded);

    Pkey wrong(__k_ser_load_private(u(pem), pem.size(), KS_ENC_AUTO, KS_FMT_AUTO, KS_KIND_ANY,
                                    reinterpret_cast<const unsigned char*>(""), u("nope"), 4,
                                    nullptr, &status));
    CHECK(status == KS_AUTH);
    CHECK_FALSE(wrong);

    Pkey none(__k_ser_load_private(u(pem), pem.size(), KS_ENC_AUTO, KS_FMT_AUTO, KS_KIND_ANY,
                                   reinterpret_cast<const unsigned char*>(""), nullptr, 0,
                                   nullptr, &status));
    CHECK(status == KS_NEEDS_SECRET);
}

TEST_CASE("Explicit salt and IV make PBES2 export deterministic", "[serialization][native]") {
    Pkey key = generate_ed25519();
    unsigned char salt[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    unsigned char iv[16] = {0};
    CHECK(encrypted_pem(key.get(), "p", 2000, salt, iv) == encrypted_pem(key.get(), "p", 2000, salt, iv));
    CHECK(encrypted_pem(key.get(), "p", 2000) != encrypted_pem(key.get(), "p", 2000));
}

TEST_CASE("PBES2 policy limits are enforced before derivation", "[serialization][native]") {
    Pkey key = generate_ed25519();
    unsigned long params[7] = {KS_KDF_PBKDF2, KS_PRF_SHA256, KS_CIPHER_AES256_CBC, 2000, 0, 0, 16};
    unsigned long limits[KS_LIM_COUNT] = {0};
    limits[KS_LIM_MAX_CPU] = 10;
    CHECK(__k_ser_check_export(key.get(), KS_ROLE_PRIVATE, KS_ENC_PEM, KS_FMT_PKCS8, KS_PROT_PBES2,
                               params, limits) == KS_LIMIT);
    params[6] = 8;
    CHECK(__k_ser_check_export(key.get(), KS_ROLE_PRIVATE, KS_ENC_PEM, KS_FMT_PKCS8, KS_PROT_PBES2,
                               params, nullptr) == KS_INVALID);
    params[6] = 16;
    params[1] = KS_PRF_SHA1;
    CHECK(__k_ser_check_export(key.get(), KS_ROLE_PRIVATE, KS_ENC_PEM, KS_FMT_PKCS8, KS_PROT_PBES2,
                               params, nullptr) == KS_UNSUPPORTED);
}

TEST_CASE("Rejecting an inconsistent RSA key preserves a full caller error queue and its mark",
          "[serialization][native]") {
    EVP_PKEY* raw = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", static_cast<size_t>(2048));
    REQUIRE(raw);
    Pkey rsa(raw);
    int status = 0;
    ks_buf* out = __k_ser_export_private(rsa.get(), KS_ENC_DER, KS_FMT_PKCS8, KS_PROT_NONE, nullptr,
                                         nullptr, 0, nullptr, nullptr, nullptr, &status);
    REQUIRE(status == KS_OK);
    std::string der(reinterpret_cast<char*>(out->data), out->len);
    __k_ser_buf_release(out);

    // The last byte is in the CRT coefficient: the DER stays well formed but the key is inconsistent.
    der.back() = static_cast<char>(der.back() ^ 1);

    ERR_clear_error();
    constexpr int seeded = 15;
    for (int i = 0; i < seeded; ++i) {
        ERR_new();
        ERR_set_error(ERR_LIB_USER, 100 + i, "seed %d", i);
    }
    REQUIRE(ERR_set_mark() == 1);

    Pkey loaded(__k_ser_load_private(u(der), der.size(), KS_ENC_DER, KS_FMT_PKCS8, KS_KIND_ANY,
                                     reinterpret_cast<const unsigned char*>(""), nullptr, 0, nullptr,
                                     &status));
    CHECK_FALSE(loaded);
    CHECK(status != KS_OK);
    CHECK(status != KS_FAILURE);

    // The caller's mark survives and everything below it is intact and in order.
    CHECK(ERR_pop_to_mark() == 1);
    for (int i = 0; i < seeded; ++i) {
        unsigned long code = ERR_get_error();
        REQUIRE(code != 0);
        CHECK(ERR_GET_LIB(code) == ERR_LIB_USER);
        CHECK(ERR_GET_REASON(code) == 100 + i);
    }
    CHECK(ERR_get_error() == 0);
    ERR_clear_error();
}
