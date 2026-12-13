/*
 * K Language asymmetric key generation integration tests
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
    module __asymmetric_keys_test__;
    import k::crypto;

    // Bit mask: 1 RSA 2048-bit modulus, 2 exponent 65537, 4 modulus is 256 bytes,
    // 8 secret "d" unreadable, 16 absent parameter rejected, 32 type mismatch rejected,
    // 64 public key exposes no prime factor.
    rsaTest() : int {
        result: int = 0;
        try {
            pair: RsaKeyPair! = RsaKeyPair::generate(2048u);
            if (pair == null) return 0;
            pub: RsaPublicKey! = pair.publicKey();
            if (pub.modulusBits() == 2048u && pub.keyType() == AsymmetricKeyType::Rsa) result = result | 1;
            e: unsigned byte[]! = pub.publicExponent();
            if (e.size == 3u && e[0u] == 1 && e[1u] == 0 && e[2u] == 1) result = result | 2;
            n: unsigned byte[]! = pub.modulus();
            if (n.size == 256u) result = result | 4;
            priv: RsaPrivateKey! = pair.privateKey();
            try {
                priv.unsignedIntegerParameter(String("d"));
            } catch (x: CryptoException&) {
                result = result | 8;
            }
            try {
                pub.integerParameter(String("no-such-parameter"));
            } catch (x: CryptoException&) {
                result = result | 16;
            }
            try {
                pub.utf8Parameter(String("n"));
            } catch (x: CryptoException&) {
                result = result | 32;
            }
            try {
                pub.unsignedIntegerParameter(String("rsa-factor1"));
            } catch (x: CryptoException&) {
                result = result | 64;
            }
        } catch (e: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Bit mask: 1 P-256, 2 P-384, 4 P-521 curves, 8 P-256 point is 65 bytes uncompressed,
    // 16 private-to-public extraction keeps the curve, 32 every advertised curve generates.
    ecTest() : int {
        result: int = 0;
        try {
            p256: EcKeyPair! = EcKeyPair::P256();
            p384: EcKeyPair! = EcKeyPair::P384();
            p521: EcKeyPair! = EcKeyPair::P521();
            pub256: EcPublicKey! = p256.publicKey();
            if (pub256.curve() == String("P-256")) result = result | 1;
            if (p384.publicKey().curve() == String("P-384")) result = result | 2;
            if (p521.publicKey().curve() == String("P-521")) result = result | 4;
            point: unsigned byte[]! = pub256.point();
            if (point.size == 65u && point[0u] == 4) result = result | 8;
            priv: EcPrivateKey! = p384.privateKey();
            extracted: EcPublicKey! = priv.publicKey();
            if (extracted != null && extracted.curve() == String("P-384")) result = result | 16;
            caps: CryptoCapabilities! = CryptoCapabilities::snapshot();
            curves: Sequence<String>! = caps.ellipticCurves();
            it: ConstIterator<String>! = curves.constIterator();
            cur: OptionalConstRef<String> = it.next();
            allOk: bool = true;
            while (cur.hasValue()) {
                generated: EcKeyPair! = EcKeyPair::generate(cur.get());
                if (generated.publicKey().curve() != cur.get()) allOk = false;
                cur = it.next();
            }
            if (allOk) result = result | 32;
        } catch (e: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Bit mask: 1 Ed25519 32 bytes, 2 Ed448 57 bytes, 4 X25519 32 bytes, 8 X448 56 bytes,
    // 16 key types reported, 32 generic AsymmetricKeyPair accessors return matching keys.
    rawTest() : int {
        result: int = 0;
        try {
            ed25519: EdKeyPair! = EdKeyPair::ed25519();
            ed448: EdKeyPair! = EdKeyPair::ed448();
            x25519: XKeyPair! = XKeyPair::x25519();
            x448: XKeyPair! = XKeyPair::x448();
            if (ed25519.publicKey().encoded().size == 32u) result = result | 1;
            if (ed448.publicKey().encoded().size == 57u) result = result | 2;
            if (x25519.publicKey().encoded().size == 32u) result = result | 4;
            if (x448.publicKey().encoded().size == 56u) result = result | 8;
            if (ed448.keyType() == AsymmetricKeyType::Ed448 &&
                x25519.privateKey().keyType() == AsymmetricKeyType::X25519) result = result | 16;
            pairView: AsymmetricKeyPair& = *ed25519;
            if (pairView.asymmetricPublicKey().keyType() == AsymmetricKeyType::Ed25519 &&
                pairView.asymmetricPrivateKey().keyType() == AsymmetricKeyType::Ed25519)
                result = result | 32;
        } catch (e: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Bit mask: 1 round trip, 2 empty message, 3 max-size message, 4 randomized ciphertext,
    // 5 ciphertext is modulus-sized, 6 wrong private key fails, 7 corrupted ciphertext fails,
    // 8 oversize plaintext rejected, 9 short ciphertext rejected, 10 maxPlaintextSize is 190.
    oaepTest() : int {
        result: int = 0;
        try {
            pair: RsaKeyPair! = RsaKeyPair::generate(2048u);
            other: RsaKeyPair! = RsaKeyPair::generate(2048u);
            pub: RsaPublicKey! = pair.publicKey();
            priv: RsaPrivateKey! = pair.privateKey();
            msg: unsigned byte[]! = new unsigned byte[5];
            msg[0u] = 1; msg[1u] = 2; msg[2u] = 3; msg[3u] = 0; msg[4u] = 255;
            ct: unsigned byte[]! = RsaOaep::encrypt(pub, msg);
            pt: unsigned byte[]! = RsaOaep::decrypt(priv, ct);
            if (pt.size == 5u && pt[0u] == 1 && pt[3u] == 0 && pt[4u] == 255) result = result | 1;
            empty: unsigned byte[]! = new unsigned byte[0];
            if (RsaOaep::decrypt(priv, RsaOaep::encrypt(pub, empty)).size == 0u) result = result | 2;
            big: unsigned byte[]! = new unsigned byte[190];
            big[189u] = 7;
            bigPt: unsigned byte[]! = RsaOaep::decrypt(priv, RsaOaep::encrypt(pub, big));
            if (bigPt.size == 190u && bigPt[189u] == 7) result = result | 4;
            ct2: unsigned byte[]! = RsaOaep::encrypt(pub, msg);
            same: bool = true;
            i: unsigned int = 0u;
            while (i < ct.size) {
                if (ct[i] != ct2[i]) same = false;
                ++i;
            }
            if (!same) result = result | 8;
            if (ct.size == 256u) result = result | 16;
            try {
                RsaOaep::decrypt(other.privateKey(), ct);
            } catch (x: CryptoOperationException&) {
                result = result | 32;
            }
            ct[10u] = ct[10u] ^ 1;
            try {
                RsaOaep::decrypt(priv, ct);
            } catch (x: CryptoOperationException&) {
                result = result | 64;
            }
            tooBig: unsigned byte[]! = new unsigned byte[191];
            try {
                RsaOaep::encrypt(pub, tooBig);
            } catch (x: CryptoInvalidInputException&) {
                result = result | 128;
            }
            try {
                RsaOaep::decrypt(priv, msg);
            } catch (x: CryptoInvalidInputException&) {
                result = result | 256;
            }
            if (RsaOaep::maxPlaintextSize(pub) == 190u) result = result | 512;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Bit mask: 1 weak RSA, 2 oversize RSA, 4 unaligned RSA, 8 non-canonical alias,
    // 16 unknown curve, 32 empty curve; all rejected as invalid input.
    rejectTest() : int {
        result: int = 0;
        try {
            try {
                RsaKeyPair::generate(1024u);
            } catch (x: CryptoInvalidInputException&) {
                result = result | 1;
            }
            try {
                RsaKeyPair::generate(32768u);
            } catch (x: CryptoInvalidInputException&) {
                result = result | 2;
            }
            try {
                RsaKeyPair::generate(2049u);
            } catch (x: CryptoInvalidInputException&) {
                result = result | 4;
            }
            try {
                EcKeyPair::generate(String("prime256v1"));
            } catch (x: CryptoInvalidInputException&) {
                result = result | 8;
            }
            try {
                EcKeyPair::generate(String("P-224"));
            } catch (x: CryptoInvalidInputException&) {
                result = result | 16;
            }
            try {
                EcKeyPair::generate(String(""));
            } catch (x: CryptoInvalidInputException&) {
                result = result | 32;
            }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    sigMessage() : unsigned byte[]! {
        msg: unsigned byte[]! = new unsigned byte[5];
        msg[0u] = 1; msg[1u] = 2; msg[2u] = 3; msg[3u] = 0; msg[4u] = 255;
        return msg;
    }

    // Bit mask: 1 round-trip, 2 tampered data rejected, 4 tampered signature rejected,
    // 8 wrong key rejected, 16 truncated signature rejected, 32 empty data round-trips,
    // 64 Ed25519 signature is 64 bytes, 128 Ed448 round-trips with 114 bytes.
    edDsaTest() : int {
        result: int = 0;
        try {
            pair: EdKeyPair! = EdKeyPair::ed25519();
            other: EdKeyPair! = EdKeyPair::ed25519();
            pub: EdPublicKey! = pair.publicKey();
            priv: EdPrivateKey! = pair.privateKey();
            msg: unsigned byte[]! = sigMessage();
            sig: unsigned byte[]! = EdDsa::sign(priv, msg);
            if (EdDsa::verify(pub, msg, sig)) result = result | 1;
            if (sig.size == 64u) result = result | 64;
            bad: unsigned byte[]! = sigMessage();
            bad[0u] = bad[0u] ^ 1;
            if (!EdDsa::verify(pub, bad, sig)) result = result | 2;
            sig[10u] = sig[10u] ^ 1;
            if (!EdDsa::verify(pub, msg, sig)) result = result | 4;
            sig[10u] = sig[10u] ^ 1;
            if (!EdDsa::verify(other.publicKey(), msg, sig)) result = result | 8;
            shortSig: unsigned byte[]! = new unsigned byte[63];
            if (!EdDsa::verify(pub, msg, shortSig)) result = result | 16;
            empty: unsigned byte[]! = new unsigned byte[0];
            if (EdDsa::verify(pub, empty, EdDsa::sign(priv, empty))) result = result | 32;
            pair448: EdKeyPair! = EdKeyPair::ed448();
            sig448: unsigned byte[]! = EdDsa::sign(pair448.privateKey(), msg);
            if (sig448.size == 114u && EdDsa::verify(pair448.publicKey(), msg, sig448)) result = result | 128;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Bit mask: 1 P-256 round-trip, 2 tampered data rejected, 4 tampered signature rejected,
    // 8 wrong key rejected, 16 wrong digest rejected, 32 unknown digest is invalid input,
    // 64 P-384/SHA-384 round-trip, 128 P-521/SHA-512 round-trip, 256 garbage signature rejected.
    ecdsaTest() : int {
        result: int = 0;
        try {
            pair: EcKeyPair! = EcKeyPair::P256();
            other: EcKeyPair! = EcKeyPair::P256();
            pub: EcPublicKey! = pair.publicKey();
            priv: EcPrivateKey! = pair.privateKey();
            msg: unsigned byte[]! = sigMessage();
            sha256: k::crypto::MessageDigestAlgorithm = MessageDigestAlgorithms::SHA256;
            sig: unsigned byte[]! = Ecdsa::sign(priv, sha256, msg);
            if (Ecdsa::verify(pub, sha256, msg, sig)) result = result | 1;
            bad: unsigned byte[]! = sigMessage();
            bad[4u] = bad[4u] ^ 1;
            if (!Ecdsa::verify(pub, sha256, bad, sig)) result = result | 2;
            sig[sig.size - 1u] = sig[sig.size - 1u] ^ 1;
            if (!Ecdsa::verify(pub, sha256, msg, sig)) result = result | 4;
            sig[sig.size - 1u] = sig[sig.size - 1u] ^ 1;
            if (!Ecdsa::verify(other.publicKey(), sha256, msg, sig)) result = result | 8;
            if (!Ecdsa::verify(pub, MessageDigestAlgorithms::SHA512, msg, sig)) result = result | 16;
            try {
                Ecdsa::sign(priv, String("NO-SUCH-DIGEST"), msg);
            } catch (x: CryptoInvalidInputException&) {
                result = result | 32;
            }
            p384: EcKeyPair! = EcKeyPair::P384();
            sig384: unsigned byte[]! = Ecdsa::sign(p384.privateKey(), MessageDigestAlgorithms::SHA384, msg);
            if (Ecdsa::verify(p384.publicKey(), MessageDigestAlgorithms::SHA384, msg, sig384)) result = result | 64;
            p521: EcKeyPair! = EcKeyPair::P521();
            sig521: unsigned byte[]! = Ecdsa::sign(p521.privateKey(), MessageDigestAlgorithms::SHA512, msg);
            if (Ecdsa::verify(p521.publicKey(), MessageDigestAlgorithms::SHA512, msg, sig521)) result = result | 128;
            garbage: unsigned byte[]! = new unsigned byte[8];
            if (!Ecdsa::verify(pub, sha256, msg, garbage)) result = result | 256;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Bit mask: 1 SHA-256 round-trip, 2 tampered data rejected, 4 tampered signature rejected,
    // 8 wrong key rejected, 16 wrong digest rejected, 32 unknown digest is invalid input,
    // 64 signature has the modulus size, 128 signatures are randomized, 256 short signature rejected,
    // 512 SHA-384 round-trip.
    rsaPssTest() : int {
        result: int = 0;
        try {
            pair: RsaKeyPair! = RsaKeyPair::generate(2048u);
            other: RsaKeyPair! = RsaKeyPair::generate(2048u);
            pub: RsaPublicKey! = pair.publicKey();
            priv: RsaPrivateKey! = pair.privateKey();
            msg: unsigned byte[]! = sigMessage();
            sha256: k::crypto::MessageDigestAlgorithm = MessageDigestAlgorithms::SHA256;
            sig: unsigned byte[]! = RsaPss::sign(priv, sha256, msg);
            if (RsaPss::verify(pub, sha256, msg, sig)) result = result | 1;
            if (sig.size == 256u) result = result | 64;
            bad: unsigned byte[]! = sigMessage();
            bad[1u] = bad[1u] ^ 1;
            if (!RsaPss::verify(pub, sha256, bad, sig)) result = result | 2;
            sig[100u] = sig[100u] ^ 1;
            if (!RsaPss::verify(pub, sha256, msg, sig)) result = result | 4;
            sig[100u] = sig[100u] ^ 1;
            if (!RsaPss::verify(other.publicKey(), sha256, msg, sig)) result = result | 8;
            if (!RsaPss::verify(pub, MessageDigestAlgorithms::SHA512, msg, sig)) result = result | 16;
            try {
                RsaPss::sign(priv, String("NO-SUCH-DIGEST"), msg);
            } catch (x: CryptoInvalidInputException&) {
                result = result | 32;
            }
            sig2: unsigned byte[]! = RsaPss::sign(priv, sha256, msg);
            same: bool = true;
            i: unsigned int = 0u;
            while (i < sig.size) {
                if (sig[i] != sig2[i]) same = false;
                ++i;
            }
            if (!same) result = result | 128;
            shortSig: unsigned byte[]! = new unsigned byte[255];
            if (!RsaPss::verify(pub, sha256, msg, shortSig)) result = result | 256;
            sig384: unsigned byte[]! = RsaPss::sign(priv, MessageDigestAlgorithms::SHA384, msg);
            if (RsaPss::verify(pub, MessageDigestAlgorithms::SHA384, msg, sig384)) result = result | 512;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    agreeInfo() : unsigned byte[]! {
        info: unsigned byte[]! = new unsigned byte[3];
        info[0u] = 1; info[1u] = 2; info[2u] = 3;
        return info;
    }

    sameBytes(a: unsigned byte[]!, b: unsigned byte[]!) : bool {
        if (a.size != b.size || a.size == 0u) return false;
        i: unsigned int = 0u;
        while (i < a.size) {
            if (a[i] != b[i]) return false;
            ++i;
        }
        return true;
    }

    // Bit mask: 1 P-256 parties agree, 2 P-384 agree, 4 X25519 agree, 8 X448 agree,
    // 16 salt changes the PRK, 32 different peers give different PRKs, 64 no-salt overload agrees,
    // 128 expand outputs equal.
    agreeTest() : int {
        result: int = 0;
        try {
            hkdf: Hkdf! = Hkdf::SHA256();
            if (hkdf == null) return 0;
            salt: unsigned byte[]! = agreeInfo();
            a: EcKeyPair! = EcKeyPair::P256();
            b: EcKeyPair! = EcKeyPair::P256();
            pa: HkdfPrk! = KeyAgreement::ecdh(a.privateKey(), b.publicKey(), hkdf, salt);
            pb: HkdfPrk! = KeyAgreement::ecdh(b.privateKey(), a.publicKey(), hkdf, salt);
            if (sameBytes(pa.exportBytes(), pb.exportBytes())) result = result | 1;
            if (sameBytes(pa.expand(salt, 42u), pb.expand(salt, 42u))) result = result | 128;
            ps: HkdfPrk! = KeyAgreement::ecdh(a.privateKey(), b.publicKey(), hkdf);
            pt: HkdfPrk! = KeyAgreement::ecdh(b.privateKey(), a.publicKey(), hkdf);
            if (sameBytes(ps.exportBytes(), pt.exportBytes())) result = result | 64;
            if (!sameBytes(ps.exportBytes(), pa.exportBytes())) result = result | 16;
            c: EcKeyPair! = EcKeyPair::P256();
            pc: HkdfPrk! = KeyAgreement::ecdh(a.privateKey(), c.publicKey(), hkdf, salt);
            if (!sameBytes(pc.exportBytes(), pa.exportBytes())) result = result | 32;
            a3: EcKeyPair! = EcKeyPair::P384();
            b3: EcKeyPair! = EcKeyPair::P384();
            if (sameBytes(KeyAgreement::ecdh(a3.privateKey(), b3.publicKey(), hkdf, salt).exportBytes(),
                          KeyAgreement::ecdh(b3.privateKey(), a3.publicKey(), hkdf, salt).exportBytes()))
                result = result | 2;
            x1: XKeyPair! = XKeyPair::x25519();
            x2: XKeyPair! = XKeyPair::x25519();
            if (sameBytes(KeyAgreement::x(x1.privateKey(), x2.publicKey(), hkdf, salt).exportBytes(),
                          KeyAgreement::x(x2.privateKey(), x1.publicKey(), hkdf, salt).exportBytes()))
                result = result | 4;
            y1: XKeyPair! = XKeyPair::x448();
            y2: XKeyPair! = XKeyPair::x448();
            if (sameBytes(KeyAgreement::x(y1.privateKey(), y2.publicKey(), hkdf, salt).exportBytes(),
                          KeyAgreement::x(y2.privateKey(), y1.publicKey(), hkdf, salt).exportBytes()))
                result = result | 8;
        } catch (x: CryptoInvalidInputException&) {
            return -2;
        } catch (x: CryptoOperationException&) {
            return -3;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Bit mask: 1 EC curve mismatch rejected, 2 X25519/X448 mismatch rejected,
    // 4 invalid input exception type used for both.
    agreeRejectTest() : int {
        result: int = 0;
        try {
            hkdf: Hkdf! = Hkdf::SHA256();
            if (hkdf == null) return 0;
            salt: unsigned byte[]! = agreeInfo();
            a: EcKeyPair! = EcKeyPair::P256();
            b: EcKeyPair! = EcKeyPair::P384();
            try {
                KeyAgreement::ecdh(a.privateKey(), b.publicKey(), hkdf, salt);
            } catch (x: CryptoInvalidInputException&) {
                result = result | 1 | 4;
            }
            x1: XKeyPair! = XKeyPair::x25519();
            y1: XKeyPair! = XKeyPair::x448();
            try {
                KeyAgreement::x(x1.privateKey(), y1.publicKey(), hkdf);
            } catch (x: CryptoInvalidInputException&) {
                result = result | 2;
            }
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

} // namespace

TEST_CASE("RSA keypairs expose specialized public properties and hide secrets",
          "[crypto][asymmetric][keys]") {
    CHECK(run("rsaTest") == 127);
}

TEST_CASE("Named-curve EC keypairs report their curve and public point",
          "[crypto][asymmetric][keys]") {
    CHECK(run("ecTest") == 63);
}

TEST_CASE("Ed and X keypairs expose raw public key bytes", "[crypto][asymmetric][keys]") {
    CHECK(run("rawTest") == 63);
}

TEST_CASE("RSA-OAEP SHA-256 round-trips and rejects wrong keys and invalid inputs",
          "[crypto][asymmetric][rsa-oaep]") {
    CHECK(run("oaepTest") == 1023);
}

TEST_CASE("Unsupported key generation combinations are rejected", "[crypto][asymmetric][keys]") {
    CHECK(run("rejectTest") == 63);
}

TEST_CASE("EdDSA signatures round-trip and reject tampering and wrong keys",
          "[crypto][asymmetric][signature]") {
    CHECK(run("edDsaTest") == 255);
}

TEST_CASE("ECDSA signatures round-trip and reject tampering, wrong keys and digests",
          "[crypto][asymmetric][signature]") {
    CHECK(run("ecdsaTest") == 511);
}

TEST_CASE("RSA-PSS signatures round-trip and reject tampering, wrong keys and digests",
          "[crypto][asymmetric][signature]") {
    CHECK(run("rsaPssTest") == 1023);
}

TEST_CASE("ECDH, X25519 and X448 agreement yields equal HKDF PRKs for both parties",
          "[crypto][asymmetric][agreement]") {
    CHECK(run("agreeTest") == 255);
}

TEST_CASE("Key agreement rejects curve and key type mismatches",
          "[crypto][asymmetric][agreement]") {
    CHECK(run("agreeRejectTest") == 7);
}
