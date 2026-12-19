/*
 * K Language crypto JOSE (JWK, JWK Set, JWE, AES key wrap) integration tests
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
    module __serialization_jose_test__;
    import k::crypto;

    msg() : unsigned byte[]! {
        m: unsigned byte[]! = new unsigned byte[5];
        m[0u] = 1; m[1u] = 2; m[2u] = 3; m[3u] = 4; m[4u] = 5;
        return m;
    }
    bytes(n: unsigned int, seed: unsigned byte) : unsigned byte[]! {
        b: unsigned byte[]! = new unsigned byte[n];
        i: unsigned int = 0u;
        while (i < n) { b[i] = seed; ++i; }
        return b;
    }
    pw(text: const String&) : SecretBytes! { return SecretBytes::utf8(text); }
    withPw(text: const String&) : EncryptionInputs! {
        i: EncryptionInputs! = new EncryptionInputs();
        i.setPassword(pw(text));
        return i;
    }
    pbes(kid: const String&) : JweEncryptOptions! {
        o: JweEncryptOptions! = new JweEncryptOptions(JweAlgorithm::Pbes2Hs512A256Kw);
        o.setIterations(1000uL);
        o.setKeyId(kid);
        return o;
    }

    class CountingCallback : public EncryptionInputCallback {
    public:
        calls: int;
        mode: int; // 0 provide "secret", 1 not provided, 2 cancel, 3 provide empty
        CountingCallback(m: int) : calls(0), mode(m) {}
        override resolve(request: const EncryptionInputRequest&) : EncryptionInputResult! throws(CryptoException) {
            calls = calls + 1;
            if (mode == 1) return EncryptionInputResult::notProvided();
            if (mode == 2) return EncryptionInputResult::cancelled();
            if (request.kind() != EncryptionInputKind::Password)
                return EncryptionInputResult::notProvided();
            if (mode == 3) return EncryptionInputResult::provided(SecretBytes::empty());
            return EncryptionInputResult::provided(SecretBytes::utf8(String("secret")));
        }
    }

    // 1 PBES2 compact round trip, 2 flattened round trip, 4 inspect metadata,
    // 8 wrong password authentication failure, 16 downgrade rejected before callback,
    // 32 empty password valid and distinct from absent, 64 callback provides password,
    // 128 cancelled callback, 256 out-of-range iterations rejected before callback
    jweTest() : int {
        result: int = 0;
        try {
            opt: JweEncryptOptions! = pbes(String("k1"));
            inputs: EncryptionInputs! = withPw(String("secret"));
            jwe: unsigned byte[]! = JweSerialization::encrypt(msg(), opt, inputs);
            plain: SecretBytes! = JweSerialization::decrypt(jwe, new JweLoadOptions(), inputs);
            if (plain.equals(SecretBytes::copyOf(msg()))) result = result | 1;
            opt.setForm(JweForm::Flattened);
            flat: unsigned byte[]! = JweSerialization::encrypt(msg(), opt, inputs);
            if (JweSerialization::decrypt(flat, new JweLoadOptions(), inputs).equals(SecretBytes::copyOf(msg())))
                result = result | 2;
            info: JweInfo! = JweSerialization::inspect(flat, new JweLoadOptions());
            if (info.algorithm() == JweAlgorithm::Pbes2Hs512A256Kw && info.form() == JweForm::Flattened
                && info.iterations() == 1000uL && info.keyId() == String("k1")) result = result | 4;
            try {
                JweSerialization::decrypt(jwe, new JweLoadOptions(), withPw(String("other")));
            } catch (a: CryptoAuthenticationException&) { result = result | 8; }
            cb: CountingCallback! = new CountingCallback(0);
            try {
                JweSerialization::decrypt(jwe, (new JweLoadOptions()).requireAlgorithm(JweAlgorithm::A256Kw), cb);
            } catch (m: CryptoKeyMismatchException&) { if (cb.calls == 0) result = result | 16; }
            empty: EncryptionInputs! = new EncryptionInputs();
            empty.setPassword(SecretBytes::empty());
            ejwe: unsigned byte[]! = JweSerialization::encrypt(msg(), opt, empty);
            if (JweSerialization::decrypt(ejwe, new JweLoadOptions(), empty).equals(SecretBytes::copyOf(msg())))
                result = result | 32;
            if (JweSerialization::decrypt(jwe, new JweLoadOptions(), cb).equals(SecretBytes::copyOf(msg())))
                result = result | 64;
            try {
                JweSerialization::decrypt(jwe, new JweLoadOptions(), new CountingCallback(2));
            } catch (c: CryptoInputCancelledException&) { result = result | 128; }
            cb2: CountingCallback! = new CountingCallback(0);
            try {
                JweSerialization::encrypt(msg(), (new JweEncryptOptions(JweAlgorithm::Pbes2Hs512A256Kw)).setIterations(10uL), cb2);
            } catch (l: CryptoLimitException&) { if (cb2.calls == 0) result = result | 256; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 dir round trip, 2 A256KW round trip, 4 wrong dir key size rejected,
    // 8 A256KW wrong key authentication failure, 16 dir/A256KW inspect
    jweKeyTest() : int {
        result: int = 0;
        try {
            dirIn: EncryptionInputs! = new EncryptionInputs();
            dirIn.set(EncryptionInputKind::ContentKey, SecretBytes::copyOf(bytes(32u, 7)));
            dir: unsigned byte[]! = JweSerialization::encrypt(msg(), new JweEncryptOptions(JweAlgorithm::Dir), dirIn);
            if (JweSerialization::decrypt(dir, new JweLoadOptions(), dirIn).equals(SecretBytes::copyOf(msg())))
                result = result | 1;
            kwIn: EncryptionInputs! = new EncryptionInputs();
            kwIn.set(EncryptionInputKind::KeyEncryptionKey, SecretBytes::copyOf(bytes(32u, 9)));
            kw: unsigned byte[]! = JweSerialization::encrypt(msg(),
                (new JweEncryptOptions(JweAlgorithm::A256Kw)).setForm(JweForm::Flattened), kwIn);
            if (JweSerialization::decrypt(kw, new JweLoadOptions(), kwIn).equals(SecretBytes::copyOf(msg())))
                result = result | 2;
            bad: EncryptionInputs! = new EncryptionInputs();
            bad.set(EncryptionInputKind::ContentKey, SecretBytes::copyOf(bytes(16u, 7)));
            try {
                JweSerialization::encrypt(msg(), new JweEncryptOptions(JweAlgorithm::Dir), bad);
            } catch (i: CryptoInvalidInputException&) { result = result | 4; }
            other: EncryptionInputs! = new EncryptionInputs();
            other.set(EncryptionInputKind::KeyEncryptionKey, SecretBytes::copyOf(bytes(32u, 1)));
            try {
                JweSerialization::decrypt(kw, new JweLoadOptions(), other);
            } catch (a: CryptoAuthenticationException&) { result = result | 8; }
            if (JweSerialization::inspect(dir, new JweLoadOptions()).algorithm() == JweAlgorithm::Dir &&
                JweSerialization::inspect(kw, new JweLoadOptions()).algorithm() == JweAlgorithm::A256Kw)
                result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 Ed25519 public JWK round trip, 2 EC private JWK round trip and public half,
    // 4 RSA public, 8 X25519 keypair, 16 public loader rejects private JWK,
    // 32 private loader rejects public JWK, 64 encrypted private JWK, 128 oct JWK round trip,
    // 256 keyType/keyId peek
    jwkTest() : int {
        result: int = 0;
        policy: CryptoLoadPolicy = CryptoLoadPolicy::defaults();
        try {
            ed: EdKeyPair! = EdKeyPair::ed25519();
            pubJwk: unsigned byte[]! = JsonWebKeySerialization::exportPublic(ed.publicKey(), String("ed"));
            loaded: EdPublicKey! = JsonWebKeySerialization::loadEdPublic(pubJwk, policy);
            if (EdDsa::verify(loaded, msg(), EdDsa::sign(ed.privateKey(), msg()))) result = result | 1;
            if (JsonWebKeySerialization::keyType(pubJwk, policy) == JwkKeyType::Okp &&
                JsonWebKeySerialization::keyId(pubJwk, policy) == String("ed")) result = result | 256;

            ec: EcKeyPair! = EcKeyPair::P256();
            priv: SecretBytes! = JsonWebKeySerialization::exportPrivateUnencrypted(ec.privateKey());
            ecLoaded: EcKeyPair! = JsonWebKeySerialization::loadEcKeyPair(priv.copyBytes(), policy);
            half: PublicKey! = JsonWebKeySerialization::loadPublicOf(priv.copyBytes(), policy);
            if (ecLoaded != null && half != null) result = result | 2;

            rsa: RsaKeyPair! = RsaKeyPair::generate(2048u);
            if (JsonWebKeySerialization::loadRsaPublic(
                    JsonWebKeySerialization::exportPublic(rsa.publicKey()), policy) != null) result = result | 4;

            x: XKeyPair! = XKeyPair::x25519();
            xp: SecretBytes! = JsonWebKeySerialization::exportPrivateUnencrypted(x.privateKey());
            if (JsonWebKeySerialization::loadXKeyPair(xp.copyBytes(), policy) != null) result = result | 8;

            try {
                JsonWebKeySerialization::loadPublic(priv.copyBytes(), policy);
            } catch (m: CryptoKeyMismatchException&) { result = result | 16; }
            try {
                JsonWebKeySerialization::loadPrivate(pubJwk, policy);
            } catch (m: CryptoKeyMismatchException&) { result = result | 32; }

            enc: unsigned byte[]! = JsonWebKeySerialization::exportPrivateEncrypted(ec.privateKey(), String("k"),
                pbes(String("")), withPw(String("secret")));
            if (JsonWebKeySerialization::loadEcKeyPairEncrypted(enc, new JweLoadOptions(), withPw(String("secret")),
                    new NoEncryptionInputCallback()) != null) result = result | 64;

            oct: SecretBytes! = SecretBytes::copyOf(bytes(20u, 3));
            octJwk: SecretBytes! = JsonWebKeySerialization::exportSecretUnencrypted(oct, String("o"));
            if (JsonWebKeySerialization::loadSecret(octJwk.copyBytes(), policy).equals(oct)) result = result | 128;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 builder count, 2 public set round trip, 4 private set with oct, 8 public export with oct rejected,
    // 16 accessors, 32 out-of-range index, 64 encrypted set round trip, 128 maxEntries limit
    jwksTest() : int {
        result: int = 0;
        policy: CryptoLoadPolicy = CryptoLoadPolicy::defaults();
        try {
            ed: EdKeyPair! = EdKeyPair::ed25519();
            ec: EcKeyPair! = EcKeyPair::P256();
            b: JsonWebKeySetBuilder! = JsonWebKeySetBuilder::create();
            b.addPublic(ed.publicKey(), String("a"));
            b.addPrivate(ec.privateKey(), String("b"));
            if (b.count() == 2u) result = result | 1;
            set: JsonWebKeySet! = JsonWebKeySet::parse(b.exportPublic(policy), policy);
            if (set.count() == 2u && !set.isPrivate(1u)) result = result | 2;
            b.addSecret(SecretBytes::copyOf(bytes(16u, 5)), String("c"));
            try {
                b.exportPublic(policy);
            } catch (m: CryptoKeyMismatchException&) { result = result | 8; }
            full: SecretBytes! = b.exportPrivateUnencrypted(policy);
            fullSet: JsonWebKeySet! = JsonWebKeySet::parse(full.copyBytes(), policy);
            if (fullSet.count() == 3u && fullSet.isPrivate(1u) && fullSet.keyType(2u) == JwkKeyType::Oct)
                result = result | 4;
            if (fullSet.keyId(0u) == String("a") && fullSet.publicKey(0u) != null &&
                fullSet.privateKey(1u) != null && fullSet.secretKey(2u).size() == 16u) result = result | 16;
            try {
                fullSet.keyId(3u);
            } catch (i: CryptoInvalidInputException&) { result = result | 32; }
            enc: unsigned byte[]! = b.exportPrivateEncrypted(pbes(String("")), withPw(String("secret")));
            if (JsonWebKeySet::parseEncrypted(enc, new JweLoadOptions(), withPw(String("secret"))).count() == 3u)
                result = result | 64;
            tight: CryptoLoadPolicy = CryptoLoadPolicy::defaults().withMaxEntries(2uL);
            try {
                JsonWebKeySet::parse(full.copyBytes(), tight);
            } catch (l: CryptoLimitException&) { result = result | 128; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 KW round trip, 2 KWP round trip with odd size, 4 KW wrong size rejected before callback,
    // 8 wrong KEK authentication failure, 16 callback supplies KEK, 32 bad KEK size
    wrapTest() : int {
        result: int = 0;
        try {
            kek: EncryptionInputs! = new EncryptionInputs();
            kek.set(EncryptionInputKind::KeyEncryptionKey, SecretBytes::copyOf(bytes(32u, 4)));
            key: SecretBytes! = SecretBytes::copyOf(bytes(32u, 8));
            w: unsigned byte[]! = AesKeyWrap::wrap(key, kek);
            if (w.size == 40u && AesKeyWrap::unwrap(w, kek).equals(key)) result = result | 1;
            odd: SecretBytes! = SecretBytes::copyOf(bytes(13u, 2));
            wp: unsigned byte[]! = AesKeyWrap::wrapPadded(odd, kek);
            if (AesKeyWrap::unwrapPadded(wp, kek).equals(odd)) result = result | 2;
            cb: CountingCallback! = new CountingCallback(0);
            try {
                AesKeyWrap::wrap(odd, cb);
            } catch (i: CryptoInvalidInputException&) { if (cb.calls == 0) result = result | 4; }
            other: EncryptionInputs! = new EncryptionInputs();
            other.set(EncryptionInputKind::KeyEncryptionKey, SecretBytes::copyOf(bytes(32u, 5)));
            try {
                AesKeyWrap::unwrap(w, other);
            } catch (a: CryptoAuthenticationException&) { result = result | 8; }
            shortInputs: EncryptionInputs! = new EncryptionInputs();
            shortInputs.set(EncryptionInputKind::KeyEncryptionKey, SecretBytes::copyOf(bytes(10u, 5)));
            try {
                AesKeyWrap::wrap(key, shortInputs);
            } catch (i: CryptoInvalidInputException&) { result = result | 32; }
            ccb: CountingCallback! = new CountingCallback(0);
            try {
                AesKeyWrap::wrap(key, ccb);
            } catch (x: CryptoException&) { if (ccb.calls == 1) result = result | 16; }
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

TEST_CASE("JWE PBES2 compact and flattened with callbacks and empty password",
          "[crypto][serialization][jose]") {
    CHECK(run("jweTest") == 511);
}

TEST_CASE("JWE dir and A256KW", "[crypto][serialization][jose]") {
    CHECK(run("jweKeyTest") == 31);
}

TEST_CASE("JWK public, private, encrypted and oct keys", "[crypto][serialization][jose]") {
    CHECK(run("jwkTest") == 511);
}

TEST_CASE("JWK Set builder, import and encrypted export", "[crypto][serialization][jose]") {
    CHECK(run("jwksTest") == 255);
}

TEST_CASE("AES key wrap and key wrap with padding", "[crypto][serialization][jose]") {
    CHECK(run("wrapTest") == 63);
}
