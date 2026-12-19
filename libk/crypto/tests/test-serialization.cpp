/*
 * K Language crypto key serialization integration tests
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
    module __serialization_test__;
    import k::crypto;

    msg() : unsigned byte[]! {
        m: unsigned byte[]! = new unsigned byte[5];
        m[0u] = 1; m[1u] = 2; m[2u] = 3; m[3u] = 4; m[4u] = 5;
        return m;
    }
    pw(text: const String&) : SecretBytes! { return SecretBytes::utf8(text); }
    fast() : PrivateKeyExportOptions {
        return PrivateKeyExportOptions::pem().withPbes2(Pbes2Options::profileV1().withCost(2000uL));
    }

    class CountingCallback : public EncryptionInputCallback {
    public:
        calls: int;
        mode: int; // 0 provide "secret", 1 not provided, 2 cancel, 3 throw, 4 provide empty
        CountingCallback(m: int) : calls(0), mode(m) {}
        override resolve(request: const EncryptionInputRequest&) : EncryptionInputResult! throws(CryptoException) {
            calls = calls + 1;
            if (mode == 1) return EncryptionInputResult::notProvided();
            if (mode == 2) return EncryptionInputResult::cancelled();
            if (mode == 3) throw CryptoStateException();
            if (request.kind() != EncryptionInputKind::Password)
                return EncryptionInputResult::notProvided();
            if (mode == 4) return EncryptionInputResult::provided(SecretBytes::empty());
            return EncryptionInputResult::provided(SecretBytes::utf8(String("secret")));
        }
    }

    class PublicInputsCallback : public EncryptionInputCallback {
    public:
        calls: int;
        PublicInputsCallback() : calls(0) {}
        override resolve(request: const EncryptionInputRequest&) : EncryptionInputResult! throws(CryptoException) {
            calls = calls + 1;
            if (request.kind() != EncryptionInputKind::Salt && request.kind() != EncryptionInputKind::Iv)
                throw CryptoInvalidInputException();
            bytes: unsigned byte[]! = new unsigned byte[16u];
            value: SecretBytes! = SecretBytes::copyOf(bytes);
            return EncryptionInputResult::provided(value);
        }
    }

    // 1 plain PEM/DER round trips with sign/verify (Ed25519, Ed448), 2 public-only keypair half,
    // 4 raw round trip, 8 plain PKCS#8 DER auto-detected, 16 public export/load verify,
    // 32 inspect reports unencrypted
    edTest() : int {
        result: int = 0;
        none: EncryptionInputs! = new EncryptionInputs();
        nocb: NoEncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            pair: EdKeyPair! = EdKeyPair::ed25519();
            plain: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(pair.privateKey(), PrivateKeyExportOptions::pem());
            bytes: unsigned byte[]! = plain.copyBytes();
            loaded: EdKeyPair! = AsymmetricKeySerialization::loadEdKeyPair(bytes, KeyLoadOptions::detect(), none, nocb);
            sig: unsigned byte[]! = EdDsa::sign(loaded.privateKey(), msg());
            if (EdDsa::verify(pair.publicKey(), msg(), sig)) result = result | 1;
            if (EdDsa::verify(loaded.publicKey(), msg(), EdDsa::sign(pair.privateKey(), msg()))) result = result | 2;
            raw: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(pair.privateKey(),
                PrivateKeyExportOptions::der().withFormat(CryptoFormat::Raw).withEncoding(CryptoEncoding::Raw));
            rawKey: PrivateKey! = AsymmetricKeySerialization::loadRawPrivate(AsymmetricKeyType::Ed25519, raw.copyBytes(), CryptoLoadPolicy::defaults());
            if (rawKey.keyType() == AsymmetricKeyType::Ed25519) result = result | 4;
            der: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(pair.privateKey(), PrivateKeyExportOptions::der());
            derKey: PrivateKey! = AsymmetricKeySerialization::loadPrivate(der.copyBytes(), KeyLoadOptions::detect());
            if (derKey.keyType() == AsymmetricKeyType::Ed25519) result = result | 8;
            pubPem: unsigned byte[]! = AsymmetricKeySerialization::exportPublic(pair.publicKey(), PublicKeyExportOptions::pem());
            pub: EdPublicKey! = AsymmetricKeySerialization::loadEdPublic(pubPem, KeyLoadOptions::detect());
            if (EdDsa::verify(pub, msg(), sig)) result = result | 16;
            info: KeyEncodingInfo = AsymmetricKeySerialization::inspect(bytes, KeyLoadOptions::detect());
            if (!info.encrypted() && info.isPrivate()) result = result | 32;
            pair448: EdKeyPair! = EdKeyPair::ed448();
            p448: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(pair448.privateKey(), PrivateKeyExportOptions::pem());
            l448: EdKeyPair! = AsymmetricKeySerialization::loadEdKeyPair(p448.copyBytes(), KeyLoadOptions::detect(), none, nocb);
            if (l448.keyType() == AsymmetricKeyType::Ed448 &&
                EdDsa::verify(pair448.publicKey(), msg(), EdDsa::sign(l448.privateKey(), msg()))) result = result | 64;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 RSA PKCS#8, 2 RSA PKCS#1 private, 4 RSA PKCS#1 public rejected as SPKI-only path wrong family,
    // 8 EC SEC1, 16 EC curves round trip, 32 X25519 public identity, 64 family mismatch rejected
    familyTest() : int {
        result: int = 0;
        none: EncryptionInputs! = new EncryptionInputs();
        nocb: NoEncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            rsa: RsaKeyPair! = RsaKeyPair::generate(2048u);
            p8: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(rsa.privateKey(), PrivateKeyExportOptions::pem());
            l: RsaKeyPair! = AsymmetricKeySerialization::loadRsaKeyPair(p8.copyBytes(), KeyLoadOptions::detect(), none, nocb);
            ct: unsigned byte[]! = RsaOaep::encrypt(rsa.publicKey(), msg());
            if (RsaOaep::decrypt(l.privateKey(), ct).size == 5u) result = result | 1;
            p1: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(rsa.privateKey(),
                PrivateKeyExportOptions::pem().withFormat(CryptoFormat::Pkcs1));
            l1: RsaPrivateKey! = AsymmetricKeySerialization::loadRsaPrivate(p1.copyBytes(), KeyLoadOptions::detect(), none, nocb);
            if (l1.modulusBits() == 2048u) result = result | 2;
            pub1: unsigned byte[]! = AsymmetricKeySerialization::exportPublic(rsa.publicKey(),
                PublicKeyExportOptions(CryptoEncoding::Pem, CryptoFormat::Pkcs1));
            pub1Key: RsaPublicKey! = AsymmetricKeySerialization::loadRsaPublic(pub1, KeyLoadOptions::detect());
            if (Hmac::constantTimeEquals(RsaOaep::decrypt(l1, RsaOaep::encrypt(pub1Key, msg())), msg()))
                result = result | 4;
            sha256: k::crypto::MessageDigestAlgorithm = MessageDigestAlgorithms::SHA256;
            ec: EcKeyPair! = EcKeyPair::generate(String("P-256"));
            s1: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(ec.privateKey(),
                PrivateKeyExportOptions::pem().withFormat(CryptoFormat::Sec1));
            le: EcKeyPair! = AsymmetricKeySerialization::loadEcKeyPair(s1.copyBytes(), KeyLoadOptions::detect(), none, nocb);
            sg: unsigned byte[]! = Ecdsa::sign(le.privateKey(), sha256, msg());
            if (Ecdsa::verify(ec.publicKey(), sha256, msg(), sg)) result = result | 8;
            names: String[]! = new String[6];
            names[0u] = String("P-384"); names[1u] = String("P-521"); names[2u] = String("secp256k1");
            names[3u] = String("brainpoolP256r1"); names[4u] = String("brainpoolP384r1");
            names[5u] = String("brainpoolP512r1");
            good: int = 0;
            i: unsigned int = 0u;
            while (i < 6u) {
                c: EcKeyPair! = EcKeyPair::generate(String(names[i]));
                d: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(c.privateKey(), PrivateKeyExportOptions::der());
                r: EcKeyPair! = AsymmetricKeySerialization::loadEcKeyPair(d.copyBytes(), KeyLoadOptions::detect(), none, nocb);
                if (r.privateKey().curve() == c.privateKey().curve()) good = good + 1;
                i = i + 1u;
            }
            if (good == 6) result = result | 16;
            xa: XKeyPair! = XKeyPair::x25519();
            xs: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(xa.privateKey(), PrivateKeyExportOptions::pem());
            xl: XKeyPair! = AsymmetricKeySerialization::loadXKeyPair(xs.copyBytes(), KeyLoadOptions::detect(), none, nocb);
            ra: unsigned byte[]! = xa.publicKey().octetParameter(String("pub"));
            rb: unsigned byte[]! = xl.publicKey().octetParameter(String("pub"));
            same: bool = ra.size == 32u && ra.size == rb.size;
            j: unsigned int = 0u;
            while (same && j < ra.size) { if (ra[j] != rb[j]) same = false; j = j + 1u; }
            hkdf: Hkdf! = Hkdf::SHA256();
            peer: XKeyPair! = XKeyPair::x25519();
            left: HkdfPrk! = KeyAgreement::x(xl.privateKey(), peer.publicKey(), hkdf);
            right: HkdfPrk! = KeyAgreement::x(peer.privateKey(), xa.publicKey(), hkdf);
            same = same && Hmac::constantTimeEquals(left.exportBytes(), right.exportBytes());
            x448: XKeyPair! = XKeyPair::x448();
            x448Bytes: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(
                x448.privateKey(), PrivateKeyExportOptions::der());
            x448Loaded: XKeyPair! = AsymmetricKeySerialization::loadXKeyPair(
                x448Bytes.copyBytes(), KeyLoadOptions::detect(), none, nocb);
            peer448: XKeyPair! = XKeyPair::x448();
            left448: HkdfPrk! = KeyAgreement::x(x448Loaded.privateKey(), peer448.publicKey(), hkdf);
            right448: HkdfPrk! = KeyAgreement::x(peer448.privateKey(), x448.publicKey(), hkdf);
            if (same && Hmac::constantTimeEquals(left448.exportBytes(), right448.exportBytes()))
                result = result | 32;
            try {
                AsymmetricKeySerialization::loadRsaPrivate(xs.copyBytes(), KeyLoadOptions::detect(), none, nocb);
            } catch (m: CryptoKeyMismatchException&) {
                result = result | 64;
            }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 PBKDF2 encrypted round trip (direct), 2 wrong password -> authentication, 4 scrypt round trip,
    // 8 inspect reports PBKDF2 cost 2000, 16 encrypted PEM label, 32 missing password -> missing input,
    // 64 callback only, 128 direct beats callback (0 calls), 256 empty password valid
    encryptedTest() : int {
        result: int = 0;
        try {
            pair: EdKeyPair! = EdKeyPair::ed25519();
            direct: EncryptionInputs! = new EncryptionInputs();
            direct.setPassword(pw(String("pass")));
            enc: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(), fast(), direct);
            back: PrivateKey! = AsymmetricKeySerialization::loadPrivate(enc, KeyLoadOptions::detect(), direct);
            if (back.keyType() == AsymmetricKeyType::Ed25519) result = result | 1;
            wrong: EncryptionInputs! = new EncryptionInputs();
            wrong.setPassword(pw(String("nope")));
            try {
                AsymmetricKeySerialization::loadPrivate(enc, KeyLoadOptions::detect(), wrong);
            } catch (a: CryptoAuthenticationException&) {
                result = result | 2;
            }
            sc: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(),
                fast().withPbes2(Pbes2Options::scryptProfileV1().withCost(1024uL)), direct);
            if (AsymmetricKeySerialization::loadPrivate(sc, KeyLoadOptions::detect(), direct).keyType() == AsymmetricKeyType::Ed25519) result = result | 4;
            info: KeyEncodingInfo = AsymmetricKeySerialization::inspect(enc, KeyLoadOptions::detect());
            if (info.encrypted() && info.kdf() == Pbes2Kdf::Pbkdf2 && info.cost() == 2000uL && info.saltSize() == 16uL) result = result | 8;
            if (enc[11u] == 69) result = result | 16;
            try {
                AsymmetricKeySerialization::loadPrivate(enc, KeyLoadOptions::detect());
            } catch (m: CryptoMissingInputException&) {
                result = result | 32;
            }
            cb: CountingCallback! = new CountingCallback(0);
            if (AsymmetricKeySerialization::loadPrivate(AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(), fast(), cb),
                    KeyLoadOptions::detect(), cb).keyType() == AsymmetricKeyType::Ed25519) result = result | 64;
            cb2: CountingCallback! = new CountingCallback(0);
            AsymmetricKeySerialization::loadPrivate(enc, KeyLoadOptions::detect(), direct, cb2);
            if (cb2.calls == 0) result = result | 128;
            cb3: CountingCallback! = new CountingCallback(4);
            emptyEnc: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(), fast(), cb3);
            if (AsymmetricKeySerialization::loadPrivate(emptyEnc, KeyLoadOptions::detect(), cb3).keyType() == AsymmetricKeyType::Ed25519) result = result | 256;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 cancelled, 2 not provided -> missing, 4 callback exception propagates, 8 unencrypted never calls callback,
    // 16 explicit salt and IV are used (same output twice), 32 invalid salt rejected before callback,
    // 64 salt resolved by callback, 128 invalid IV rejected
    callbackTest() : int {
        result: int = 0;
        try {
            pair: EdKeyPair! = EdKeyPair::ed25519();
            cbCancel: CountingCallback! = new CountingCallback(2);
            cbNone: CountingCallback! = new CountingCallback(1);
            cbThrow: CountingCallback! = new CountingCallback(3);
            try {
                AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(), fast(), cbCancel);
            } catch (c: CryptoInputCancelledException&) { result = result | 1; }
            try {
                AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(), fast(), cbNone);
            } catch (m: CryptoMissingInputException&) { result = result | 2; }
            try {
                AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(), fast(), cbThrow);
            } catch (s: CryptoStateException&) { result = result | 4; }
            plain: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(pair.privateKey(), PrivateKeyExportOptions::pem());
            cb: CountingCallback! = new CountingCallback(0);
            AsymmetricKeySerialization::loadPrivate(plain.copyBytes(), KeyLoadOptions::detect(), cb);
            if (cb.calls == 0) result = result | 8;
            inputs: EncryptionInputs! = new EncryptionInputs();
            inputs.setPassword(pw(String("p")));
            salt: unsigned byte[]! = new unsigned byte[16];
            iv: unsigned byte[]! = new unsigned byte[16];
            inputs.set(EncryptionInputKind::Salt, SecretBytes::copyOf(salt));
            inputs.set(EncryptionInputKind::Iv, SecretBytes::copyOf(iv));
            e1: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(), fast().withEncoding(CryptoEncoding::Der), inputs);
            e2: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(), fast().withEncoding(CryptoEncoding::Der), inputs);
            same: bool = e1.size == e2.size;
            i: unsigned int = 0u;
            while (same && i < e1.size) { if (e1[i] != e2[i]) same = false; i = i + 1u; }
            if (same) result = result | 16;
            publicInputs: EncryptionInputs! = new EncryptionInputs();
            publicInputs.setPassword(pw(String("p")));
            publicCallback: PublicInputsCallback! = new PublicInputsCallback();
            fromCallback: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateEncrypted(
                pair.privateKey(), fast().withEncoding(CryptoEncoding::Der), publicInputs, publicCallback);
            if (publicCallback.calls == 2 && Hmac::constantTimeEquals(e1, fromCallback))
                result = result | 64;
            shortSalt: EncryptionInputs! = new EncryptionInputs();
            shortSalt.set(EncryptionInputKind::Salt, SecretBytes::copyOf(new unsigned byte[4]));
            cb4: CountingCallback! = new CountingCallback(0);
            try {
                AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(), fast(), shortSalt, cb4);
            } catch (v: CryptoInvalidInputException&) {
                if (cb4.calls == 0) result = result | 32;
            }
            badIv: EncryptionInputs! = new EncryptionInputs();
            badIv.setPassword(pw(String("p")));
            badIv.set(EncryptionInputKind::Iv, SecretBytes::copyOf(new unsigned byte[8]));
            try {
                AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(), fast(), badIv);
            } catch (v: CryptoInvalidInputException&) { result = result | 128; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 malformed DER, 2 truncated PEM, 4 trailing garbage after PEM, 8 SHA-1 PRF cost over limit rejected,
    // 16 input limit, 32 low RSA bits policy, 64 unencrypted export is a distinct explicit call
    rejectionTest() : int {
        result: int = 0;
        try {
            pair: EdKeyPair! = EdKeyPair::ed25519();
            junk: unsigned byte[]! = new unsigned byte[4];
            junk[0u] = 0x30; junk[1u] = 0x05;
            try { AsymmetricKeySerialization::loadPublic(junk, KeyLoadOptions::detect()); }
            catch (m: CryptoMalformedInputException&) { result = result | 1; }
            pem: unsigned byte[]! = AsymmetricKeySerialization::exportPublic(pair.publicKey(), PublicKeyExportOptions::pem());
            cut: unsigned byte[]! = new unsigned byte[pem.size - 20u];
            i: unsigned int = 0u;
            while (i < cut.size) { cut[i] = pem[i]; i = i + 1u; }
            try { AsymmetricKeySerialization::loadPublic(cut, KeyLoadOptions::detect()); }
            catch (m: CryptoMalformedInputException&) { result = result | 2; }
            tail: unsigned byte[]! = new unsigned byte[pem.size + 3u];
            i = 0u;
            while (i < pem.size) { tail[i] = pem[i]; i = i + 1u; }
            tail[pem.size] = 'x'; tail[pem.size + 1u] = 'y'; tail[pem.size + 2u] = 'z';
            try { AsymmetricKeySerialization::loadPublic(tail, KeyLoadOptions::detect()); }
            catch (m: CryptoMalformedInputException&) { result = result | 4; }
            try {
                AsymmetricKeySerialization::loadPublic(pem, KeyLoadOptions::detect().withPolicy(CryptoLoadPolicy::defaults().withMaxInput(10uL)));
            } catch (l: CryptoLimitException&) { result = result | 16; }
            rsa: RsaKeyPair! = RsaKeyPair::generate(2048u);
            rp: unsigned byte[]! = AsymmetricKeySerialization::exportPublic(rsa.publicKey(), PublicKeyExportOptions::der());
            try {
                AsymmetricKeySerialization::loadRsaPublic(rp, KeyLoadOptions::detect().withPolicy(CryptoLoadPolicy::defaults().withRsaBits(3072uL, 4096uL)));
            } catch (l: CryptoLimitException&) { result = result | 32; }
            limitInputs: EncryptionInputs! = new EncryptionInputs();
            limitInputs.setPassword(pw(String("x")));
            try {
                AsymmetricKeySerialization::exportPrivateEncrypted(pair.privateKey(), fast().withPolicy(CryptoLoadPolicy::defaults().withMaxCpu(10uL)),
                    limitInputs);
            } catch (l: CryptoLimitException&) { result = result | 8; }
            clear: SecretBytes! = AsymmetricKeySerialization::exportPrivateUnencrypted(
                pair.privateKey(), PrivateKeyExportOptions::der());
            clearBytes: unsigned byte[]! = clear.copyBytes();
            if (!AsymmetricKeySerialization::inspect(clearBytes, KeyLoadOptions::detect()).encrypted()
                && AsymmetricKeySerialization::loadPrivate(clearBytes, KeyLoadOptions::detect()).keyType()
                    == AsymmetricKeyType::Ed25519) result = result | 64;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 Ed, 2 RSA, 4 X, 8 EC generic pair dispatch, 16 encrypted generic load with inputs,
    // 32 encrypted export without inputs/callback is missing (not plaintext),
    // 64 encrypted generic load without inputs is missing, 128 capability catalogue
    genericTest() : int {
        result: int = 0;
        try {
            ed: EdKeyPair! = EdKeyPair::ed25519();
            rsa: RsaKeyPair! = RsaKeyPair::generate(2048u);
            x: XKeyPair! = XKeyPair::x25519();
            ec: EcKeyPair! = EcKeyPair::generate(String("P-256"));
            o: KeyLoadOptions = KeyLoadOptions::detect();
            e: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateUnencrypted(ed.privateKey(), PrivateKeyExportOptions::pem()).copyBytes();
            r: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateUnencrypted(rsa.privateKey(), PrivateKeyExportOptions::der()).copyBytes();
            xb: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateUnencrypted(x.privateKey(), PrivateKeyExportOptions::pem()).copyBytes();
            cb: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateUnencrypted(ec.privateKey(), PrivateKeyExportOptions::pem()).copyBytes();
            if (AsymmetricKeySerialization::loadKeyPair(e, o).keyType() == AsymmetricKeyType::Ed25519) result = result | 1;
            if (AsymmetricKeySerialization::loadKeyPair(r, o).keyType() == AsymmetricKeyType::Rsa) result = result | 2;
            if (AsymmetricKeySerialization::loadKeyPair(xb, o).keyType() == AsymmetricKeyType::X25519) result = result | 4;
            if (AsymmetricKeySerialization::loadKeyPair(cb, o).keyType() == AsymmetricKeyType::Ec) result = result | 8;
            inputs: EncryptionInputs! = new EncryptionInputs();
            inputs.setPassword(pw(String("secret")));
            enc: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateEncrypted(ed.privateKey(), fast(), inputs);
            if (AsymmetricKeySerialization::loadKeyPair(enc, o, inputs).keyType() == AsymmetricKeyType::Ed25519) result = result | 16;
            try { AsymmetricKeySerialization::exportPrivateEncrypted(ed.privateKey(), fast()); }
            catch (m: CryptoMissingInputException&) { result = result | 32; }
            try { AsymmetricKeySerialization::loadKeyPair(enc, o); }
            catch (m: CryptoMissingInputException&) { result = result | 64; }
            caps: CryptoSerializationCapabilities! = CryptoSerializationCapabilities::snapshot();
            if (caps.supportsExport(AsymmetricKeyType::Ed25519, String("Ed25519"), SerializationRole::Private,
                    CryptoFormat::Pkcs8, CryptoEncoding::Pem, CryptoProtection::Pbes2)
                && caps.supportsLoad(AsymmetricKeyType::Rsa, String(""), SerializationRole::Private,
                    CryptoFormat::Pkcs1, CryptoEncoding::Pem, CryptoProtection::TraditionalPem)
                && !caps.supportsLoad(AsymmetricKeyType::Rsa, String(""), SerializationRole::Public,
                    CryptoFormat::Raw, CryptoEncoding::Raw, CryptoProtection::None)
                && !caps.supportsLoad(AsymmetricKeyType::Ec, String("brainpoolP256r1"), SerializationRole::Public,
                    CryptoFormat::OpensshPublic, CryptoEncoding::SshText, CryptoProtection::None)
                && caps.count() > 0u) result = result | 128;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
    // Catalogue matrix. 1 RSA public PKCS#1 DER+PEM, 2 EC SEC1 and brainpool/JWK/SSH negatives,
    // 4 RSA format lists, 8 Pbes2 protection witnessed (None+Pbes2 for PKCS#8),
    // 16 every row is queryable and public rows are never protected, 32 PKCS#12 any family/curve,
    // 64 JWK secp256k1 yes but Ed448 OpenSSH no
    capabilityMatrixTest() : int {
        result: int = 0;
        try {
            caps: CryptoSerializationCapabilities! = CryptoSerializationCapabilities::snapshot();
            rsa: AsymmetricKeyType = AsymmetricKeyType::Rsa;
            empty: String = String("");
            if (caps.supportsLoad(rsa, empty, SerializationRole::Public, CryptoFormat::Pkcs1, CryptoEncoding::Der, CryptoProtection::None)
                && caps.supportsExport(rsa, empty, SerializationRole::Public, CryptoFormat::Pkcs1, CryptoEncoding::Pem, CryptoProtection::None))
                result = result | 1;
            if (caps.supportsLoad(AsymmetricKeyType::Ec, String("P-256"), SerializationRole::Private, CryptoFormat::Sec1, CryptoEncoding::Der, CryptoProtection::None)
                && !caps.supportsLoad(AsymmetricKeyType::Ec, String("P-256"), SerializationRole::Private, CryptoFormat::Pkcs1, CryptoEncoding::Der, CryptoProtection::None)
                && !caps.supportsLoad(AsymmetricKeyType::Ec, String("brainpoolP256r1"), SerializationRole::Private, CryptoFormat::Jwk, CryptoEncoding::Json, CryptoProtection::None)
                && !caps.supportsLoad(AsymmetricKeyType::Ec, String("secp256k1"), SerializationRole::Private, CryptoFormat::OpensshPrivate, CryptoEncoding::SshText, CryptoProtection::None))
                result = result | 2;
            if (caps.formats(rsa, empty, SerializationRole::Public).size() == 4u
                && caps.formats(rsa, empty, SerializationRole::Private).size() == 5u) result = result | 4;
            if (caps.protections(rsa, empty, SerializationRole::Private, CryptoFormat::Pkcs8).size() == 2u
                && caps.protections(rsa, empty, SerializationRole::Public, CryptoFormat::Spki).size() == 1u) result = result | 8;
            ok: bool = caps.count() > 0u;
            i: unsigned int = 0u;
            while (i < caps.count()) {
                c: SerializationCapability = caps.at(i);
                if (!caps.supportsLoad(c.keyType(), c.curve(), c.role(), c.format(), c.encoding(), c.protection())) ok = false;
                if (c.role() == SerializationRole::Public && c.protection() != CryptoProtection::None) ok = false;
                i = i + 1u;
            }
            if (ok) result = result | 16;
            if (caps.supportsExport(AsymmetricKeyType::Ed448, String("Ed448"), SerializationRole::Private, CryptoFormat::Pkcs12, CryptoEncoding::Der, CryptoProtection::Pkcs12)
                && caps.supportsExport(AsymmetricKeyType::Ec, String("secp256k1"), SerializationRole::Private, CryptoFormat::Pkcs12, CryptoEncoding::Der, CryptoProtection::Pkcs12)) result = result | 32;
            if (caps.supportsExport(AsymmetricKeyType::Ec, String("secp256k1"), SerializationRole::Public, CryptoFormat::Jwk, CryptoEncoding::Json, CryptoProtection::None)
                && !caps.supportsExport(AsymmetricKeyType::Ed448, String("Ed448"), SerializationRole::Public, CryptoFormat::OpensshPublic, CryptoEncoding::SshText, CryptoProtection::None)) result = result | 64;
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

TEST_CASE("Ed keys round-trip through PEM, DER, raw and public-only keypair reconstruction",
          "[crypto][serialization]") {
    CHECK(run("edTest") == 127);
}

TEST_CASE("RSA, EC (curves), X keys round-trip and reject family mismatch",
          "[crypto][serialization]") {
    CHECK(run("familyTest") == 127);
}

TEST_CASE("PBES2 PKCS#8 encryption with direct, callback and empty inputs",
          "[crypto][serialization]") {
    CHECK(run("encryptedTest") == 511);
}

TEST_CASE("Callback cancellation, absence, exceptions and explicit salt/IV inputs",
          "[crypto][serialization]") {
    CHECK(run("callbackTest") == 255);
}

TEST_CASE("Malformed input, limits and policy rejections", "[crypto][serialization]") {
    CHECK(run("rejectionTest") == 127);
}

TEST_CASE("Generic keypair dispatch, no-input encrypted export and serialization capabilities",
          "[crypto][serialization]") {
    CHECK(run("genericTest") == 255);
}

TEST_CASE("Serialization capability matrix: witnessed protections and per-format restrictions",
          "[crypto][serialization]") {
    CHECK(run("capabilityMatrixTest") == 127);
}
