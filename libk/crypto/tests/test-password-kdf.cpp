/*
 * K Language password KDF integration tests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#include <catch2/catch_all.hpp>

#include "crypto_test_helpers.hpp"

#include <openssl/async.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/opensslv.h>

#include <dlfcn.h>

#include <atomic>
#include <memory>
#include <cstring>
#include <limits>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {

// Reference values were generated independently with Python hashlib
// (pbkdf2_hmac, scrypt) and argon2-cffi (reference Argon2 C library, v0x13);
// RFC 6070 and RFC 7914 vectors are cross-checked with the published values.
constexpr auto prelude = R"K(
    module __crypto_password_kdf_test__;
    import k::crypto;

    nibble(c: unsigned byte) : unsigned int {
        if (c <= (unsigned byte) '9') return (unsigned int) c - (unsigned int) '0';
        return (unsigned int) c - (unsigned int) 'a' + 10u;
    }
    fromHex(text: const String&) : unsigned byte[]! {
        encoded: unsigned byte[]! = text.toUtf8();
        length: unsigned int = (encoded.size - 1u) / 2u;
        bytes: unsigned byte[]! = new unsigned byte[length];
        i: unsigned int = 0u;
        while (i < length) {
            bytes[i] = (unsigned byte) ((nibble(encoded[2u * i]) << 4u) |
                                       nibble(encoded[2u * i + 1u]));
            ++i;
        }
        delete encoded;
        return bytes;
    }
    text(s: const String&) : unsigned byte[]! {
        encoded: unsigned byte[]! = s.toUtf8();
        bytes: unsigned byte[]! = new unsigned byte[encoded.size - 1u];
        i: unsigned int = 0u;
        while (i < bytes.size) { bytes[i] = encoded[i]; ++i; }
        delete encoded;
        return bytes;
    }
    // Replaces every '#' with a NUL byte.
    nulText(s: const String&) : unsigned byte[]! {
        bytes: unsigned byte[]! = text(s);
        i: unsigned int = 0u;
        while (i < bytes.size) {
            if (bytes[i] == (unsigned byte) '#') bytes[i] = (unsigned byte) 0;
            ++i;
        }
        return bytes;
    }
    equal(a: const unsigned byte[], b: const unsigned byte[]) : bool {
        return k::crypto::Hmac::constantTimeEquals(a, b);
    }
    matches(actual: const unsigned byte[], hex: const String&) : bool {
        expected: unsigned byte[]! = fromHex(hex);
        return equal(actual, expected);
    }
    pb(digest: const String&, iterations: unsigned int, compat: bool,
       password: const unsigned byte[], salt: const unsigned byte[], size: unsigned int,
       hex: const String&) : bool throws(k::crypto::CryptoException) {
        validation: k::crypto::Pbkdf2Validation = k::crypto::Pbkdf2Validation::Standard;
        if (compat) validation = k::crypto::Pbkdf2Validation::Compatibility;
        kdf: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Pbkdf2(digest,
            k::crypto::Pbkdf2Options(iterations, validation));
        if (!kdf) return false;
        return matches(kdf.derive(password, salt, size), hex);
    }
    sc(n: unsigned long, r: unsigned int, p: unsigned int, password: const unsigned byte[],
       salt: const unsigned byte[], size: unsigned int, hex: const String&)
            : bool throws(k::crypto::CryptoException) {
        kdf: k::crypto::PasswordKdf! =
            k::crypto::PasswordKdf::Scrypt(k::crypto::ScryptOptions(n, r, p));
        if (!kdf) return false;
        return matches(kdf.derive(password, salt, size), hex);
    }
    // 0 invalid input, 1 created, 2 unavailable, 3 other failure
    argonOutcome(m: unsigned int, t: unsigned int, p: unsigned int,
                 limits: const k::crypto::PasswordKdfLimits&) : int {
        try {
            kdf: k::crypto::PasswordKdf! =
                k::crypto::PasswordKdf::Argon2id(k::crypto::Argon2idOptions(m, t, p), limits);
            if (kdf) return 1;
            return 2;
        }
        catch (e: k::crypto::CryptoInvalidInputException&) { return 0; }
        catch (e: k::crypto::CryptoException&) { return 3; }
        return 4;
    }
    scryptOutcome(n: unsigned long, r: unsigned int, p: unsigned int,
                  limits: const k::crypto::PasswordKdfLimits&) : int {
        try {
            kdf: k::crypto::PasswordKdf! =
                k::crypto::PasswordKdf::Scrypt(k::crypto::ScryptOptions(n, r, p), limits);
            if (kdf) return 1;
            return 2;
        }
        catch (e: k::crypto::CryptoInvalidInputException&) { return 0; }
        catch (e: k::crypto::CryptoException&) { return 3; }
        return 4;
    }
    pbOutcome(digest: const String&, iterations: unsigned int, compat: bool,
              limits: const k::crypto::PasswordKdfLimits&) : int {
        validation: k::crypto::Pbkdf2Validation = k::crypto::Pbkdf2Validation::Standard;
        if (compat) validation = k::crypto::Pbkdf2Validation::Compatibility;
        try {
            kdf: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Pbkdf2(digest,
                k::crypto::Pbkdf2Options(iterations, validation), limits);
            if (kdf) return 1;
            return 2;
        }
        catch (e: k::crypto::CryptoInvalidInputException&) { return 0; }
        catch (e: k::crypto::CryptoException&) { return 3; }
        return 4;
    }
    // The digest name "SHA-<NUL>256" with a real embedded NUL character.
    nulName() : String {
        b: char[]! = new char[9u];
        b[0u] = 'S'; b[1u] = 'H'; b[2u] = 'A'; b[3u] = '-';
        b[4u] = (char) 0;
        b[5u] = '2'; b[6u] = '5'; b[7u] = '6';
        b[8u] = (char) 0;
        return String(b, 8u);
    }
    limitedPb(limits: const k::crypto::PasswordKdfLimits&) : k::crypto::PasswordKdf! {
        try {
            return k::crypto::PasswordKdf::Pbkdf2(k::crypto::MessageDigestAlgorithms::SHA256,
                k::crypto::Pbkdf2Options(1000u), limits);
        }
        catch (e: k::crypto::CryptoException&) { return null; }
        return null;
    }
    quickArgon() : k::crypto::PasswordKdf! {
        try {
            return k::crypto::PasswordKdf::Argon2id(k::crypto::Argon2idOptions(64u, 1u, 1u));
        }
        catch (e: k::crypto::CryptoException&) { return null; }
        return null;
    }
    // 0 invalid input, 1 derived, 3 other failure
    deriveOutcome(kdf: const k::crypto::PasswordKdf&, password: const unsigned byte[],
                  salt: const unsigned byte[], size: unsigned int) : int {
        try {
            out: unsigned byte[]! = kdf.derive(password, salt, size);
            return 1;
        }
        catch (e: k::crypto::CryptoInvalidInputException&) { return 0; }
        catch (e: k::crypto::CryptoException&) { return 3; }
        return 4;
    }
)K";

std::string withPrelude(const char *body) { return std::string(prelude) + body; }

bool argonAvailable() {
#if OPENSSL_VERSION_NUMBER >= 0x30200000L && defined(OSSL_KDF_PARAM_ARGON2_LANES) && \
    defined(OSSL_KDF_PARAM_ARGON2_MEMCOST) && defined(OSSL_KDF_PARAM_ARGON2_VERSION)
    ERR_set_mark();
    EVP_KDF *kdf = EVP_KDF_fetch(nullptr, "ARGON2ID", nullptr);
    const bool available = kdf != nullptr;
    EVP_KDF_free(kdf);
    ERR_pop_to_mark();
    return available;
#else
    return false;
#endif
}

} // namespace

TEST_CASE("PBKDF2 SHA-256 and SHA-512 standard vectors", "[crypto][password-kdf][pbkdf2]") {
    auto jit = gen_jit_with_crypto(withPrelude(R"K(
        test() : int {
            try {
                longSalt: unsigned byte[]! = text(String("saltSALTsaltSALTsaltSALTsaltSALTsalt"));
                pw: unsigned byte[]! = text(String("passwordPASSWORDpassword"));
                if (!pb(k::crypto::MessageDigestAlgorithms::SHA256, 4096u, false, pw, longSalt, 40u,
                    String("348c89dbcbd32b2f32d814b8116e84cf2b17347ebc1800181c4e2a1fb8dd53e1c635518c7dac47e9")))
                    return 1;
                if (!pb(k::crypto::MessageDigestAlgorithms::SHA512, 4096u, false, pw, longSalt, 40u,
                    String("8c0511f4c6e597c6ac6315d8f0362e225f3c501495ba23b868c005174dc4ee71115b59f9e60cd953")))
                    return 2;
                salt16: unsigned byte[]! = text(String("saltsaltsaltsalt"));
                if (!pb(k::crypto::MessageDigestAlgorithms::SHA512, 1000u, false,
                    text(String("password")), salt16, 64u,
                    String("ef5e6ba88af97573953e9061aaab2e825d37ef34f96d6253598999b4870af210678ac2a9c1f63b92892fc230eb347a87845e743dbecc0fa1ef909c220d0c38c3")))
                    return 3;
                // Empty password and embedded NUL bytes are used verbatim.
                if (!pb(k::crypto::MessageDigestAlgorithms::SHA256, 1000u, false,
                    text(String("")), salt16, 32u,
                    String("b88f67b6a828cb87ec03d16d8243f678544a017f2526f0e5e5b60a83369dde09")))
                    return 4;
                if (!pb(k::crypto::MessageDigestAlgorithms::SHA256, 1000u, false,
                    nulText(String("pass#word")), nulText(String("sa#ltsa#ltsa#ltsa#lt")), 32u,
                    String("7c725e8d9bddea9683f5c76217ff614bf9417bd326a74ee59f21fa677de648a0")))
                    return 5;
                return 0;
            } catch (e: k::crypto::CryptoException&) { return -1; }
        }
    )K"));
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

TEST_CASE("PBKDF2 RFC 6070 SHA-1 vectors need explicit compatibility",
          "[crypto][password-kdf][pbkdf2]") {
    auto jit = gen_jit_with_crypto(withPrelude(R"K(
        test() : int {
            try {
                sha1: String = k::crypto::MessageDigestAlgorithms::SHA1;
                pw: unsigned byte[]! = text(String("password"));
                salt: unsigned byte[]! = text(String("salt"));
                if (!pb(sha1, 1u, true, pw, salt, 20u,
                        String("0c60c80f961f0e71f3a9b524af6012062fe037a6"))) return 1;
                if (!pb(sha1, 2u, true, pw, salt, 20u,
                        String("ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957"))) return 2;
                if (!pb(sha1, 4096u, true, pw, salt, 20u,
                        String("4b007901b765489abead49d926f721d065a429c1"))) return 3;
                if (!pb(sha1, 4096u, true, text(String("passwordPASSWORDpassword")),
                        text(String("saltSALTsaltSALTsaltSALTsaltSALTsalt")), 25u,
                        String("3d2eec4fe41c849b80c8d83662c0e44a8b291a964cf2f07038"))) return 4;
                if (!pb(sha1, 4096u, true, nulText(String("pass#word")),
                        nulText(String("sa#lt")), 16u,
                        String("56fa6aa75548099dcc37d7f03425e0c3"))) return 5;
                if (!pb(sha1, 1u, true, text(String("")), text(String("")), 20u,
                        String("1e437a1c79d75be61e91141dae20affc4892cc99"))) return 6;
                // The same low-cost SHA-256 vector is rejected in Standard mode.
                e256: String = k::crypto::MessageDigestAlgorithms::SHA256;
                if (pbOutcome(e256, 1u, false, k::crypto::PasswordKdfLimits::defaults()) != 0)
                    return 7;
                if (pbOutcome(e256, 1u, true, k::crypto::PasswordKdfLimits::defaults()) != 1)
                    return 8;
                if (!pb(e256, 1u, true, pw, salt, 32u,
                        String("120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b")))
                    return 9;
                if (!pb(e256, 2u, true, pw, salt, 32u,
                        String("ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43")))
                    return 10;
                return 0;
            } catch (e: k::crypto::CryptoException&) { return -1; }
        }
    )K"));
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

TEST_CASE("scrypt RFC 7914 vectors", "[crypto][password-kdf][scrypt]") {
    auto jit = gen_jit_with_crypto(withPrelude(R"K(
        test() : int {
            try {
                if (!sc(16uL, 1u, 1u, text(String("")), text(String("")), 64u,
                    String("77d6576238657b203b19ca42c18a0497f16b4844e3074ae8dfdffa3fede21442fcd0069ded0948f8326a753a0fc81f17e8d3e0fb2e0d3628cf35e20c38d18906")))
                    return 1;
                if (!sc(1024uL, 8u, 16u, text(String("password")), text(String("NaCl")), 64u,
                    String("fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b3731622eaf30d92e22a3886ff109279d9830dac727afb94a83ee6d8360cbdfa2cc0640")))
                    return 2;
                if (!sc(16384uL, 8u, 1u, text(String("pleaseletmein")),
                    text(String("SodiumChloride")), 64u,
                    String("7023bdcb3afd7348461c06cd81fd38ebfda8fbba904f8e3ea9b543f6545da1f2d5432955613f0fcf62d49705242a9af9e61e85dc0d651e40dfcf017b45575887")))
                    return 3;
                // A prefix of the same derivation, to check output-length handling.
                if (!sc(1024uL, 8u, 16u, text(String("password")), text(String("NaCl")), 32u,
                    String("fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b373162")))
                    return 4;
                return 0;
            } catch (e: k::crypto::CryptoException&) { return -1; }
        }
    )K"));
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

TEST_CASE("Argon2id known answers or consistent unavailability",
          "[crypto][password-kdf][argon2id]") {
    auto jit = gen_jit_with_crypto(withPrelude(R"K(
        argon(m: unsigned int, t: unsigned int, p: unsigned int, password: const unsigned byte[],
              salt: const unsigned byte[], size: unsigned int, hex: const String&) : int {
            try {
                kdf: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Argon2id(
                    k::crypto::Argon2idOptions(m, t, p));
                if (!kdf) return 100;
                if (!matches(kdf.derive(password, salt, size), hex)) return 1;
                return 0;
            } catch (e: k::crypto::CryptoException&) { return -1; }
        }
        test() : int {
            r: int = argon(64u, 3u, 1u, text(String("password")), text(String("somesaltsomesalt")), 32u,
                String("6164c739a04e17de34a80bee65c6a58f4b8a240cbf5652f4a79e35ae02b7c616"));
            if (r != 0) return r;
            // Lanes differ from threads: four lanes, one thread, same result as the reference.
            r = argon(64u, 2u, 4u, nulText(String("pass#word")), text(String("somesalt")), 24u,
                String("6f76a543d967364ff19018dd5e3e53cba6994b1c624e840e"));
            if (r != 0) return r + 10;
            r = argon(8u, 1u, 1u, text(String("")), text(String("saltsaltsalt")), 16u,
                String("30e74741bf6de9cb19065bea96d50d21"));
            if (r != 0) return r + 20;
            // Unaligned requested memory (33 and 34 KiB) is used exactly as requested.
            r = argon(33u, 3u, 1u, text(String("password")), text(String("somesaltsomesalt")), 32u,
                String("a6445b9fc3bfde1e604ba946e424c588825ef5aa34d5c7a09f50223af5a34c98"));
            if (r != 0) return r + 30;
            r = argon(34u, 2u, 2u, text(String("password")), text(String("somesaltsomesalt")), 32u,
                String("f434e2e61c73da1d83c9a9593616d7a9b6513cf9ce0cbd8262c9784807984f72"));
            if (r != 0) return r + 40;
            return 0;
        }
    )K"));
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    const char *require = std::getenv("KLANG_TEST_REQUIRE_ARGON2ID");
    if (require && std::string(require) == "1")
        REQUIRE(argonAvailable());
    CHECK(test() == (argonAvailable() ? 0 : 100));
}

TEST_CASE("Password KDF rejects invalid parameters before availability or work",
          "[crypto][password-kdf][validation]") {
    auto jit = gen_jit_with_crypto(withPrelude(R"K(
        test() : int {
            d: k::crypto::PasswordKdfLimits = k::crypto::PasswordKdfLimits::defaults();
            sha256: String = k::crypto::MessageDigestAlgorithms::SHA256;
            // Argon2id: validated even when the algorithm is unavailable.
            if (argonOutcome(65536u, 0u, 1u, d) != 0) return 1;
            if (argonOutcome(65536u, 3u, 0u, d) != 0) return 2;
            if (argonOutcome(7u, 3u, 1u, d) != 0) return 3;
            if (argonOutcome(32u, 3u, 8u, d) != 0) return 4;
            // Unaligned memory is allowed and never rewritten.
            if (argonOutcome(66u, 3u, 1u, d) == 0) return 5;
            if (argonOutcome(33u, 3u, 1u, d) == 0) return 8;
            if (argonOutcome(0xffffffffu, 3u, 1u, d) != 0) return 6;
            if (argonOutcome(65536u, 3u, 0x1000000u, d) != 0) return 7;
            // scrypt
            if (scryptOutcome(0uL, 8u, 1u, d) != 0) return 10;
            if (scryptOutcome(1uL, 8u, 1u, d) != 0) return 11;
            if (scryptOutcome(1000uL, 8u, 1u, d) != 0) return 12;
            if (scryptOutcome(16uL, 0u, 1u, d) != 0) return 13;
            if (scryptOutcome(16uL, 1u, 0u, d) != 0) return 14;
            if (scryptOutcome(65536uL, 1u, 1u, d) != 0) return 15;
            if (scryptOutcome(16uL, 0x8000000u, 8u, d) != 0) return 16;
            if (scryptOutcome(16uL, 0xffffffffu, 0xffffffffu, d) != 0) return 17;
            if (scryptOutcome(0x4000000000000000uL, 8u, 1u, d) != 0) return 18;
            if (scryptOutcome(131072uL, 8u, 1u, d) != 1) return 19;
            // The OpenSSL backend also requires 128 * r * p <= INT_MAX; only that bound
            // rejects these, as memory and CPU ceilings are raised.
            big: k::crypto::PasswordKdfLimits =
                d.withMaxMemory(0x1000000000uL).withMaxCpuCost(0x10000000000uL);
            if (scryptOutcome(2uL, 1u, 16777216u, big) != 0) return 30;
            if (scryptOutcome(2uL, 1u, 16777215u, big) != 1) return 31;
            // PBKDF2
            if (pbOutcome(sha256, 0u, true, d) != 0) return 20;
            if (pbOutcome(sha256, 999u, false, d) != 0) return 21;
            if (pbOutcome(sha256, 1000u, false, d) != 1) return 22;
            if (pbOutcome(String("MD5"), 1000u, true, d) != 0) return 23;
            if (pbOutcome(String("MD5"), 1000u, false, d) != 0) return 24;
            if (pbOutcome(k::crypto::MessageDigestAlgorithms::SHA1, 1000u, false, d) != 0)
                return 25;
            if (pbOutcome(k::crypto::MessageDigestAlgorithms::SHA1, 1000u, true, d) != 1)
                return 26;
            if (pbOutcome(k::crypto::MessageDigestAlgorithms::SHA384, 1000u, false, d) != 0)
                return 27;
            if (pbOutcome(String("not-a-digest"), 1000u, false, d) != 0) return 28;
            if (pbOutcome(nulName(), 1000u, false, d) != 0) return 29;
            return 0;
        }
    )K"));
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

TEST_CASE("Password KDF resource ceilings are checked before allocation",
          "[crypto][password-kdf][limits]") {
    auto jit = gen_jit_with_crypto(withPrelude(R"K(
        test() : int {
            d: k::crypto::PasswordKdfLimits = k::crypto::PasswordKdfLimits::defaults();
            sha256: String = k::crypto::MessageDigestAlgorithms::SHA256;
            if (d.maxPasswordSize() != 1048576uL || d.maxSaltSize() != 1024uL ||
                d.maxOutputSize() != 1024uL || d.maxMemory() != 268435456uL ||
                d.maxThreads() != 1uL || d.maxCpuCost() != 20000000uL) return 1;
            c: k::crypto::PasswordKdfLimits = d.withMaxMemory(1024uL).withMaxCpuCost(5uL);
            if (c.maxMemory() != 1024uL || c.maxCpuCost() != 5uL ||
                c.maxPasswordSize() != 1048576uL) return 2;
            // Memory ceilings.
            if (argonOutcome(65536u, 3u, 1u, d.withMaxMemory(33554432uL)) != 0) return 3;
            if (scryptOutcome(131072uL, 8u, 1u, d.withMaxMemory(134217728uL)) != 0) return 4;
            // 128 * r * (N + p + 2) bytes of scrypt memory plus copies is accepted exactly.
            if (scryptOutcome(16uL, 1u, 1u, d.withMaxMemory(128uL * 19uL)) != 1) return 5;
            if (scryptOutcome(16uL, 1u, 1u, d.withMaxMemory(128uL * 19uL - 1uL)) != 0) return 6;
            // CPU ceilings.
            if (pbOutcome(sha256, 600000u, false, d.withMaxCpuCost(599999uL)) != 0) return 7;
            if (pbOutcome(sha256, 600000u, false, d.withMaxCpuCost(600000uL)) != 1) return 8;
            if (scryptOutcome(131072uL, 8u, 1u, d.withMaxCpuCost(1048575uL)) != 0) return 9;
            if (argonOutcome(65536u, 3u, 1u, d.withMaxCpuCost(196607uL)) != 0) return 10;
            if (scryptOutcome(16uL, 1u, 1u, d.withMaxThreads(0uL)) != 0) return 11;
            // Input and output ceilings are applied by derive before allocation.
            kdf: k::crypto::PasswordKdf! = limitedPb(
                d.withMaxPasswordSize(8uL).withMaxSaltSize(32uL).withMaxOutputSize(64uL)
                 .withMaxCpuCost(1500uL));
            if (!kdf) return 12;
            salt: unsigned byte[]! = text(String("saltsaltsaltsalt"));
            pw: unsigned byte[]! = text(String("password"));
            if (deriveOutcome(kdf, pw, salt, 32u) != 1) return 13;
            if (deriveOutcome(kdf, text(String("password1")), salt, 32u) != 0) return 14;
            if (deriveOutcome(kdf, pw, text(String("abcdefghijklmnopqrstuvwxyz0123456789")), 32u) != 0)
                return 15;
            if (deriveOutcome(kdf, pw, salt, 65u) != 0) return 16;
            if (deriveOutcome(kdf, pw, salt, 0xffffffffu) != 0) return 17;
            if (deriveOutcome(kdf, pw, salt, 0u) != 0) return 18;
            // Two SHA-256 output blocks at 1000 iterations exceed the 1500 CPU ceiling.
            if (deriveOutcome(kdf, pw, salt, 64u) != 0) return 19;
            // Standard PBKDF2 lower bounds on the salt and output sizes.
            if (deriveOutcome(kdf, pw, text(String("short")), 32u) != 0) return 20;
            if (deriveOutcome(kdf, pw, salt, 13u) != 0) return 21;
            // Argon2id needs a salt of at least eight bytes and four output bytes.
            ak: k::crypto::PasswordKdf! = quickArgon();
            if (ak) {
                if (deriveOutcome(ak, pw, text(String("salt")), 32u) != 0) return 22;
                if (deriveOutcome(ak, pw, salt, 3u) != 0) return 23;
            }
            return 0;
        }
    )K"));
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

TEST_CASE("Default password KDF profiles derive once", "[crypto][password-kdf][profiles]") {
    auto jit = gen_jit_with_crypto(withPrelude(R"K(
        test() : int {
            try {
                a: k::crypto::Argon2idOptions = k::crypto::Argon2idOptions::profileV1();
                s: k::crypto::ScryptOptions = k::crypto::ScryptOptions::profileV1();
                p: k::crypto::Pbkdf2Options = k::crypto::Pbkdf2Options::profileV1();
                if (a.memoryKiB() != 65536u || a.iterations() != 3u || a.lanes() != 1u) return 1;
                if (s.n() != 131072uL || s.r() != 8u || s.p() != 1u) return 2;
                if (p.iterations() != 600000u ||
                    p.validation() != k::crypto::Pbkdf2Validation::Standard) return 3;
                pw: unsigned byte[]! = text(String("password"));
                salt: unsigned byte[]! = text(String("saltsaltsaltsalt"));
                pbkdf: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Pbkdf2(
                    k::crypto::MessageDigestAlgorithms::SHA256, p);
                if (!pbkdf) return 4;
                if (!matches(pbkdf.derive(pw, salt, 32u),
                    String("3257cf76e56a9cc4e3afa561c3fd4daa6952b61e91c4e365955121042cfb94a2")))
                    return 5;
                sck: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Scrypt(s);
                if (!sck) return 6;
                if (!matches(sck.derive(pw, salt, 32u),
                    String("14026566acefa687948822a37612724bd3195e7d18862987d28fe02be8ce35b0")))
                    return 7;
                ark: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Argon2id(a);
                if (ark) {
                    if (!matches(ark.derive(pw, salt, 32u),
                        String("0da38a14b42c0a97db18714d0011c5c63cec962e19202b7cdfe8ead145435e54")))
                        return 8;
                }
                return 0;
            } catch (e: k::crypto::CryptoException&) { return -1; }
        }
    )K"));
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

TEST_CASE("Password KDF symmetric key derivation imports exact key sizes",
          "[crypto][password-kdf][symmetric]") {
    auto jit = gen_jit_with_crypto(withPrelude(R"K(
        test() : int {
            try {
                kdf: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Scrypt(
                    k::crypto::ScryptOptions(16uL, 1u, 1u));
                if (!kdf) return 1;
                pw: unsigned byte[]! = text(String("password"));
                salt: unsigned byte[]! = text(String("saltsaltsaltsalt"));
                c128: k::crypto::SymmetricCipher! = k::crypto::SymmetricCipher::AES128GCM();
                c192: k::crypto::SymmetricCipher! = k::crypto::SymmetricCipher::AES192GCM();
                c256: k::crypto::SymmetricCipher! = k::crypto::SymmetricCipher::AES256GCM();
                if (!c128 || !c192 || !c256) return 2;
                k128: k::crypto::SymmetricKey! = kdf.deriveSymmetricKey(pw, salt, c128);
                k192: k::crypto::SymmetricKey! = kdf.deriveSymmetricKey(pw, salt, c192);
                k256: k::crypto::SymmetricKey! = kdf.deriveSymmetricKey(pw, salt, c256);
                if (k128.keySize() != 16u || k192.keySize() != 24u || k256.keySize() != 32u)
                    return 3;
                return 0;
            } catch (e: k::crypto::CryptoException&) { return -1; }
        }
        limited() : int {
            try {
                kdf: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Pbkdf2(
                    k::crypto::MessageDigestAlgorithms::SHA256, k::crypto::Pbkdf2Options(1000u),
                    k::crypto::PasswordKdfLimits::defaults().withMaxOutputSize(16uL));
                c256: k::crypto::SymmetricCipher! = k::crypto::SymmetricCipher::AES256GCM();
                k: k::crypto::SymmetricKey! = kdf.deriveSymmetricKey(
                    text(String("password")), text(String("saltsaltsaltsalt")), c256);
                return 1;
            } catch (e: k::crypto::CryptoInvalidInputException&) { return 0; }
            catch (e: k::crypto::CryptoException&) { return 2; }
        }
    )K"));
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    auto limited = jit->lookup_symbol<int(*)()>("limited");
    REQUIRE(test);
    REQUIRE(limited);
    CHECK(test() == 0);
    CHECK(limited() == 0);
}

TEST_CASE("Password KDF supports concurrent derivations and a preexisting error queue",
          "[crypto][password-kdf][threads]") {
    auto jit = gen_jit_with_crypto(withPrelude(R"K(
        derive() : int {
            try {
                kdf: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Pbkdf2(
                    k::crypto::MessageDigestAlgorithms::SHA1,
                    k::crypto::Pbkdf2Options(4096u, k::crypto::Pbkdf2Validation::Compatibility));
                if (!kdf) return 2;
                if (!matches(kdf.derive(text(String("password")), text(String("salt")), 20u),
                    String("4b007901b765489abead49d926f721d065a429c1"))) return 1;
                return 0;
            } catch (e: k::crypto::CryptoException&) { return -1; }
        }
    )K"));
    REQUIRE(jit);
    auto derive = jit->lookup_symbol<int(*)()>("derive");
    REQUIRE(derive);

    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i)
        threads.emplace_back([&] {
            for (int n = 0; n < 8; ++n)
                if (derive() != 0) ++failures;
            OPENSSL_thread_stop();
        });
    for (auto &thread : threads) thread.join();
    CHECK(failures == 0);

    ERR_clear_error();
    ERR_raise(ERR_LIB_USER, 90);
    REQUIRE(ERR_set_mark() == 1);
    ERR_raise(ERR_LIB_USER, 91);
    const auto first = ERR_peek_error();
    const auto last = ERR_peek_last_error();
    CHECK(derive() == 0);
    CHECK(ERR_peek_error() == first);
    CHECK(ERR_peek_last_error() == last);
    CHECK(ERR_pop_to_mark() == 1);
    ERR_clear_error();
}

namespace {
using NativeNew = void *(*)(int, const unsigned char *, unsigned long, unsigned long,
                            unsigned long, int, unsigned long, unsigned long, unsigned long,
                            unsigned long, unsigned long, unsigned long, int *);
using NativeFree = void (*)(void *);
using NativeDerive = int (*)(const void *, const unsigned char *, unsigned long,
                             const unsigned char *, unsigned long, unsigned char *,
                             unsigned long);

struct AsyncWork {
    NativeNew make;
    NativeFree release;
    NativeDerive derive;
    void *handle;
    int deriveStatus = 0, createStatus = 0, invalidStatus = 0;
    bool createdNull = false;
    unsigned char output[20];
};

int asyncCaller(void *argument) {
    auto *w = *static_cast<AsyncWork **>(argument);
    const unsigned char sha1[] = "SHA-1";
    const unsigned char password[] = "password";
    const unsigned char salt[] = "salt";
    std::memset(w->output, 0xa5, sizeof(w->output));
    w->deriveStatus = w->derive(w->handle, password, 8, salt, 4, w->output, sizeof(w->output));
    void *created = w->make(3, sha1, 1, 0, 0, 1, 1048576, 1024, 1024, 268435456, 1,
                            ~0ul, &w->createStatus);
    w->createdNull = created == nullptr;
    if (created) w->release(created);
    void *invalid = w->make(3, sha1, 0, 0, 0, 1, 1048576, 1024, 1024, 268435456, 1,
                            ~0ul, &w->invalidStatus);
    if (invalid) w->release(invalid);
    return 1;
}
} // namespace

TEST_CASE("Password KDF rejects active OpenSSL async jobs", "[crypto][password-kdf][async]") {
    if (!ASYNC_is_capable()) SKIP("OpenSSL async jobs are unsupported on this platform");
    auto jit = gen_jit_with_crypto(prelude);
    REQUIRE(jit);
    auto make = reinterpret_cast<NativeNew>(dlsym(RTLD_DEFAULT, "__k_pwkdf_new"));
    auto release = reinterpret_cast<NativeFree>(dlsym(RTLD_DEFAULT, "__k_pwkdf_free"));
    auto derive = reinterpret_cast<NativeDerive>(dlsym(RTLD_DEFAULT, "__k_pwkdf_derive"));
    REQUIRE(make);
    REQUIRE(release);
    REQUIRE(derive);

    const unsigned char sha1[] = "SHA-1";
    const unsigned char password[] = "password";
    const unsigned char salt[] = "salt";
    int status = -100;
    std::unique_ptr<void, NativeFree> handle(
        make(3, sha1, 1, 0, 0, 1, 1048576, 1024, 1024, 268435456, 1, ~0ul, &status), release);
    REQUIRE(handle);
    REQUIRE(status == 0);
    unsigned char output[20];
    REQUIRE(derive(handle.get(), password, 8, salt, 4, output, sizeof(output)) == 0);
    CHECK(output[0] == 0x0c);

    AsyncWork work{make, release, derive, handle.get()};
    AsyncWork *argument = &work;
    std::unique_ptr<ASYNC_WAIT_CTX, decltype(&ASYNC_WAIT_CTX_free)> waitContext(
        ASYNC_WAIT_CTX_new(), ASYNC_WAIT_CTX_free);
    REQUIRE(waitContext);
    ASYNC_JOB *job = nullptr;
    int result = -1;
    REQUIRE(ASYNC_start_job(&job, waitContext.get(), &result, asyncCaller, &argument,
                            sizeof(argument)) == ASYNC_FINISH);
    CHECK(result == 1);
    CHECK(work.deriveStatus == -3);
    CHECK(work.createdNull);
    CHECK(work.createStatus == -3);
    CHECK(work.invalidStatus == -1);
    for (unsigned char byte : work.output) CHECK(byte == 0);
    CHECK(derive(handle.get(), password, 8, salt, 4, output, sizeof(output)) == 0);
    CHECK(output[0] == 0x0c);
    ERR_clear_error();
}

TEST_CASE("PBKDF2 rejects overflowing native output block counts before allocation",
          "[crypto][password-kdf][pbkdf2]") {
    auto jit = gen_jit_with_crypto(prelude);
    REQUIRE(jit);
    auto make = reinterpret_cast<NativeNew>(dlsym(RTLD_DEFAULT, "__k_pwkdf_new"));
    auto release = reinterpret_cast<NativeFree>(dlsym(RTLD_DEFAULT, "__k_pwkdf_free"));
    using NativeCheck = int (*)(const void *, unsigned long, unsigned long, unsigned long);
    auto check = reinterpret_cast<NativeCheck>(dlsym(RTLD_DEFAULT, "__k_pwkdf_check"));
    REQUIRE(make);
    REQUIRE(release);
    REQUIRE(check);
    const unsigned char digest[] = "SHA-256";
    const auto maximum = std::numeric_limits<unsigned long>::max();
    int status = -100;
    std::unique_ptr<void, NativeFree> handle(
        make(3, digest, 1, 0, 0, 1, maximum, maximum, maximum, maximum, 1,
             maximum, &status), release);
    REQUIRE(handle);
    REQUIRE(status == 0);
    CHECK(check(handle.get(), 0, 0, 32) == 0);
    CHECK(check(handle.get(), 0, 0, maximum) == -1);
}

TEST_CASE("Password KDF descriptor exposes read-only metadata",
          "[crypto][password-kdf][descriptor]") {
    auto jit = gen_jit_with_crypto(withPrelude(R"K(
        wrongAlgorithm(kdf: const k::crypto::PasswordKdf&, which: int) : bool {
            try {
                if (which == 0) { o: k::crypto::Argon2idOptions = kdf.argon2idOptions(); }
                else if (which == 1) { o: k::crypto::ScryptOptions = kdf.scryptOptions(); }
                else if (which == 2) { o: k::crypto::Pbkdf2Options = kdf.pbkdf2Options(); }
                else { d: String = kdf.digestAlgorithm(); }
                return false;
            } catch (e: k::crypto::CryptoInvalidInputException&) { return true; }
            catch (e: k::crypto::CryptoException&) { return false; }
        }
        test() : int {
            try {
                limits: k::crypto::PasswordKdfLimits =
                    k::crypto::PasswordKdfLimits::defaults().withMaxOutputSize(64uL);
                sc: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Scrypt(
                    k::crypto::ScryptOptions(16uL, 2u, 3u), limits);
                if (!sc) return 1;
                if (sc.algorithm() != k::crypto::PasswordKdfAlgorithm::Scrypt) return 2;
                if (sc.version() != 0u) return 3;
                so: k::crypto::ScryptOptions = sc.scryptOptions();
                if (so.n() != 16uL || so.r() != 2u || so.p() != 3u) return 4;
                if (sc.limits().maxOutputSize() != 64uL) return 5;
                if (!wrongAlgorithm(sc, 0) || !wrongAlgorithm(sc, 2) || !wrongAlgorithm(sc, 3))
                    return 6;

                pb: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Pbkdf2(
                    k::crypto::MessageDigestAlgorithms::SHA1,
                    k::crypto::Pbkdf2Options(7u, k::crypto::Pbkdf2Validation::Compatibility));
                if (!pb) return 10;
                if (pb.algorithm() != k::crypto::PasswordKdfAlgorithm::Pbkdf2) return 11;
                if (pb.digestAlgorithm() != k::crypto::MessageDigestAlgorithms::SHA1) return 12;
                po: k::crypto::Pbkdf2Options = pb.pbkdf2Options();
                if (po.iterations() != 7u ||
                    po.validation() != k::crypto::Pbkdf2Validation::Compatibility) return 13;
                if (!wrongAlgorithm(pb, 0) || !wrongAlgorithm(pb, 1)) return 14;
                stdk: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Pbkdf2(
                    k::crypto::MessageDigestAlgorithms::SHA256, k::crypto::Pbkdf2Options(1000u));
                if (!stdk) return 15;
                if (stdk.pbkdf2Options().validation() != k::crypto::Pbkdf2Validation::Standard)
                    return 16;
                if (stdk.limits().maxCpuCost() != 20000000uL) return 17;

                ar: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Argon2id(
                    k::crypto::Argon2idOptions(33u, 3u, 1u));
                if (ar) {
                    if (ar.algorithm() != k::crypto::PasswordKdfAlgorithm::Argon2id) return 20;
                    if (ar.version() != 19u) return 21;
                    ao: k::crypto::Argon2idOptions = ar.argon2idOptions();
                    if (ao.memoryKiB() != 33u || ao.iterations() != 3u || ao.lanes() != 1u)
                        return 22;
                    if (!wrongAlgorithm(ar, 1) || !wrongAlgorithm(ar, 2) || !wrongAlgorithm(ar, 3))
                        return 23;
                }
                return 0;
            } catch (e: k::crypto::CryptoException&) { return -1; }
        }
    )K"));
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

TEST_CASE("Password KDF shares one native descriptor between threads and survives provider loss",
          "[crypto][password-kdf][threads][provider]") {
    auto jit = gen_jit_with_crypto(prelude);
    REQUIRE(jit);
    auto make = reinterpret_cast<NativeNew>(dlsym(RTLD_DEFAULT, "__k_pwkdf_new"));
    auto release = reinterpret_cast<NativeFree>(dlsym(RTLD_DEFAULT, "__k_pwkdf_free"));
    auto derive = reinterpret_cast<NativeDerive>(dlsym(RTLD_DEFAULT, "__k_pwkdf_derive"));
    REQUIRE(make);
    REQUIRE(release);
    REQUIRE(derive);

    const unsigned char sha1[] = "SHA-1";
    const unsigned char password[] = "password";
    const unsigned char salt[] = "salt";
    int status = -100;
    std::unique_ptr<void, NativeFree> handle(
        make(3, sha1, 4096, 0, 0, 1, 1048576, 1024, 1024, 268435456, 1, ~0ul, &status), release);
    REQUIRE(handle);
    REQUIRE(status == 0);

    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i)
        threads.emplace_back([&] {
            for (int n = 0; n < 8; ++n) {
                unsigned char out[20];
                if (derive(handle.get(), password, 8, salt, 4, out, sizeof(out)) != 0 ||
                    out[0] != 0x4b || out[19] != 0xc1)
                    ++failures;
            }
            OPENSSL_thread_stop();
        });
    for (auto &thread : threads) thread.join();
    CHECK(failures == 0);

    // Derivation fetches methods per call: a restrictive default policy installed
    // afterwards makes it fail as an operational error and wipe the output.
    REQUIRE(EVP_set_default_properties(nullptr, "provider=nonexistent") == 1);
    unsigned char out[20];
    std::memset(out, 0xa5, sizeof(out));
    const int denied = derive(handle.get(), password, 8, salt, 4, out, sizeof(out));
    EVP_set_default_properties(nullptr, "");
    ERR_clear_error();
    CHECK(denied == -3);
    for (unsigned char byte : out) CHECK(byte == 0);
    CHECK(derive(handle.get(), password, 8, salt, 4, out, sizeof(out)) == 0);
}

TEST_CASE("Password KDF guide snippets compile and run", "[crypto][password-kdf][guide]") {
    auto jit = gen_jit_with_crypto(withPrelude(R"K(
passwordSalt() : unsigned byte[]! throws(k::crypto::CryptoException) {
    random: k::crypto::SecureRandom;
    return random.bytesCrypto(16u);
}

passwordAesKey(password: const unsigned byte[], salt: const unsigned byte[])
        : k::crypto::SymmetricKey! throws(k::crypto::CryptoException) {
    options: k::crypto::Argon2idOptions =
        k::crypto::Argon2idOptions::profileV1();
    kdf: k::crypto::PasswordKdf! = k::crypto::PasswordKdf::Argon2id(options);
    cipher: k::crypto::SymmetricCipher! =
        k::crypto::SymmetricCipher::AES256GCM();
    if (kdf == null || cipher == null) return null;
    return kdf.deriveSymmetricKey(password, salt, cipher);
}

guide() : int {
    try {
        salt: unsigned byte[]! = passwordSalt();
        if (salt.size != 16u) return 1;
        other: unsigned byte[]! = passwordSalt();
        if (other.size != 16u || equal(salt, other)) return 2;
        key: k::crypto::SymmetricKey! = passwordAesKey(text(String("password")), salt);
        if (key == null) return 100;
        if (key.keySize() != 32u) return 3;
        return 0;
    } catch (e: k::crypto::CryptoException&) { return -1; }
}
    )K"));
    REQUIRE(jit);
    auto guide = jit->lookup_symbol<int(*)()>("guide");
    REQUIRE(guide);
    CHECK(guide() == (argonAvailable() ? 0 : 100));
}
