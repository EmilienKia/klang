/*
 * K Language crypto X.509 serial allocation and request approval integration tests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */

#include <catch2/catch_all.hpp>

#include <memory>
#include <string>

#include "crypto_test_helpers.hpp"

namespace {

std::string testSource() {
    static const char* body = R"K(
    instant(seconds: long) : k::time::Instant {
        return k::time::Instant::fromPosixTimestamp(k::time::PosixTimestamp::ofSeconds(seconds));
    }
    same(a: const unsigned byte[], b: const unsigned byte[]) : bool {
        if (a.size != b.size) return false;
        i: unsigned int = 0u;
        while (i < a.size) { if (a[i] != b[i]) return false; i = i + 1u; }
        return true;
    }
    bytes(size: unsigned int, last: unsigned int) : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[size];
        if (size != 0u) out[size - 1u] = (unsigned byte) last;
        return out;
    }
    name(commonName: const String&) : X509Name! throws(CryptoException) {
        builder: X509NameBuilder;
        builder.organization(String("Example"));
        builder.commonName(commonName);
        return builder.build();
    }
    usage(bit: X509KeyUsageBit) : X509KeyUsage {
        value: X509KeyUsage = X509KeyUsage::none();
        return value.with(bit);
    }
    caBuilder() : X509CertificateBuilder! throws(CryptoException) {
        builder: X509CertificateBuilder! = new X509CertificateBuilder();
        subject: X509Name! = name(String("Issuance CA"));
        builder.subject(subject);
        builder.validity(instant(1700000000L), instant(4102444800L));
        builder.certificateAuthority(0u);
        builder.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
        return builder;
    }
    leafBuilder(spki: const OwnedPublicKey&) : X509CertificateBuilder! throws(CryptoException) {
        builder: X509CertificateBuilder! = new X509CertificateBuilder();
        subject: X509Name! = name(String("issuance.example.org"));
        builder.subject(subject);
        builder.validity(instant(1700000000L), instant(2000000000L));
        builder.endEntity();
        builder.keyUsage(usage(X509KeyUsageBit::DigitalSignature));
        builder.subjectPublicKey(spki);
        return builder;
    }
    request(key: const EdPrivateKey&, subject: const String&, withExtension: bool)
            : X509CertificateRequest! throws(CryptoException) {
        b: X509CertificateRequestBuilder;
        commonName: X509Name! = name(subject);
        b.subject(commonName);
        if (withExtension) b.addExtension(String("1.3.6.1.4.1.99999.7"), false, bytes(1u, 5u));
        return b.signEdDsa(key);
    }
    tampered(source: const X509CertificateRequest&) : X509CertificateRequest! throws(CryptoException) {
        der: unsigned byte[]! = source.der();
        der[der.size - 1u] = (unsigned byte) ((unsigned int) der[der.size - 1u] ^ 1u);
        return X509CertificateRequest::load(der);
    }
    fast() : PrivateKeyExportOptions {
        return PrivateKeyExportOptions::pem().withPbes2(Pbes2Options::profileV1().withCost(2000uL));
    }

    // Loads the signing key through the callback, then signs; the allocator is reached only if the load succeeds.
    signWithLoadedKey(encrypted: const unsigned byte[], callback: EncryptionInputCallback&, issuer: const X509Certificate&,
            subjectKey: const OwnedPublicKey&, allocator: X509SerialAllocator&) : X509Certificate! throws(CryptoException) {
        key: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(encrypted, KeyLoadOptions::detect(), callback);
        builder: X509CertificateBuilder! = leafBuilder(subjectKey);
        return builder.signEdDsa(issuer, key, allocator);
    }

    class SerialSource : public X509SerialAllocator {
    public:
        calls: int;
        mode: int; // 0 serial 0,0,7; 1 throw; 2 null; 3 empty; 4 all zero; 5 21 octets; 6 20 octets with high bit
        selfSigned: bool;
        ca: bool;
        issuer: unsigned byte[]!;
        subject: unsigned byte[]!;
        SerialSource(m: int) : calls(0), mode(m), selfSigned(false), ca(false) {}
        override allocate(request: const X509SerialRequest&) : unsigned byte[]! throws(CryptoException) {
            calls = calls + 1;
            selfSigned = request.isSelfSigned();
            ca = request.isCertificateAuthority();
            issuer = request.issuerDer();
            subject = request.subjectDer();
            if (mode == 1) throw CryptoStateException();
            if (mode == 2) return null;
            if (mode == 3) return bytes(0u, 0u);
            if (mode == 4) return bytes(4u, 0u);
            if (mode == 5) {
                long21: unsigned byte[]! = bytes(21u, 1u);
                long21[0u] = 1;
                return long21;
            }
            if (mode == 6) {
                high: unsigned byte[]! = bytes(20u, 1u);
                high[0u] = 128;
                return high;
            }
            return bytes(3u, 7u);
        }
    }

    class Approver : public X509CertificateRequestApproval {
    public:
        calls: int;
        mode: int; // 0 approve, 1 deny, 2 throw
        Approver(m: int) : calls(0), mode(m) {}
        override approve(request: const X509CertificateRequest&) : bool throws(CryptoException) {
            calls = calls + 1;
            if (mode == 2) throw CryptoStateException();
            return mode == 0;
        }
    }

    class PasswordSource : public EncryptionInputCallback {
    public:
        calls: int;
        mode: int; // 0 provide, 1 not provided, 2 throw, 3 provide another password
        sawPassword: bool;
        PasswordSource(m: int) : calls(0), mode(m), sawPassword(false) {}
        override resolve(request: const EncryptionInputRequest&) : EncryptionInputResult! throws(CryptoException) {
            calls = calls + 1;
            if (mode == 2) throw CryptoStateException();
            if (request.kind() != EncryptionInputKind::Password || mode == 1) return EncryptionInputResult::notProvided();
            sawPassword = true;
            if (mode == 3) return EncryptionInputResult::provided(SecretBytes::utf8(String("other-pass")));
            return EncryptionInputResult::provided(SecretBytes::utf8(String("ca-pass")));
        }
    }

    // 1 self-signed request data and serial, 2 issued request data and serial, 3 allocator not retained,
    // 4 thrown error propagates and leaves the builder reusable, 5 five invalid serials refused,
    // 6 explicit serial refused beside an allocator, 7 policy (signed and self-signed), CA-issuer and key checks precede the callback,
    // 8 callback-free serial paths are unchanged, 256 ECDSA overloads, 512 RSA-PSS overloads
    allocatorTest() : int {
        result: int = 0;
        try {
            caPair: EdKeyPair! = EdKeyPair::ed25519();
            caKey: EdPrivateKey! = caPair.privateKey();
            caPub: EdPublicKey! = caPair.publicKey();
            leafPair: EdKeyPair! = EdKeyPair::ed25519();
            leafPub: EdPublicKey! = leafPair.publicKey();

            ca: X509CertificateBuilder! = caBuilder();
            selfSource: SerialSource! = new SerialSource(0);
            root: X509Certificate! = ca.selfSignEdDsa(caKey, selfSource);
            rootSerial: unsigned byte[]! = root.serialNumber();
            if (selfSource.calls == 1 && selfSource.selfSigned && selfSource.ca && same(selfSource.issuer, selfSource.subject) &&
                same(selfSource.subject, root.subjectDer()) && rootSerial.size == 1u && rootSerial[0u] == 7 &&
                EdDsa::verify(caPub, root.tbsDer(), root.signature())) result = result | 1;

            leaf: X509CertificateBuilder! = leafBuilder(leafPub);
            issuedSource: SerialSource! = new SerialSource(0);
            issued: X509Certificate! = leaf.signEdDsa(root, caKey, issuedSource);
            issuedSerial: unsigned byte[]! = issued.serialNumber();
            if (issuedSource.calls == 1 && !issuedSource.selfSigned && !issuedSource.ca &&
                same(issuedSource.issuer, root.subjectDer()) && same(issuedSource.subject, issued.subjectDer()) &&
                issuedSerial.size == 1u && issuedSerial[0u] == 7 &&
                EdDsa::verify(caPub, issued.tbsDer(), issued.signature())) result = result | 2;

            plain: X509Certificate! = leaf.signEdDsa(root, caKey);
            if (issuedSource.calls == 1 && plain.serialNumber().size == 20u) result = result | 4;

            thrown: SerialSource! = new SerialSource(1);
            thrownRefused: bool = false;
            try { leaf.signEdDsa(root, caKey, thrown); } catch (e: CryptoStateException&) { thrownRefused = true; }
            again: X509Certificate! = leaf.signEdDsa(root, caKey);
            if (thrownRefused && thrown.calls == 1 && again.serialNumber().size == 20u) result = result | 8;

            refused: int = 0;
            mode: int = 2;
            while (mode <= 6) {
                invalid: SerialSource! = new SerialSource(mode);
                try { leaf.signEdDsa(root, caKey, invalid); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
                mode = mode + 1;
            }
            if (refused == 5) result = result | 16;

            explicit: X509CertificateBuilder! = leafBuilder(leafPub);
            explicit.serial(bytes(1u, 5u));
            unused: SerialSource! = new SerialSource(0);
            explicitRefused: bool = false;
            try { explicit.signEdDsa(root, caKey, unused); } catch (e: CryptoInvalidInputException&) { explicitRefused = true; }
            if (explicitRefused && unused.calls == 0) result = result | 32;

            early: int = 0;
            notReached: SerialSource! = new SerialSource(0);
            noValidity: X509CertificateBuilder! = new X509CertificateBuilder();
            noValidity.subjectPublicKey(leafPub);
            try { noValidity.signEdDsa(root, caKey, notReached); } catch (e: CryptoInvalidInputException&) { early = early + 1; }
            selfRefused: X509CertificateBuilder! = new X509CertificateBuilder();
            try { selfRefused.selfSignEdDsa(caKey, notReached); } catch (e: CryptoInvalidInputException&) { early = early + 1; }
            endPair: EdKeyPair! = EdKeyPair::ed25519();
            endKey: EdPrivateKey! = endPair.privateKey();
            endPub: EdPublicKey! = endPair.publicKey();
            endSource: X509CertificateBuilder! = leafBuilder(endPub);
            endEntity: X509Certificate! = endSource.signEdDsa(root, caKey);
            try { leaf.signEdDsa(endEntity, endKey, notReached); } catch (e: CryptoInvalidInputException&) { early = early + 1; }
            otherPair: EdKeyPair! = EdKeyPair::ed25519();
            otherKey: EdPrivateKey! = otherPair.privateKey();
            try { leaf.signEdDsa(root, otherKey, notReached); } catch (e: CryptoKeyMismatchException&) { early = early + 1; }
            if (early == 4 && notReached.calls == 0) result = result | 64;

            fixed: X509CertificateBuilder! = leafBuilder(leafPub);
            fixed.serial(bytes(1u, 5u));
            fixedCert: X509Certificate! = fixed.signEdDsa(root, caKey);
            fixed.randomSerial();
            randomCert: X509Certificate! = fixed.signEdDsa(root, caKey);
            fixedSerial: unsigned byte[]! = fixedCert.serialNumber();
            randomSerial: unsigned byte[]! = randomCert.serialNumber();
            if (fixedSerial.size == 1u && fixedSerial[0u] == 5 && randomSerial.size == 20u) result = result | 128;

            ecPair: EcKeyPair! = EcKeyPair::P256();
            ecKey: EcPrivateKey! = ecPair.privateKey();
            ecPub: EcPublicKey! = ecPair.publicKey();
            ecSelf: SerialSource! = new SerialSource(0);
            ecCa: X509CertificateBuilder! = caBuilder();
            ecRoot: X509Certificate! = ecCa.selfSignEcdsa(ecKey, String("SHA-256"), ecSelf);
            ecIssuedSource: SerialSource! = new SerialSource(0);
            ecLeaf: X509CertificateBuilder! = leafBuilder(leafPub);
            ecIssued: X509Certificate! = ecLeaf.signEcdsa(ecRoot, ecKey, String("SHA-384"), ecIssuedSource);
            ecRootSerial: unsigned byte[]! = ecRoot.serialNumber();
            ecIssuedSerial: unsigned byte[]! = ecIssued.serialNumber();
            if (ecSelf.calls == 1 && ecSelf.selfSigned && ecIssuedSource.calls == 1 && !ecIssuedSource.selfSigned &&
                ecRootSerial.size == 1u && ecRootSerial[0u] == 7 && ecIssuedSerial[0u] == 7 &&
                Ecdsa::verify(ecPub, String("SHA-256"), ecRoot.tbsDer(), ecRoot.signature()) &&
                Ecdsa::verify(ecPub, String("SHA-384"), ecIssued.tbsDer(), ecIssued.signature())) result = result | 256;

            rsaPair: RsaKeyPair! = RsaKeyPair::generate(2048u);
            rsaKey: RsaPrivateKey! = rsaPair.privateKey();
            rsaPub: RsaPublicKey! = rsaPair.publicKey();
            rsaSelf: SerialSource! = new SerialSource(0);
            rsaCa: X509CertificateBuilder! = caBuilder();
            rsaRoot: X509Certificate! = rsaCa.selfSignRsaPss(rsaKey, String("SHA-256"), rsaSelf);
            rsaIssuedSource: SerialSource! = new SerialSource(0);
            rsaLeaf: X509CertificateBuilder! = leafBuilder(leafPub);
            rsaIssued: X509Certificate! = rsaLeaf.signRsaPss(rsaRoot, rsaKey, String("SHA-256"), rsaIssuedSource);
            rsaRootSerial: unsigned byte[]! = rsaRoot.serialNumber();
            rsaIssuedSerial: unsigned byte[]! = rsaIssued.serialNumber();
            if (rsaSelf.calls == 1 && rsaSelf.selfSigned && rsaIssuedSource.calls == 1 && !rsaIssuedSource.selfSigned &&
                rsaRootSerial[0u] == 7 && rsaIssuedSerial[0u] == 7 &&
                RsaPss::verify(rsaPub, String("SHA-256"), rsaRoot.tbsDer(), rsaRoot.signature()) &&
                RsaPss::verify(rsaPub, String("SHA-256"), rsaIssued.tbsDer(), rsaIssued.signature())) result = result | 512;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 approval then issuance, 2 callback-free overload is equivalent, 3 tampered request never reaches the
    // callback, 4 policy refusal never reaches the callback, 5 denial, 6 denial leaves the builder unchanged,
    // 7 thrown error propagates, 8 thrown error leaves the builder unchanged
    approvalTest() : int {
        result: int = 0;
        try {
            caPair: EdKeyPair! = EdKeyPair::ed25519();
            caKey: EdPrivateKey! = caPair.privateKey();
            caPub: EdPublicKey! = caPair.publicKey();
            leafPair: EdKeyPair! = EdKeyPair::ed25519();
            leafKey: EdPrivateKey! = leafPair.privateKey();
            leafSpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(leafKey, PublicKeyExportOptions::der());
            ca: X509CertificateBuilder! = caBuilder();
            root: X509Certificate! = ca.selfSignEdDsa(caKey);

            csr: X509CertificateRequest! = request(leafKey, String("approved.example.org"), true);
            policy: X509CertificateRequestPolicy;
            policy.copySubject(true);
            policy.allowExtension(String("1.3.6.1.4.1.99999.7"));

            approved: X509CertificateBuilder! = new X509CertificateBuilder();
            approved.validity(instant(1700000000L), instant(2000000000L));
            approved.serial(bytes(1u, 9u));
            ok: Approver! = new Approver(0);
            approved.fromRequest(csr, policy, ok);
            cert: X509Certificate! = approved.signEdDsa(root, caKey);

            legacy: X509CertificateBuilder! = new X509CertificateBuilder();
            legacy.validity(instant(1700000000L), instant(2000000000L));
            legacy.serial(bytes(1u, 9u));
            legacy.fromRequest(csr, policy);
            legacyCert: X509Certificate! = legacy.signEdDsa(root, caKey);

            if (ok.calls == 1 && cert.indexOfExtension(String("1.3.6.1.4.1.99999.7")) >= 0 &&
                same(cert.subjectDer(), csr.subjectDer()) && same(cert.subjectPublicKeyInfoDer(), leafSpki) &&
                EdDsa::verify(caPub, cert.tbsDer(), cert.signature())) result = result | 1;
            if (same(cert.der(), legacyCert.der())) result = result | 2;

            forgedApprover: Approver! = new Approver(0);
            forgedBuilder: X509CertificateBuilder! = new X509CertificateBuilder();
            try { forgedBuilder.fromRequest(tampered(csr), policy, forgedApprover); }
            catch (e: CryptoAuthenticationException&) { if (forgedApprover.calls == 0) result = result | 4; }

            denyAll: X509CertificateRequestPolicy;
            policyApprover: Approver! = new Approver(0);
            policyBuilder: X509CertificateBuilder! = new X509CertificateBuilder();
            try { policyBuilder.fromRequest(csr, denyAll, policyApprover); }
            catch (e: CryptoInvalidInputException&) { if (policyApprover.calls == 0) result = result | 8; }

            baseline: X509CertificateBuilder! = new X509CertificateBuilder();
            beforeName: X509Name! = name(String("Before"));
            baseline.subject(beforeName);
            baseline.validity(instant(1700000000L), instant(2000000000L));
            baseline.serial(bytes(1u, 1u));
            before: X509Certificate! = baseline.selfSignEdDsa(caKey);

            deny: Approver! = new Approver(1);
            try { baseline.fromRequest(csr, policy, deny); }
            catch (e: X509IssuanceDeniedException&) { if (deny.calls == 1) result = result | 16; }
            afterDenial: X509Certificate! = baseline.selfSignEdDsa(caKey);
            if (same(before.der(), afterDenial.der())) result = result | 32;

            thrower: Approver! = new Approver(2);
            try { baseline.fromRequest(csr, policy, thrower); }
            catch (e: CryptoStateException&) { if (thrower.calls == 1) result = result | 64; }
            afterThrow: X509Certificate! = baseline.selfSignEdDsa(caKey);
            if (same(before.der(), afterThrow.der())) result = result | 128;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Encrypted signing keys are loaded by the existing EncryptionInputCallback mechanism, owned by the caller
    // 1 encrypted key signs through a serial allocator, 2 the callback was asked for the password,
    // 4 missing password refused, 8 callback exception propagates, 16 no allocator call on a failed key load,
    // 32 wrong password refused
    passwordTest() : int {
        result: int = 0;
        try {
            caPair: EdKeyPair! = EdKeyPair::ed25519();
            caKey: EdPrivateKey! = caPair.privateKey();
            caPub: EdPublicKey! = caPair.publicKey();
            leafPair: EdKeyPair! = EdKeyPair::ed25519();
            leafPub: EdPublicKey! = leafPair.publicKey();
            ca: X509CertificateBuilder! = caBuilder();
            root: X509Certificate! = ca.selfSignEdDsa(caKey);

            exporter: PasswordSource! = new PasswordSource(0);
            encrypted: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateEncrypted(caKey, fast(), exporter);

            loader: PasswordSource! = new PasswordSource(0);
            loaded: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(encrypted, KeyLoadOptions::detect(), loader);
            serials: SerialSource! = new SerialSource(0);
            leaf: X509CertificateBuilder! = leafBuilder(leafPub);
            cert: X509Certificate! = leaf.signEdDsa(root, loaded, serials);
            if (serials.calls == 1 && EdDsa::verify(caPub, cert.tbsDer(), cert.signature())) result = result | 1;
            if (loader.sawPassword && loader.calls >= 1) result = result | 2;

            guarded: SerialSource! = new SerialSource(0);
            missing: PasswordSource! = new PasswordSource(1);
            try { signWithLoadedKey(encrypted, missing, root, leafPub, guarded); }
            catch (e: CryptoMissingInputException&) { result = result | 4; }
            failing: PasswordSource! = new PasswordSource(2);
            try { signWithLoadedKey(encrypted, failing, root, leafPub, guarded); }
            catch (e: CryptoStateException&) { result = result | 8; }
            wrong: PasswordSource! = new PasswordSource(3);
            try { signWithLoadedKey(encrypted, wrong, root, leafPub, guarded); }
            catch (e: CryptoException&) { result = result | 32; }
            if (guarded.calls == 0 && missing.calls >= 1 && failing.calls >= 1) result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
)K";

    return std::string("    module __x509_issuance_test__;\n    import k::crypto;\n") + body;
}

struct Harness {
    std::unique_ptr<k::model::gen::jit> jit;
    Harness() {
        static const std::string source = testSource();
        jit = gen_jit_with_crypto(source);
    }
};

Harness& harness() {
    static Harness h;
    return h;
}

int run(const char* name) {
    auto& h = harness();
    REQUIRE(h.jit);
    auto fn = h.jit->lookup_symbol<int(*)()>(name);
    REQUIRE(fn);
    return fn();
}

}  // namespace

TEST_CASE("X.509 serial allocation is operation-scoped, validated and ordered after policy checks",
          "[crypto][x509][issuance][serial]") {
    CHECK(run("allocatorTest") == 1023);
}

TEST_CASE("X.509 request approval runs after signature and policy checks and leaves the builder unchanged on refusal",
          "[crypto][x509][issuance][approval]") {
    CHECK(run("approvalTest") == 255);
}

TEST_CASE("X.509 signing keys protected by a password are loaded through the existing input callback",
          "[crypto][x509][issuance][password]") {
    CHECK(run("passwordTest") == 63);
}
