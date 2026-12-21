/*
 * K Language crypto secret key records and configuration descriptor tests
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

namespace {

constexpr auto prelude = R"K(
    module __serialization_secret_test__;
    import k::crypto;

    // String::toUtf8() includes the terminating NUL, which a JSON document must not carry.
    utf(text: const String&) : unsigned byte[]! {
        enc: unsigned byte[]! = text.toUtf8();
        n: unsigned int = enc.size - 1u;
        out: unsigned byte[]! = new unsigned byte[n];
        i: unsigned int = 0u;
        while (i < n) { out[i] = enc[i]; i = i + 1u; }
        delete enc;
        return out;
    }
    bytes(n: unsigned int, seed: unsigned byte) : unsigned byte[]! {
        b: unsigned byte[]! = new unsigned byte[n];
        i: unsigned int = 0u;
        while (i < n) { b[i] = seed; ++i; }
        return b;
    }
    withPw(text: const String&) : EncryptionInputs! {
        i: EncryptionInputs! = new EncryptionInputs();
        i.setPassword(SecretBytes::utf8(text));
        return i;
    }
    opts() : JweEncryptOptions! {
        o: JweEncryptOptions! = new JweEncryptOptions(JweAlgorithm::Pbes2Hs512A256Kw);
        o.setIterations(1000uL);
        return o;
    }

    class PasswordCallback : public EncryptionInputCallback {
    public:
        calls: int;
        PasswordCallback() : calls(0) {}
        override resolve(request: const EncryptionInputRequest&) : EncryptionInputResult! throws(CryptoException) {
            calls = calls + 1;
            if (request.kind() != EncryptionInputKind::Password)
                return EncryptionInputResult::notProvided();
            return EncryptionInputResult::provided(SecretBytes::utf8(String("pw")));
        }
    }

    // 1 callback-only HMAC record round trip, 2 callback-only PRK record round trip,
    // 4 neither callback nor inputs: missing input (not a clear fallback),
    // 8 malformed JWE rejected without calling the callback, 16 callback-only symmetric record
    callbackOnlyTest() : int {
        result: int = 0;
        try {
            hmac: HmacKey! = HmacKey::fromBytes(bytes(12u, 2));
            cb: PasswordCallback! = new PasswordCallback();
            enc: unsigned byte[]! = SecretKeySerialization::exportHmacRecordEncrypted(hmac, opts(), cb);
            if (SecretKeySerialization::loadHmacRecordEncrypted(enc, new JweLoadOptions(), cb).keySize() == 12u)
                result = result | 1;
            hkdf: Hkdf! = Hkdf::SHA256();
            prk: HkdfPrk! = hkdf.extract(bytes(8u, 1));
            penc: unsigned byte[]! = SecretKeySerialization::exportPrkRecordEncrypted(prk, opts(), cb);
            if (SecretKeySerialization::loadPrkRecordEncrypted(penc, hkdf, new JweLoadOptions(), cb).keySize() == 32u)
                result = result | 2;
            try {
                SecretKeySerialization::exportHmacRecordEncrypted(hmac, opts());
            } catch (m: CryptoMissingInputException&) { result = result | 4; }
            fresh: PasswordCallback! = new PasswordCallback();
            try {
                SecretKeySerialization::loadHmacRecordEncrypted(bytes(10u, 65), new JweLoadOptions(), fresh);
            } catch (e: CryptoMalformedInputException&) { if (fresh.calls == 0) result = result | 8; }
            cipher: SymmetricCipher! = SymmetricCipher::AES256GCM();
            key: SymmetricKey! = cipher.generateKey();
            senc: unsigned byte[]! = SecretKeySerialization::exportSymmetricRecordEncrypted(key, cipher, false, opts(), cb);
            if (SecretKeySerialization::loadSymmetricRecordEncrypted(senc, cipher, new JweLoadOptions(), cb).keySize() == 32u)
                result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 symmetric record with cipher metadata, 2 cipher recovered from record, 4 wrong cipher mismatch,
    // 8 encrypted symmetric record, 16 raw round trip, 32 wrong-password authentication failure
    symmetricTest() : int {
        result: int = 0;
        policy: CryptoLoadPolicy = CryptoLoadPolicy::defaults();
        try {
            cipher: SymmetricCipher! = SymmetricCipher::AES256GCM();
            key: SymmetricKey! = cipher.generateKey();
            rec: SecretBytes! = SecretKeySerialization::exportSymmetricRecord(key, cipher, true);
            back: SymmetricKey! = SecretKeySerialization::loadSymmetricRecord(rec.copyBytes(), cipher, policy);
            if (SecretKeySerialization::exportRaw(back).equals(SecretKeySerialization::exportRaw(key)))
                result = result | 1;
            rc: SymmetricCipher! = SecretKeySerialization::symmetricRecordCipher(rec.copyBytes(), policy);
            if (rc.keyBits() == 256u && rc.mode() == cipher.mode()) result = result | 2;
            try {
                SecretKeySerialization::loadSymmetricRecord(rec.copyBytes(), SymmetricCipher::AES128GCM(), policy);
            } catch (m: CryptoKeyMismatchException&) { result = result | 4; }
            enc: unsigned byte[]! = SecretKeySerialization::exportSymmetricRecordEncrypted(key, cipher, true,
                opts(), withPw(String("pw")));
            if (SecretKeySerialization::exportRaw(SecretKeySerialization::loadSymmetricRecordEncrypted(
                    enc, cipher, new JweLoadOptions(), withPw(String("pw")))).equals(SecretKeySerialization::exportRaw(key)))
                result = result | 8;
            raw: SecretBytes! = SecretKeySerialization::exportRaw(key);
            if (SecretKeySerialization::exportRaw(SecretKeySerialization::loadSymmetricRaw(cipher, raw)).equals(raw))
                result = result | 16;
            try {
                SecretKeySerialization::loadSymmetricRecordEncrypted(enc, cipher, new JweLoadOptions(), withPw(String("no")));
            } catch (a: CryptoAuthenticationException&) { result = result | 32; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 HMAC record, 2 empty HMAC record, 4 encrypted HMAC record, 8 PRK record with trusted Hkdf,
    // 16 PRK record digest from document, 32 PRK digest mismatch, 64 encrypted PRK,
    // 128 record kind mismatch (HMAC record loaded as PRK)
    hmacPrkTest() : int {
        result: int = 0;
        policy: CryptoLoadPolicy = CryptoLoadPolicy::defaults();
        try {
            hmac: HmacKey! = HmacKey::fromBytes(bytes(20u, 6));
            rec: SecretBytes! = SecretKeySerialization::exportHmacRecord(hmac);
            if (SecretKeySerialization::exportRaw(SecretKeySerialization::loadHmacRecord(rec.copyBytes(), policy))
                    .equals(SecretKeySerialization::exportRaw(hmac))) result = result | 1;
            empty: HmacKey! = HmacKey::fromBytes(new unsigned byte[0]);
            erec: SecretBytes! = SecretKeySerialization::exportHmacRecord(empty);
            if (SecretKeySerialization::loadHmacRecord(erec.copyBytes(), policy).keySize() == 0u) result = result | 2;
            enc: unsigned byte[]! = SecretKeySerialization::exportHmacRecordEncrypted(hmac, opts(), withPw(String("pw")));
            if (SecretKeySerialization::loadHmacRecordEncrypted(enc, new JweLoadOptions(), withPw(String("pw"))).keySize() == 20u)
                result = result | 4;
            hkdf: Hkdf! = Hkdf::SHA256();
            prk: HkdfPrk! = hkdf.extract(bytes(16u, 1));
            prec: SecretBytes! = SecretKeySerialization::exportPrkRecord(prk);
            if (SecretKeySerialization::loadPrkRecord(prec.copyBytes(), hkdf, policy).keySize() == 32u) result = result | 8;
            if (SecretKeySerialization::loadPrkRecord(prec.copyBytes(), policy).algorithm() == hkdf.algorithm())
                result = result | 16;
            try {
                SecretKeySerialization::loadPrkRecord(prec.copyBytes(), Hkdf::SHA512(), policy);
            } catch (m: CryptoKeyMismatchException&) { result = result | 32; }
            penc: unsigned byte[]! = SecretKeySerialization::exportPrkRecordEncrypted(prk, opts(), withPw(String("pw")));
            if (SecretKeySerialization::loadPrkRecordEncrypted(penc, hkdf, new JweLoadOptions(), withPw(String("pw"))).keySize() == 32u)
                result = result | 64;
            try {
                SecretKeySerialization::loadPrkRecord(rec.copyBytes(), hkdf, policy);
            } catch (m: CryptoKeyMismatchException&) { result = result | 128; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 Hkdf descriptor, 2 argon2id, 4 scrypt, 8 pbkdf2, 16 cipher descriptor,
    // 32 document limits cannot relax local limits, 64 malformed/unknown schema rejected,
    // 128 wrong descriptor kind
    // Bit 2 (Argon2id round trip) or, when the provider lacks Argon2id, bit 256 (unsupported on load).
    argon2idAvailable() : int {
        try {
            a: PasswordKdf! = PasswordKdf::Argon2id(Argon2idOptions(64u, 1u, 1u));
            return a != null ? 1 : 0;
        } catch (x: CryptoException&) { return -1; }
    }

    configTest() : int {
        result: int = 0;
        policy: CryptoLoadPolicy = CryptoLoadPolicy::defaults();
        try {
            src: Hkdf! = Hkdf::SHA512();
            if (src == null) return -2;
            h: Hkdf! = CryptoConfigurationSerialization::loadHkdf(
                CryptoConfigurationSerialization::exportHkdf(src), policy);
            if (h == null) return -3;
            if (h.algorithm() == Hkdf::SHA512().algorithm()) result = result | 1;
            a: PasswordKdf! = PasswordKdf::Argon2id(Argon2idOptions(64u, 1u, 1u));
            if (a != null) {
                ar: PasswordKdf! = CryptoConfigurationSerialization::loadPasswordKdf(
                    CryptoConfigurationSerialization::exportPasswordKdf(a), policy);
                if (ar.algorithm() == PasswordKdfAlgorithm::Argon2id && ar.argon2idOptions().memoryKiB() == 64u)
                    result = result | 2;
            } else {
                // Optional provider without Argon2id: a well-formed descriptor must be reported unsupported.
                try {
                    CryptoConfigurationSerialization::loadPasswordKdf(utf(String("{\"format\":\"k.crypto.configuration\",\"version\":1,\"kind\":\"password-kdf\",\"parameters\":{\"algorithm\":\"argon2id\",\"version\":19,\"memoryKiB\":64,\"iterations\":1,\"lanes\":1}}")), policy);
                } catch (u: CryptoUnsupportedException&) { result = result | 256; }
            }
            s: PasswordKdf! = PasswordKdf::Scrypt(ScryptOptions(1024uL, 8u, 1u));
            if (s == null) return -5;
            sr: PasswordKdf! = CryptoConfigurationSerialization::loadPasswordKdf(
                CryptoConfigurationSerialization::exportPasswordKdf(s), policy);
            if (sr.scryptOptions().n() == 1024uL) result = result | 4;
            p: PasswordKdf! = PasswordKdf::Pbkdf2(MessageDigestAlgorithms::SHA256, Pbkdf2Options(2000u));
            if (p == null) return -6;
            pr: PasswordKdf! = CryptoConfigurationSerialization::loadPasswordKdf(
                CryptoConfigurationSerialization::exportPasswordKdf(p), policy);
            if (pr.pbkdf2Options().iterations() == 2000u) result = result | 8;
            c: SymmetricCipher! = SymmetricCipher::AES192GCM();
            if (c == null) return -7;
            cr: SymmetricCipher! = CryptoConfigurationSerialization::loadSymmetricCipher(
                CryptoConfigurationSerialization::exportSymmetricCipher(c), policy);
            if (cr.keyBits() == 192u && cr.mode() == c.mode()) result = result | 16;
            loose: PasswordKdf! = PasswordKdf::Pbkdf2(MessageDigestAlgorithms::SHA256, Pbkdf2Options(2000u),
                PasswordKdfLimits::defaults().withMaxPasswordSize(1000uL));
            if (loose == null) return -8;
            tightLocal: PasswordKdfLimits = PasswordKdfLimits::defaults().withMaxPasswordSize(10uL);
            lim: PasswordKdf! = CryptoConfigurationSerialization::loadPasswordKdf(
                CryptoConfigurationSerialization::exportPasswordKdf(loose), tightLocal, policy);
            if (lim.limits().maxPasswordSize() == 10uL) result = result | 32;
            try {
                CryptoConfigurationSerialization::loadHkdf(utf(String("{\"format\":\"k.crypto.configuration\"}")), policy);
            } catch (m: CryptoMalformedInputException&) { result = result | 64; }
            try {
                CryptoConfigurationSerialization::loadSymmetricCipher(
                    CryptoConfigurationSerialization::exportHkdf(Hkdf::SHA256()), policy);
            } catch (k: CryptoKeyMismatchException&) { result = result | 128; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
)K";

int run(const char* name) {
    auto jit = gen_jit_with_crypto(prelude);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>(name);
    REQUIRE(fn);
    return fn();
}

}  // namespace

TEST_CASE("Symmetric key records raw, clear and encrypted", "[crypto][serialization][secret]") {
    CHECK(run("symmetricTest") == 63);
}

TEST_CASE("HMAC (including empty) and HKDF PRK records", "[crypto][serialization][secret]") {
    CHECK(run("hmacPrkTest") == 255);
}

TEST_CASE("Callback-only and missing-input secret record forms", "[crypto][serialization][secret]") {
    CHECK(run("callbackOnlyTest") == 31);
}

TEST_CASE("Configuration descriptors for Hkdf, PasswordKdf and SymmetricCipher",
          "[crypto][serialization][secret]") {
    int argon = run("argon2idAvailable");
    REQUIRE(argon >= 0);
    CHECK(run("configTest") == (argon == 1 ? 255 : 253 + 256));
}
