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

#include <string>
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

    // Bit mask: 1 SHA-256 round-trip, 2 tampered data rejected, 4 tampered signature rejected,
    // 8 wrong key rejected, 16 wrong digest rejected, 32 SHA-1 is invalid input,
    // 64 unknown digest is invalid input, 128 deterministic signature of the modulus size,
    // 256 short and long signatures rejected, 512 PSS and PKCS#1 signatures are not interchangeable,
    // 1024 SHA-224/384/512 round-trip, 2048 empty data round-trips.
    rsaPkcs1Test() : int {
        result: int = 0;
        try {
            pair: RsaKeyPair! = RsaKeyPair::generate(2048u);
            other: RsaKeyPair! = RsaKeyPair::generate(2048u);
            pub: RsaPublicKey! = pair.publicKey();
            priv: RsaPrivateKey! = pair.privateKey();
            msg: unsigned byte[]! = sigMessage();
            sha256: k::crypto::MessageDigestAlgorithm = MessageDigestAlgorithms::SHA256;
            sig: unsigned byte[]! = RsaPkcs1::sign(priv, sha256, msg);
            if (RsaPkcs1::verify(pub, sha256, msg, sig)) result = result | 1;
            bad: unsigned byte[]! = sigMessage();
            bad[1u] = bad[1u] ^ 1;
            if (!RsaPkcs1::verify(pub, sha256, bad, sig)) result = result | 2;
            sig[100u] = sig[100u] ^ 1;
            if (!RsaPkcs1::verify(pub, sha256, msg, sig)) result = result | 4;
            sig[100u] = sig[100u] ^ 1;
            if (!RsaPkcs1::verify(other.publicKey(), sha256, msg, sig)) result = result | 8;
            if (!RsaPkcs1::verify(pub, MessageDigestAlgorithms::SHA512, msg, sig)) result = result | 16;
            try {
                RsaPkcs1::sign(priv, MessageDigestAlgorithms::SHA1, msg);
            } catch (x: CryptoInvalidInputException&) {
                result = result | 32;
            }
            try {
                RsaPkcs1::verify(pub, String("NO-SUCH-DIGEST"), msg, sig);
            } catch (x: CryptoInvalidInputException&) {
                result = result | 64;
            }
            sig2: unsigned byte[]! = RsaPkcs1::sign(priv, sha256, msg);
            same: bool = sig.size == 256u && sig2.size == 256u;
            i: unsigned int = 0u;
            while (same && i < sig.size) {
                if (sig[i] != sig2[i]) same = false;
                ++i;
            }
            if (same) result = result | 128;
            shortSig: unsigned byte[]! = new unsigned byte[255];
            longSig: unsigned byte[]! = new unsigned byte[257];
            if (!RsaPkcs1::verify(pub, sha256, msg, shortSig) && !RsaPkcs1::verify(pub, sha256, msg, longSig))
                result = result | 256;
            pss: unsigned byte[]! = RsaPss::sign(priv, sha256, msg);
            if (!RsaPkcs1::verify(pub, sha256, msg, pss) && !RsaPss::verify(pub, sha256, msg, sig))
                result = result | 512;
            ok: bool = true;
            s224: unsigned byte[]! = RsaPkcs1::sign(priv, MessageDigestAlgorithms::SHA224, msg);
            s384: unsigned byte[]! = RsaPkcs1::sign(priv, MessageDigestAlgorithms::SHA384, msg);
            s512: unsigned byte[]! = RsaPkcs1::sign(priv, MessageDigestAlgorithms::SHA512, msg);
            if (!RsaPkcs1::verify(pub, MessageDigestAlgorithms::SHA224, msg, s224)) ok = false;
            if (!RsaPkcs1::verify(pub, MessageDigestAlgorithms::SHA384, msg, s384)) ok = false;
            if (!RsaPkcs1::verify(pub, MessageDigestAlgorithms::SHA512, msg, s512)) ok = false;
            if (ok) result = result | 1024;
            empty: unsigned byte[]! = new unsigned byte[0];
            esig: unsigned byte[]! = RsaPkcs1::sign(priv, sha256, empty);
            if (RsaPkcs1::verify(pub, sha256, empty, esig)) result = result | 2048;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
)K";

// Vectors produced by `openssl dgst -sha256|-sha512 -sign` over the bytes 01 02 03 00 ff.
constexpr const char* katPrivateKey[] = {
    "-----BEGIN PRIVATE KEY-----",
    "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQCzoHyjJkzyAZj8",
    "ILcSvhjcnqSMtqLGN8gGAdqqqRlRySIHmZnP8LmXOiQOEwZgpSdoFSfOfNrr2bbW",
    "moDSUynmM3msuWpcJw+aggzWLuE0ZrXtueBhD9tWk2oM9x+bccfHHEqIRlNFdQOK",
    "ATdi0knDcHcidGqyCe3TXGLw/XbV7+B5vE1ciS5lkzu0DgcBly0NDH6LejIXd3Nn",
    "rR6oItfJ1qD9Z+hDt00ql/KClMBMp9DbUsJYIKtxa+ZGJyVPs/MzkKxlq2MNijHB",
    "cbvwU9mfFP8I6mXFYUN2EBNr0dnvUAiSJoHlfPINGE2bRNgy2IfKbmUsvldoHCqx",
    "MMwrMfR1AgMBAAECggEAV6G5fIywaDZgUMyTE+k6ztL0exOUyLgo9MlNyQlzKUPD",
    "PsrwT5JksIL0WQtuBpM77Nq5T1L5KKvPt9WreDCLVduSBjJ00Z1azumYYpt/UeWz",
    "5tTSQvgN7ShAyi97s4WoTZqfP+lzMYT7I4YhY6wswVSqQlxiOxZ9+KnvORumsIqi",
    "hkI/inLdYdur6QMqeVkpXmQfMd/sQwbabq3WLiHbwE2U5q1WrtraaQmf4Zy3gw8N",
    "eldeOvcF2henHHkPcKl2VUl76SKmkm6W6fqgkDz48Y2g1j+9ne7k3g5Uop6atnAR",
    "yMunAPCqWkdChWsja0G0t9D6O6SR1g/ClkeEnnb99wKBgQDs5z8mRCLIh6HSt+uQ",
    "8FBi/NTPqzLE3spZ8lEbwq5F0vNpoKIVon6EQBI7h6SD224YIgg+d39lmj9BDrZw",
    "dFyP+SDrWhcP7eUig72jZOzl77GthJ3DZObQriUop+f0iPW1lf5MJjmcXqdSWcqN",
    "ZsQe9zI2hF9dGqjl8zRP+xTGdwKBgQDCG0e+kmjbfYH44Qv2Q/qgSXqSaFvoO0P2",
    "H7IWHv8aJvNAncRFQ0LCYBdRCOO+j1W3o8QMCSqyRdVdX7KORhwh+mtCuUWs6oac",
    "UE+oP8XbIsQ8DipLOX4jGtfkI9aSpPTUxxFlXQFW8ms5418ePV9BBdMzG8qxyYQg",
    "Nd5S8dPbcwKBgQCYSqgL321E3/wlS9qBWBs1JzdfMLz4Vgha/i0p3WLOvCeCVaMc",
    "qVMPjWirIC2gHiWOGgKWtZcOJ7RWDDE35XXDj/GbmlSNBu9v2qTELxMjVY0w8LnC",
    "bFD9AZYdpqK0Tn819nB9X21VmnuRsutFLzUQevSqmzn6zjKZcFjGua/HTQKBgDkv",
    "qFdw8wuXUm9sfgWzyWbnvwDbVhh5PXCJrgHuZ+Hgj9H9qRFu24BApx3srIw71lkg",
    "GmYhXT7gbBfyVbys0yT/jhI+W1SyU65ByvYas8P33jCDS9qVuZ/GDMzd8h2KE8eM",
    "Toe6euaOzSBk6GUUV7fka3CnQ3RVlmOW+0UckfoZAoGAMMbUoruLBCDQH8WjEG/Q",
    "VUc57nXk6R5g/8ZY9C2U1n36d/NOkXbfewi8ECj+bfp6UYTEKaCPFL9+cZdYlZkL",
    "hUvfG2pZIeAiKVFz2CxSLzLkQbUvcNpdrgxSDrTjoKogvdP1sLy85kvclQlCwWun",
    "Akh7m4ShrID0dz/oIWsIY9A=",
    "-----END PRIVATE KEY-----"};
constexpr const char* katPublicKey[] = {
    "-----BEGIN PUBLIC KEY-----",
    "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAs6B8oyZM8gGY/CC3Er4Y",
    "3J6kjLaixjfIBgHaqqkZUckiB5mZz/C5lzokDhMGYKUnaBUnznza69m21pqA0lMp",
    "5jN5rLlqXCcPmoIM1i7hNGa17bngYQ/bVpNqDPcfm3HHxxxKiEZTRXUDigE3YtJJ",
    "w3B3InRqsgnt01xi8P121e/gebxNXIkuZZM7tA4HAZctDQx+i3oyF3dzZ60eqCLX",
    "ydag/WfoQ7dNKpfygpTATKfQ21LCWCCrcWvmRiclT7PzM5CsZatjDYoxwXG78FPZ",
    "nxT/COplxWFDdhATa9HZ71AIkiaB5XzyDRhNm0TYMtiHym5lLL5XaBwqsTDMKzH0",
    "dQIDAQAB",
    "-----END PUBLIC KEY-----"};
constexpr const char* katSha256 =
    "36b31fd820ddf165d38ae6e11313f2f6cb80fcdaa95d8582ecfa2cfc8c1ac4b385f113687ea475a57b33f3e7329bf4a1"
    "c3fce8efe725e2523782e04a2dc4b13894c852c89ac220506d4714d0eaa0b5da5aac4e53035a75d6c1dedfb2296d12cd"
    "6929e41dccefbf6fc61f19c132ed7c4f08802987303af77877e4cdc25bdeb40e107a497a90f07ce9352893d80e308c92"
    "c0f2b27d17eadacf3e34f7a113dec244a3e7c401a713c956c75f9b00988f23495ff2193c67d2b9e9df0a31ca6d93a8b1"
    "e163b3b91d44ab61ca05550e05656abba5c6ed6fa6c824bff0837b1d9aaadd409bd815bcda953345ed1fdb0bf894d164"
    "1c3244cd788ec386acdec5a07c931a81";
constexpr const char* katSha512 =
    "3ca31907eaddb2d15733ed03ff7350dce416e67bb775fa1c4ed70012c69ad9ca4ce358cff553deaab6eac2ae3029d50e"
    "766965b259ba2a9be6104303d4b5ad6ce2eee390853241d9eb839685830281f9e018b1e76b015f16f464e22bce9645e7"
    "17e52c000dd4509f64e166fac0f4a7d4d6144a1260be2f5776e2f5fa600036c9e4d5f60878aefc6a1dd24e30cd1626c9"
    "45380c829132aa0e824c5db369ce8bb9187f4965973494e6f76923b95411c09bb9029538905ea49c3fee607ab2b8ec5c"
    "b8ac23882cb9369f1a71207315d8298f46481662debd6a544f7f7bf125459c025d44d2df3bae61a9c72437ec4b232c0d"
    "67fcff126d123d151865f9a55539f9c6";

template <size_t N>
std::string pemString(const char* const (&lines)[N]) {
    std::string text = "String(\"";
    for (const char* line : lines) {
        text += line;
        text += "\\n";
    }
    return text + "\")";
}

std::string byteFunction(const char* name, const std::string& hex) {
    std::string text = std::string(name) + "() : unsigned byte[]! {\n    r: unsigned byte[]! = new unsigned byte["
        + std::to_string(hex.size() / 2) + "];\n";
    for (size_t i = 0; i < hex.size() / 2; ++i)
        text += "    r[" + std::to_string(i) + "u] = " + std::to_string(std::stoi(hex.substr(i * 2, 2), nullptr, 16)) + ";\n";
    return text + "    return r;\n}\n";
}

// Bit mask: 1 OpenSSL SHA-256 signature verifies, 2 OpenSSL SHA-512 signature verifies,
// 4 our SHA-256 signature is byte-identical to OpenSSL's, 8 our SHA-512 signature is byte-identical,
// 16 an OpenSSL SHA-256 signature is rejected under SHA-512.
std::string katSource() {
    std::string source = prelude;
    source += "pemBytes(text: const String&) : unsigned byte[]! {\n"
        "    enc: unsigned byte[]! = text.toUtf8();\n"
        "    n: unsigned int = enc.size - 1u;\n"
        "    out: unsigned byte[]! = new unsigned byte[n];\n"
        "    i: unsigned int = 0u;\n"
        "    while (i < n) { out[i] = enc[i]; ++i; }\n"
        "    return out;\n"
        "}\n";
    source += byteFunction("katSig256", katSha256);
    source += byteFunction("katSig512", katSha512);
    source += "    rsaPkcs1KatTest() : int {\n        result: int = 0;\n"
        "        none: EncryptionInputs! = new EncryptionInputs();\n"
        "        nocb: NoEncryptionInputCallback! = new NoEncryptionInputCallback();\n"
        "        try {\n"
        "            privPem: String = " + pemString(katPrivateKey) + ";\n"
        "            pubPem: String = " + pemString(katPublicKey) + ";\n"
        "            priv: RsaPrivateKey! = AsymmetricKeySerialization::loadRsaPrivate(pemBytes(privPem), KeyLoadOptions::detect(), none, nocb);\n"
        "            pub: RsaPublicKey! = AsymmetricKeySerialization::loadRsaPublic(pemBytes(pubPem), KeyLoadOptions::detect());\n"
        "            msg: unsigned byte[]! = sigMessage();\n"
        "            e256: unsigned byte[]! = katSig256();\n"
        "            e512: unsigned byte[]! = katSig512();\n"
        "            if (RsaPkcs1::verify(pub, MessageDigestAlgorithms::SHA256, msg, e256)) result = result | 1;\n"
        "            if (RsaPkcs1::verify(pub, MessageDigestAlgorithms::SHA512, msg, e512)) result = result | 2;\n"
        "            s256: unsigned byte[]! = RsaPkcs1::sign(priv, MessageDigestAlgorithms::SHA256, msg);\n"
        "            s512: unsigned byte[]! = RsaPkcs1::sign(priv, MessageDigestAlgorithms::SHA512, msg);\n"
        "            same256: bool = s256.size == e256.size;\n"
        "            same512: bool = s512.size == e512.size;\n"
        "            i: unsigned int = 0u;\n"
        "            while (same256 && i < s256.size) { if (s256[i] != e256[i]) same256 = false; ++i; }\n"
        "            i = 0u;\n"
        "            while (same512 && i < s512.size) { if (s512[i] != e512[i]) same512 = false; ++i; }\n"
        "            if (same256) result = result | 4;\n"
        "            if (same512) result = result | 8;\n"
        "            if (!RsaPkcs1::verify(pub, MessageDigestAlgorithms::SHA512, msg, e256)) result = result | 16;\n"
        "        } catch (x: CryptoException&) {\n"
        "            return -1;\n"
        "        }\n"
        "        return result;\n"
        "    }\n";
    return source;
}

int run(const char* name) {
    auto jit = gen_jit_with_crypto(prelude);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>(name);
    REQUIRE(fn);
    return fn();
}

int runKat(const char* name) {
    auto jit = gen_jit_with_crypto(katSource());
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

TEST_CASE("RSA PKCS#1 v1.5 SHA-2 signatures round-trip and reject tampering, wrong keys and SHA-1",
          "[crypto][asymmetric][signature][rsa-pkcs1]") {
    CHECK(run("rsaPkcs1Test") == 4095);
}

TEST_CASE("RSA PKCS#1 v1.5 signatures interoperate with OpenSSL",
          "[crypto][asymmetric][signature][rsa-pkcs1]") {
    CHECK(runKat("rsaPkcs1KatTest") == 31);
}

TEST_CASE("ECDH, X25519 and X448 agreement yields equal HKDF PRKs for both parties",
          "[crypto][asymmetric][agreement]") {
    CHECK(run("agreeTest") == 255);
}

TEST_CASE("Key agreement rejects curve and key type mismatches",
          "[crypto][asymmetric][agreement]") {
    CHECK(run("agreeRejectTest") == 7);
}
