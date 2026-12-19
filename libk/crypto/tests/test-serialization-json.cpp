/*
 * K Language native JSON/JOSE serialization core tests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#include <catch2/catch_all.hpp>

#include "../src/serialization_json.h"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<unsigned char>;

Bytes fromHex(const std::string &h) {
    Bytes out;
    for (size_t i = 0; i + 1 < h.size(); i += 2)
        out.push_back(static_cast<unsigned char>(std::stoi(h.substr(i, 2), nullptr, 16)));
    return out;
}

const unsigned char *u(const std::string &s) { return reinterpret_cast<const unsigned char *>(s.data()); }

struct Buf {
    k_ser_buffer b{nullptr, 0};
    ~Buf() { k_ser_buffer_free(&b); }
    std::string str() const { return std::string(reinterpret_cast<const char *>(b.data), b.size); }
    Bytes bytes() const { return Bytes(b.data, b.data + b.size); }
};

struct Pkey {
    EVP_PKEY *k = nullptr;
    Pkey() = default;
    explicit Pkey(EVP_PKEY *p) : k(p) {}
    Pkey(const Pkey &) = delete;
    ~Pkey() { EVP_PKEY_free(k); }
};

constexpr const char *ED25519_JWK =
    R"({"kty":"OKP","crv":"Ed25519","x":"11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo",)"
    R"("d":"nWGxne_9WmC6hEr0kuwsxERJxWl7MmkZcDusAxyuf2A"})";
constexpr const char *P256_PUB =
    R"({"kty":"EC","crv":"P-256","x":"MKBCTNIcKUSDii11ySs3526iDZ8AiTo7Tu6KPAqv7D4",)"
    R"("y":"4Etl6SRW2YiLUrN5vfvVHuhp7x8PxltmWWlbbM4IFyM"})";
constexpr const char *P256_PRIV =
    R"({"kty":"EC","crv":"P-256","x":"MKBCTNIcKUSDii11ySs3526iDZ8AiTo7Tu6KPAqv7D4",)"
    R"("y":"4Etl6SRW2YiLUrN5vfvVHuhp7x8PxltmWWlbbM4IFyM",)"
    R"("d":"870MB6gfuTJ4HtUnUvYMyJpr5eUZNP4Bk43bVdj3eAE"})";

int import(const std::string &j, Pkey &k, int *priv = nullptr) {
    return k_jwk_import_pkey(u(j), j.size(), nullptr, &k.k, priv);
}

std::string exportJwk(EVP_PKEY *k, bool priv, const char *kid = nullptr) {
    Buf b;
    REQUIRE(k_jwk_export_pkey(k, priv ? 1 : 0, kid, &b.b) == K_SER_OK);
    return b.str();
}

} // namespace

TEST_CASE("AES key wrap RFC 3394 and RFC 5649 known answers", "[serialization-json][aes-kw]") {
    Buf out;
    SECTION("RFC 3394 4.1, 128-bit KEK") {
        Bytes kek = fromHex("000102030405060708090A0B0C0D0E0F");
        Bytes key = fromHex("00112233445566778899AABBCCDDEEFF");
        REQUIRE(k_aes_kw_wrap(nullptr, kek.data(), kek.size(), key.data(), key.size(), 0, &out.b) == K_SER_OK);
        CHECK(out.bytes() == fromHex("1FA68B0A8112B447AEF34BD8FB5A7B829D3E862371D2CFE5"));
        Buf back;
        REQUIRE(k_aes_kw_unwrap(nullptr, kek.data(), kek.size(), out.b.data, out.b.size, 0, &back.b) == K_SER_OK);
        CHECK(back.bytes() == key);
    }
    SECTION("RFC 3394 4.6, 256-bit key data and KEK") {
        Bytes kek = fromHex("000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F");
        Bytes key = fromHex("00112233445566778899AABBCCDDEEFF000102030405060708090A0B0C0D0E0F");
        REQUIRE(k_aes_kw_wrap(nullptr, kek.data(), kek.size(), key.data(), key.size(), 0, &out.b) == K_SER_OK);
        CHECK(out.bytes() == fromHex("28C9F404C4B810F4CBCCB35CFB87F8263F5786E2D80ED326CBC7F0E71A99F43B"
                                     "FB988B9B7A02DD21"));
    }
    SECTION("RFC 5649 section 6 padded vectors") {
        Bytes kek = fromHex("5840df6e29b02af1ab493b705bf16ea1ae8338f4dcc176a8");
        Bytes k20 = fromHex("c37b7e6492584340bed12207808941155068f738");
        REQUIRE(k_aes_kw_wrap(nullptr, kek.data(), kek.size(), k20.data(), k20.size(), 1, &out.b) == K_SER_OK);
        CHECK(out.bytes() == fromHex("138bdeaa9b8fa7fc61f97742e72248ee5ae6ae5360d1ae6a5f54f373fa543b6a"));
        Buf back;
        REQUIRE(k_aes_kw_unwrap(nullptr, kek.data(), kek.size(), out.b.data, out.b.size, 1, &back.b) == K_SER_OK);
        CHECK(back.bytes() == k20);

        Bytes k7 = fromHex("466f7250617369");
        Buf out7;
        REQUIRE(k_aes_kw_wrap(nullptr, kek.data(), kek.size(), k7.data(), k7.size(), 1, &out7.b) == K_SER_OK);
        CHECK(out7.bytes() == fromHex("afbeb0f07dfbf5419200f2ccb50bb24f"));
    }
    SECTION("integrity failures and bad arguments") {
        Bytes kek = fromHex("000102030405060708090A0B0C0D0E0F");
        Bytes wrapped = fromHex("1FA68B0A8112B447AEF34BD8FB5A7B829D3E862371D2CFE5");
        wrapped[3] ^= 1;
        CHECK(k_aes_kw_unwrap(nullptr, kek.data(), kek.size(), wrapped.data(), wrapped.size(), 0, &out.b) == K_SER_AUTH);
        CHECK(out.b.data == nullptr);
        Bytes odd(17, 1);
        CHECK(k_aes_kw_wrap(nullptr, kek.data(), kek.size(), odd.data(), odd.size(), 0, &out.b) == K_SER_INVALID);
        CHECK(k_aes_kw_wrap(nullptr, kek.data(), 15, odd.data(), 16, 0, &out.b) == K_SER_INVALID);
    }
}

TEST_CASE("JWK known vectors round trip exactly", "[serialization-json][jwk]") {
    int priv = -1;
    SECTION("RFC 8037 Ed25519 private") {
        Pkey k;
        REQUIRE(import(ED25519_JWK, k, &priv) == K_SER_OK);
        CHECK(priv == 1);
        CHECK(exportJwk(k.k, true) == ED25519_JWK);
        CHECK(exportJwk(k.k, false) ==
              R"({"kty":"OKP","crv":"Ed25519","x":"11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo"})");
    }
    SECTION("RFC 7517 P-256 public and private") {
        Pkey pub, prv;
        REQUIRE(import(P256_PUB, pub, &priv) == K_SER_OK);
        CHECK(priv == 0);
        CHECK(exportJwk(pub.k, false, "k1") == std::string(P256_PUB).insert(std::strlen(P256_PUB) - 1, ",\"kid\":\"k1\""));
        REQUIRE(import(P256_PRIV, prv, &priv) == K_SER_OK);
        CHECK(priv == 1);
        CHECK(exportJwk(prv.k, true) == P256_PRIV);
        Buf b;
        CHECK(k_jwk_export_pkey(pub.k, 1, nullptr, &b.b) == K_SER_INVALID);
    }
}

TEST_CASE("JWK round trips every supported family", "[serialization-json][jwk]") {
    auto check = [](Pkey &k) {
        std::string priv = exportJwk(k.k, true);
        Pkey back;
        int hp = 0;
        REQUIRE(import(priv, back, &hp) == K_SER_OK);
        CHECK(hp == 1);
        CHECK(exportJwk(back.k, true) == priv);
        std::string pub = exportJwk(k.k, false);
        Pkey pk;
        REQUIRE(import(pub, pk, &hp) == K_SER_OK);
        CHECK(hp == 0);
        CHECK(exportJwk(pk.k, false) == pub);
        CHECK(EVP_PKEY_eq(k.k, back.k) == 1);
    };
    SECTION("RSA 2048") {
        Pkey k(EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", size_t(2048)));
        REQUIRE(k.k);
        check(k);
    }
    SECTION("EC curves") {
        for (const char *g : {"P-256", "P-384", "P-521", "secp256k1"}) {
            Pkey k(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", g));
            REQUIRE(k.k);
            check(k);
        }
    }
    SECTION("Ed and X") {
        for (const char *n : {"ED25519", "ED448", "X25519", "X448"}) {
            Pkey k(EVP_PKEY_Q_keygen(nullptr, nullptr, n));
            REQUIRE(k.k);
            check(k);
        }
    }
    SECTION("brainpool is not a registered JWK curve") {
        Pkey k(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "brainpoolP256r1"));
        if (k.k) {
            Buf b;
            CHECK(k_jwk_export_pkey(k.k, 0, nullptr, &b.b) == K_SER_UNSUPPORTED);
        }
    }
}

TEST_CASE("JWK import is strict", "[serialization-json][jwk]") {
    Pkey k;
    const std::string x = "11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo";
    SECTION("duplicate member") {
        std::string j = R"({"kty":"OKP","crv":"Ed25519","x":")" + x + R"(","x":")" + x + R"("})";
        CHECK(import(j, k) == K_SER_INVALID);
        CHECK(k.k == nullptr);
    }
    SECTION("unknown member, trailing data, wrong types") {
        CHECK(import(R"({"kty":"OKP","crv":"Ed25519","x":")" + x + R"(","jku":"http://x"})", k) == K_SER_INVALID);
        CHECK(import(std::string(ED25519_JWK) + " x", k) == K_SER_INVALID);
        CHECK(import(R"({"kty":7})", k) == K_SER_INVALID);
        CHECK(import(R"({"kty":"OKP","crv":"Ed25519","x":")" + x + R"(","use":"bad"})", k) == K_SER_INVALID);
    }
    SECTION("base64url padding, alphabet and trailing bits") {
        CHECK(import(R"({"kty":"OKP","crv":"Ed25519","x":")" + x + R"(="})", k) == K_SER_INVALID);
        std::string bad = x;
        bad[10] = '+';
        CHECK(import(R"({"kty":"OKP","crv":"Ed25519","x":")" + bad + R"("})", k) == K_SER_INVALID);
        bad = x;
        bad.back() = 'B'; // non-zero unused bits
        CHECK(import(R"({"kty":"OKP","crv":"Ed25519","x":")" + bad + R"("})", k) == K_SER_INVALID);
    }
    SECTION("mismatched private and public parts") {
        std::string j = R"({"kty":"OKP","crv":"Ed25519","x":")" + x +
                        R"(","d":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"})";
        CHECK(import(j, k) == K_SER_INVALID);
    }
    SECTION("off-curve EC point") {
        std::string j = R"({"kty":"EC","crv":"P-256","x":"MKBCTNIcKUSDii11ySs3526iDZ8AiTo7Tu6KPAqv7D4",)"
                        R"("y":"MKBCTNIcKUSDii11ySs3526iDZ8AiTo7Tu6KPAqv7D4"})";
        CHECK(import(j, k) == K_SER_INVALID);
        CHECK(import(R"({"kty":"EC","crv":"P-192","x":"AA","y":"AA"})", k) == K_SER_UNSUPPORTED);
    }
    SECTION("nesting and member limits") {
        k_ser_limits l;
        k_ser_limits_default(&l);
        l.max_depth = 2;
        std::string j = R"({"kty":"oct","k":"AQID","key_ops":[["sign"]]})";
        Buf b;
        CHECK(k_jwk_import_oct(u(j), j.size(), &l, &b.b) == K_SER_LIMIT);
        l.max_input = 10;
        CHECK(k_jwk_import_oct(u(j), j.size(), &l, &b.b) == K_SER_LIMIT);
    }
    SECTION("RSA below the minimum size is refused before key checks") {
        std::string j = R"({"kty":"RSA","n":"AQAB","e":"AQAB"})";
        CHECK(import(j, k) == K_SER_LIMIT);
    }
}

TEST_CASE("oct JWK and peek", "[serialization-json][jwk]") {
    Bytes key = fromHex("000102030405060708090a0b0c0d0e0f");
    Buf j;
    REQUIRE(k_jwk_export_oct(key.data(), key.size(), "my\"key", &j.b) == K_SER_OK);
    CHECK(j.str() == R"({"kty":"oct","k":"AAECAwQFBgcICQoLDA0ODw","kid":"my\"key"})");
    Buf back;
    REQUIRE(k_jwk_import_oct(j.b.data, j.b.size, nullptr, &back.b) == K_SER_OK);
    CHECK(back.bytes() == key);
    int kty = 0;
    Buf kid;
    REQUIRE(k_jwk_peek(j.b.data, j.b.size, nullptr, &kty, &kid.b) == K_SER_OK);
    CHECK(kty == K_JWK_KTY_OCT);
    CHECK(kid.str() == "my\"key");
    Buf bad;
    CHECK(k_jwk_export_oct(key.data(), 0, nullptr, &bad.b) == K_SER_INVALID);
}

TEST_CASE("JWK Set build, indexed access and owned entries", "[serialization-json][jwks]") {
    Buf a, b;
    Bytes key = fromHex("00112233445566778899aabbccddeeff");
    REQUIRE(k_jwk_export_oct(key.data(), key.size(), "sym", &a.b) == K_SER_OK);
    std::string ed = ED25519_JWK;
    k_ser_buffer items[2] = {a.b, {const_cast<unsigned char *>(u(ed)), ed.size()}};
    Buf set;
    REQUIRE(k_jwks_build(items, 2, nullptr, &set.b) == K_SER_OK);
    CHECK(set.str() == std::string(R"({"keys":[)") + a.str() + "," + ed + "]}");

    Buf item;
    size_t count = 0;
    REQUIRE(k_jwks_get(set.b.data, set.b.size, nullptr, 1, &count, &item.b) == K_SER_OK);
    CHECK(count == 2);
    // jwks_get returns canonical (sorted-key) text, which may differ from the source member order.
    CHECK(item.str() == R"({"crv":"Ed25519","d":"nWGxne_9WmC6hEr0kuwsxERJxWl7MmkZcDusAxyuf2A","kty":"OKP","x":"11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo"})");
    EVP_PKEY *got = nullptr;
    int gotPriv = 0;
    REQUIRE(k_jwk_import_pkey(item.b.data, item.b.size, nullptr, &got, &gotPriv) == K_SER_OK);
    EVP_PKEY_free(got);
    CHECK(gotPriv == 1);
    Buf miss;
    CHECK(k_jwks_get(set.b.data, set.b.size, nullptr, 2, nullptr, &miss.b) == K_SER_INVALID);

    k_jwks_entry *entries = nullptr;
    REQUIRE(k_jwks_import(set.b.data, set.b.size, nullptr, &entries, &count) == K_SER_OK);
    REQUIRE(count == 2);
    CHECK(entries[0].kty == K_JWK_KTY_OCT);
    CHECK(entries[0].key == nullptr);
    CHECK(std::string(reinterpret_cast<char *>(entries[0].kid.data), entries[0].kid.size) == "sym");
    CHECK(Bytes(entries[0].oct.data, entries[0].oct.data + entries[0].oct.size) == key);
    CHECK(entries[1].kty == K_JWK_KTY_OKP);
    CHECK(entries[1].has_private == 1);
    REQUIRE(entries[1].key != nullptr);

    Buf again;
    REQUIRE(k_jwks_export(entries, count, 1, nullptr, &again.b) == K_SER_OK);
    CHECK(again.str() == std::string(R"({"keys":[)") + a.str() + "," + ed + "]}");
    Buf pubOnly;
    REQUIRE(k_jwks_export(entries, count, 0, nullptr, &pubOnly.b) == K_SER_OK);
    CHECK(pubOnly.str().find("\"d\"") == std::string::npos);
    k_jwks_entries_free(entries, count);

    std::string empty = R"({"keys":[]})";
    REQUIRE(k_jwks_import(u(empty), empty.size(), nullptr, &entries, &count) == K_SER_OK);
    CHECK(entries == nullptr);
    CHECK(count == 0);

    std::string dup = R"({"keys":[],"keys":[]})";
    CHECK(k_jwks_import(u(dup), dup.size(), nullptr, &entries, &count) == K_SER_INVALID);
    std::string extra = R"({"keys":[],"x":1})";
    CHECK(k_jwks_import(u(extra), extra.size(), nullptr, &entries, &count) == K_SER_INVALID);
    std::string bad = R"({"keys":[{"kty":"oct","k":"AQID"},{"kty":"EC"}]})";
    CHECK(k_jwks_import(u(bad), bad.size(), nullptr, &entries, &count) == K_SER_INVALID);
    CHECK(entries == nullptr);
    k_ser_limits l;
    k_ser_limits_default(&l);
    l.max_entries = 1;
    CHECK(k_jwks_get(set.b.data, set.b.size, &l, 0, nullptr, &miss.b) == K_SER_LIMIT);
}

TEST_CASE("secret and configuration records", "[serialization-json][records]") {
    Bytes material = fromHex("00112233445566778899aabbccddeeff");
    Buf rec;
    REQUIRE(k_secret_record_encode("hkdf-prk", R"({"digest":"SHA-256"})", material.data(), material.size(),
                                   nullptr, &rec.b) == K_SER_OK);
    CHECK(rec.str() == R"({"format":"k.crypto.secret","version":1,"kind":"hkdf-prk",)"
                       R"("parameters":{"digest":"SHA-256"},"material":"ABEiM0RVZneImaq7zN3u_w"})");
    Buf kind, params, mat;
    REQUIRE(k_secret_record_decode(rec.b.data, rec.b.size, nullptr, &kind.b, &params.b, &mat.b) == K_SER_OK);
    CHECK(kind.str() == "hkdf-prk");
    CHECK(params.str() == R"({"digest":"SHA-256"})");
    CHECK(mat.bytes() == material);

    SECTION("rejections") {
        Buf o;
        CHECK(k_secret_record_encode("bogus", nullptr, material.data(), material.size(), nullptr, &o.b) == K_SER_INVALID);
        CHECK(k_secret_record_encode("hmac-key", "[1]", material.data(), material.size(), nullptr, &o.b) == K_SER_INVALID);
        CHECK(k_secret_record_encode("hmac-key", nullptr, material.data(), 0, nullptr, &o.b) == K_SER_INVALID);
        std::string v2 = rec.str();
        v2.replace(v2.find("\"version\":1"), 11, "\"version\":2");
        Buf k2, p2, m2;
        CHECK(k_secret_record_decode(u(v2), v2.size(), nullptr, &k2.b, &p2.b, &m2.b) == K_SER_UNSUPPORTED);
        CHECK(m2.b.data == nullptr);
        std::string extra = rec.str();
        extra.insert(extra.size() - 1, ",\"x\":1");
        CHECK(k_secret_record_decode(u(extra), extra.size(), nullptr, &k2.b, &p2.b, &m2.b) == K_SER_INVALID);
        std::string wrongFormat = rec.str();
        wrongFormat.replace(wrongFormat.find("k.crypto.secret"), 15, "k.crypto.config");
        CHECK(k_secret_record_decode(u(wrongFormat), wrongFormat.size(), nullptr, &k2.b, &p2.b, &m2.b) == K_SER_INVALID);
    }
    SECTION("configuration records carry no secrets") {
        Buf cfg;
        REQUIRE(k_config_record_encode("password-kdf", R"({"algorithm":"pbkdf2","iterations":600000,"digest":"SHA-256"})",
                                       nullptr, &cfg.b) == K_SER_OK);
        CHECK(cfg.str() == R"({"format":"k.crypto.configuration","version":1,"kind":"password-kdf",)"
                           R"("parameters":{"algorithm":"pbkdf2","digest":"SHA-256","iterations":600000}})");
        Buf kd, pr;
        REQUIRE(k_config_record_decode(cfg.b.data, cfg.b.size, nullptr, &kd.b, &pr.b) == K_SER_OK);
        CHECK(kd.str() == "password-kdf");
        Buf o;
        CHECK(k_config_record_encode("hkdf", R"({"nested":{"password":"x"}})", nullptr, &o.b) == K_SER_INVALID);
        CHECK(k_config_record_encode("hkdf", R"({"a":1.5})", nullptr, &o.b) == K_SER_UNSUPPORTED);
        CHECK(k_config_record_encode("hkdf", R"({"a":1,"a":2})", nullptr, &o.b) == K_SER_INVALID);
        CHECK(k_config_record_decode(rec.b.data, rec.b.size, nullptr, &kd.b, &pr.b) == K_SER_INVALID);
    }
}

TEST_CASE("JWE encrypt/decrypt profiles", "[serialization-json][jwe]") {
    const std::string payload = R"({"kty":"oct","k":"AQIDBAUGBwgJCgsMDQ4PEA"})";
    Bytes key32(32);
    for (size_t i = 0; i < 32; ++i) key32[i] = static_cast<unsigned char>(i + 1);

    auto roundTrip = [&](k_jwe_encrypt_params p, const Bytes &key, bool flat) {
        p.flattened = flat;
        Buf jwe;
        REQUIRE(k_jwe_encrypt(&p, key.data(), key.size(), u(payload), payload.size(), nullptr, &jwe.b) == K_SER_OK);
        CHECK((jwe.b.data[0] == '{') == flat);
        k_jwe_info info;
        REQUIRE(k_jwe_inspect(jwe.b.data, jwe.b.size, nullptr, &info) == K_SER_OK);
        CHECK(info.alg == p.alg);
        CHECK(info.flattened == (flat ? 1 : 0));
        CHECK(std::string(reinterpret_cast<char *>(info.kid.data), info.kid.size) == "kid-1");
        CHECK(std::string(reinterpret_cast<char *>(info.cty.data), info.cty.size) == "jwk+json");
        k_jwe_info_free(&info);
        Buf pt;
        REQUIRE(k_jwe_decrypt(jwe.b.data, jwe.b.size, nullptr, p.alg, key.data(), key.size(), &pt.b, nullptr) == K_SER_OK);
        CHECK(pt.str() == payload);
        return std::string(jwe.str());
    };

    k_jwe_encrypt_params p{};
    p.kid = "kid-1";
    p.cty = "jwk+json";

    SECTION("dir") {
        p.alg = K_JWE_ALG_DIR;
        std::string c = roundTrip(p, key32, false);
        CHECK(std::count(c.begin(), c.end(), '.') == 4);
        roundTrip(p, key32, true);
        // Explicit nonce makes the compact form deterministic.
        Bytes iv(12, 7);
        p.iv = iv.data();
        p.iv_len = iv.size();
        std::string a = roundTrip(p, key32, false), b = roundTrip(p, key32, false);
        CHECK(a == b);
        // dir carries an empty encrypted-key part.
        CHECK(a.find("..") != std::string::npos);
    }
    SECTION("A256KW") {
        p.alg = K_JWE_ALG_A256KW;
        roundTrip(p, key32, false);
        roundTrip(p, key32, true);
        Bytes cek(32, 9), iv(12, 1);
        p.cek = cek.data();
        p.cek_len = 32;
        p.iv = iv.data();
        p.iv_len = 12;
        CHECK(roundTrip(p, key32, false) == roundTrip(p, key32, false));
    }
    SECTION("PBES2-HS512+A256KW") {
        p.alg = K_JWE_ALG_PBES2_HS512_A256KW;
        p.p2c = 1000;
        Bytes pass = {'p', 'a', 's', 's', 0, 0xff};
        roundTrip(p, pass, false);
        roundTrip(p, pass, true);
        k_jwe_encrypt_params q = p;
        q.flattened = 0;
        Buf jwe;
        REQUIRE(k_jwe_encrypt(&q, pass.data(), pass.size(), u(payload), payload.size(), nullptr, &jwe.b) == K_SER_OK);
        k_jwe_info info;
        REQUIRE(k_jwe_inspect(jwe.b.data, jwe.b.size, nullptr, &info) == K_SER_OK);
        CHECK(info.p2c == 1000);
        CHECK(info.p2s_len == 16);
        k_jwe_info_free(&info);
        Buf pt;
        Bytes wrong = {'n', 'o'};
        CHECK(k_jwe_decrypt(jwe.b.data, jwe.b.size, nullptr, 0, wrong.data(), wrong.size(), &pt.b, nullptr) == K_SER_AUTH);
        CHECK(pt.b.data == nullptr);
        // Cost and salt bounds are enforced on both sides.
        q.p2c = 999;
        Buf bad;
        CHECK(k_jwe_encrypt(&q, pass.data(), pass.size(), u(payload), payload.size(), nullptr, &bad.b) == K_SER_LIMIT);
        q.p2c = 1000;
        Bytes shortSalt(4, 1);
        q.p2s = shortSalt.data();
        q.p2s_len = shortSalt.size();
        CHECK(k_jwe_encrypt(&q, pass.data(), pass.size(), u(payload), payload.size(), nullptr, &bad.b) == K_SER_LIMIT);
        CHECK(bad.b.data == nullptr);
        q.p2s = nullptr;
        q.p2s_len = 0;
        k_ser_limits l;
        k_ser_limits_default(&l);
        l.max_p2c = 999;
        Buf fresh;
        REQUIRE(k_jwe_encrypt(&q, pass.data(), pass.size(), u(payload), payload.size(), nullptr, &fresh.b) == K_SER_OK);
        CHECK(k_jwe_inspect(fresh.b.data, fresh.b.size, &l, &info) == K_SER_LIMIT);
        CHECK(k_jwe_decrypt(fresh.b.data, fresh.b.size, &l, 0, pass.data(), pass.size(), &pt.b, nullptr) == K_SER_LIMIT);
    }
}

TEST_CASE("JWE rejects tampering, downgrade and unsafe headers", "[serialization-json][jwe]") {
    Bytes key(32, 3);
    const std::string payload = "secret payload";
    k_jwe_encrypt_params p{};
    p.alg = K_JWE_ALG_A256KW;
    Buf jwe;
    REQUIRE(k_jwe_encrypt(&p, key.data(), key.size(), u(payload), payload.size(), nullptr, &jwe.b) == K_SER_OK);
    std::string good = jwe.str();
    Buf pt;

    auto dec = [&](const std::string &s, int expected = 0, const Bytes &k = Bytes(32, 3)) {
        k_ser_buffer_free(&pt.b);
        return k_jwe_decrypt(u(s), s.size(), nullptr, expected, k.data(), k.size(), &pt.b, nullptr);
    };
    CHECK(dec(good) == K_SER_OK);

    SECTION("every part is authenticated") {
        for (size_t i = 0; i < good.size(); ++i) {
            if (good[i] == '.') continue;
            std::string t = good;
            t[i] = t[i] == 'A' ? 'B' : 'A';
            int rc = dec(t);
            CHECK(rc != K_SER_OK);
            CHECK(pt.b.data == nullptr);
        }
    }
    SECTION("wrong key and downgrade") {
        CHECK(dec(good, 0, Bytes(32, 4)) == K_SER_AUTH);
        CHECK(dec(good, K_JWE_ALG_DIR) == K_SER_UNSUPPORTED);
        CHECK(dec(good, K_JWE_ALG_A256KW, Bytes(16, 3)) == K_SER_INVALID);
    }
    SECTION("structural errors") {
        CHECK(dec("") == K_SER_INVALID);
        CHECK(dec(good + ".x") == K_SER_INVALID);
        CHECK(dec(good.substr(0, good.rfind('.'))) == K_SER_INVALID);
        CHECK(dec(good + "=") == K_SER_INVALID);
    }
    SECTION("unsafe or unsupported headers") {
        auto b64 = [](const std::string &h) {
            static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
            std::string o;
            size_t i = 0;
            for (; i + 2 < h.size(); i += 3) {
                unsigned v = (unsigned char)h[i] << 16 | (unsigned char)h[i + 1] << 8 | (unsigned char)h[i + 2];
                o += t[v >> 18]; o += t[(v >> 12) & 63]; o += t[(v >> 6) & 63]; o += t[v & 63];
            }
            if (h.size() - i == 1) {
                unsigned v = (unsigned char)h[i] << 16;
                o += t[v >> 18]; o += t[(v >> 12) & 63];
            } else if (h.size() - i == 2) {
                unsigned v = (unsigned char)h[i] << 16 | (unsigned char)h[i + 1] << 8;
                o += t[v >> 18]; o += t[(v >> 12) & 63]; o += t[(v >> 6) & 63];
            }
            return o;
        };
        std::string rest = good.substr(good.find('.'));
        auto with = [&](const std::string &h) { return b64(h) + rest; };
        k_jwe_info info;
        auto insp = [&](const std::string &s) { return k_jwe_inspect(u(s), s.size(), nullptr, &info); };
        CHECK(insp(with(R"({"alg":"A256KW","enc":"A256GCM"})")) == K_SER_OK);
        k_jwe_info_free(&info);
        CHECK(insp(with(R"({"alg":"A256KW","enc":"A256GCM","zip":"DEF"})")) == K_SER_UNSUPPORTED);
        CHECK(insp(with(R"({"alg":"A256KW","enc":"A256GCM","crit":["x"],"x":1})")) == K_SER_UNSUPPORTED);
        CHECK(insp(with(R"({"alg":"A256KW","enc":"A256GCM","jku":"http://e"})")) == K_SER_UNSUPPORTED);
        CHECK(insp(with(R"({"alg":"A256KW","enc":"A128GCM"})")) == K_SER_UNSUPPORTED);
        CHECK(insp(with(R"({"alg":"none","enc":"A256GCM"})")) == K_SER_UNSUPPORTED);
        CHECK(insp(with(R"({"alg":"A256KW","alg":"dir","enc":"A256GCM"})")) == K_SER_INVALID);
        CHECK(insp(with(R"({"alg":"A256KW","enc":"A256GCM","p2c":1000})")) == K_SER_INVALID);
        CHECK(insp(with(R"({"alg":"PBES2-HS512+A256KW","enc":"A256GCM","p2c":1000000000,"p2s":"AAAAAAAAAAA"})")) ==
              K_SER_LIMIT);
        CHECK(insp(with(R"({"alg":"PBES2-HS512+A256KW","enc":"A256GCM","p2c":1000.0,"p2s":"AAAAAAAAAAA"})")) ==
              K_SER_UNSUPPORTED);
        CHECK(insp(with(R"({"alg":"PBES2-HS512+A256KW","enc":"A256GCM","p2c":2000,"p2s":"AAA"})")) == K_SER_LIMIT);
        const std::string flat = R"({"protected":")" + b64(R"({"alg":"dir","enc":"A256GCM"})") +
                                 R"(","unprotected":{"x":1},"iv":"","ciphertext":"","tag":""})";
        CHECK(insp(flat) == K_SER_UNSUPPORTED);
    }
}

TEST_CASE("Native helpers preserve caller OpenSSL errors", "[serialization-json][errors]") {
    ERR_clear_error();
    ERR_raise(ERR_LIB_USER, 4242);
    unsigned long before = ERR_peek_error();
    REQUIRE(before != 0);

    Pkey k;
    CHECK(import(R"({"kty":"EC","crv":"P-256","x":"AA","y":"AA"})", k) != K_SER_OK);
    Bytes key(32, 1), junk(24, 2);
    Buf o;
    CHECK(k_aes_kw_unwrap(nullptr, key.data(), key.size(), junk.data(), 24, 0, &o.b) == K_SER_AUTH);
    Pkey ed;
    CHECK(import(ED25519_JWK, ed) == K_SER_OK);

    CHECK(ERR_peek_error() == before);
    ERR_get_error();
    CHECK(ERR_peek_error() == 0);
}

// External (Python cryptography generated) JWE vectors, see EXTERNAL_JWE below.
namespace {
struct ExternalJwe {
    const char *name;
    const char *compact;
    const char *keyHex;
    const char *plaintext;
    int alg;
};
// Provenance: generated with Python "cryptography" 41.0.7 (AESGCM, aes_key_wrap,
// PBKDF2HMAC/SHA-512), independently of the native implementation. Fixed inputs:
// dir/A256KW keys are bytes 0x00..0x1f and 0x20..0x3f; PBES2 password is ASCII
// "klang-external-password", p2c 1000, p2s bytes 0x50..0x5f, and the PBKDF2 salt
// input is "PBES2-HS512+A256KW" || 0x00 || p2s (RFC 7518 section 4.8.1.1).
// keyHex holds the PBES2 password bytes for the PBES2 entry.
const ExternalJwe EXTERNAL_JWE[] = {
    {"dir-A256GCM",
     "eyJhbGciOiJkaXIiLCJlbmMiOiJBMjU2R0NNIn0..EBESExQVFhcYGRob.FpL5eC7pX8u-EHpzbhVJGYAVbnh-oSPelQ.h8S_0JsQyx-QQhV4UU4wkw",
     "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f",
     "klang external JWE vector", K_JWE_ALG_DIR},
    {"A256KW-A256GCM",
     "eyJhbGciOiJBMjU2S1ciLCJlbmMiOiJBMjU2R0NNIn0.6mp7ydsNNPCipq25P3cTOwhaniBAvmrf78J3g5bH6QjiPGDfPLqiFg.MDEyMzQ1Njc4OTo7.6ruDUR-YrpuBfKZliznNs898ZBOB-aUKsA.DrOWN7pz3KAzLFOWMjKtdw",
     "202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f",
     "klang external JWE vector", K_JWE_ALG_A256KW},
    {"PBES2-HS512+A256KW-A256GCM",
     "eyJhbGciOiJQQkVTMi1IUzUxMitBMjU2S1ciLCJlbmMiOiJBMjU2R0NNIiwicDJzIjoiVUZGU1UxUlZWbGRZV1ZwYlhGMWVYdyIsInAyYyI6MTAwMH0.I9xz-SUldkBeCGo7MPLTogyFvPnFYI68swYosKg7iL-HsK8EDL4WhQ.cHFyc3R1dnd4eXp7.cpZwkQRMFKMmklVk81fQMEPvxD9bVdtM4A.Y8fE1cWUAyerV4bDkeQYKA",
     "6b6c616e672d65787465726e616c2d70617373776f7264",
     "klang external JWE vector", K_JWE_ALG_PBES2_HS512_A256KW},
    {nullptr, nullptr, nullptr, nullptr, 0},
};
} // namespace

TEST_CASE("JWE decrypts externally generated vectors", "[serialization-json]") {
    for (const ExternalJwe *v = EXTERNAL_JWE; v->name; ++v) {
        INFO(v->name);
        std::string jwe = v->compact;
        Bytes key = fromHex(v->keyHex);
        Buf pt;
        REQUIRE(k_jwe_decrypt(u(jwe), jwe.size(), nullptr, v->alg, key.data(), key.size(), &pt.b, nullptr) == K_SER_OK);
        CHECK(pt.str() == v->plaintext);
    }
}

TEST_CASE("AES key wrap failures keep a full caller error queue and mark", "[serialization-json][aes-kw]") {
    Bytes kek = fromHex("000102030405060708090A0B0C0D0E0F");
    Bytes wrapped = fromHex("1FA68B0A8112B447AEF34BD8FB5A7B829D3E862371D2CFE5");
    Bytes wrongKek = fromHex("000102030405060708090A0B0C0D0E0E");
    Bytes tampered = wrapped;
    tampered[5] ^= 0x01;

    for (int variant = 0; variant < 2; ++variant) {
        ERR_clear_error();
        std::vector<unsigned long> seeded;
        for (int i = 0; i < 15; ++i) {
            ERR_raise(ERR_LIB_USER, 5000 + i);
            seeded.push_back(ERR_peek_last_error());
        }
        ERR_set_mark(); // caller mark placed on the last record

        Buf out;
        const Bytes &useKek = variant == 0 ? kek : wrongKek;
        const Bytes &useWrapped = variant == 0 ? tampered : wrapped;
        CHECK(k_aes_kw_unwrap(nullptr, useKek.data(), useKek.size(), useWrapped.data(), useWrapped.size(), 0, &out.b) ==
              K_SER_AUTH);
        CHECK(out.b.data == nullptr);
        CHECK(out.b.size == 0);

        CHECK(ERR_pop_to_mark() == 1);
        std::vector<unsigned long> remaining;
        while (unsigned long e = ERR_get_error()) remaining.push_back(e);
        CHECK(remaining == seeded);
    }
}

TEST_CASE("RSA JWK key check failure keeps a full caller error queue and mark", "[serialization-json][jwk]") {
    Pkey k(EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", size_t(2048)));
    REQUIRE(k.k);
    std::string jwk = exportJwk(k.k, true);
    size_t pos = jwk.find("\"dp\":\"");
    REQUIRE(pos != std::string::npos);
    pos += 6 + 20; // a character inside the dp value
    jwk[pos] = jwk[pos] == 'A' ? 'B' : 'A';

    ERR_clear_error();
    std::vector<unsigned long> seeded;
    for (int i = 0; i < 15; ++i) {
        ERR_raise(ERR_LIB_USER, 6000 + i);
        seeded.push_back(ERR_peek_last_error());
    }
    ERR_set_mark();

    Pkey bad;
    int rc = import(jwk, bad);
    CHECK(rc != K_SER_OK);
    CHECK(bad.k == nullptr);

    CHECK(ERR_pop_to_mark() == 1);
    std::vector<unsigned long> remaining;
    while (unsigned long e = ERR_get_error()) remaining.push_back(e);
    CHECK(remaining == seeded);
}
