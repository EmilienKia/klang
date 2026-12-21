/*
 * K Language crypto PKCS#10 certification request integration tests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */

#include <catch2/catch_all.hpp>

#include <openssl/evp.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <memory>
#include <string>
#include <vector>

#include "crypto_test_helpers.hpp"

namespace {

using Bytes = std::vector<unsigned char>;

template <typename T, void (*F)(T*)>
struct Deleter {
    void operator()(T* p) const { F(p); }
};
using KeyPtr = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY, EVP_PKEY_free>>;
using ReqPtr = std::unique_ptr<X509_REQ, Deleter<X509_REQ, X509_REQ_free>>;

KeyPtr generateEd25519() {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "ED25519", nullptr);
    REQUIRE(ctx != nullptr);
    REQUIRE(EVP_PKEY_keygen_init(ctx) == 1);
    EVP_PKEY* key = nullptr;
    REQUIRE(EVP_PKEY_keygen(ctx, &key) == 1);
    EVP_PKEY_CTX_free(ctx);
    return KeyPtr(key);
}

KeyPtr generateRsa() {
    EVP_PKEY* key = EVP_RSA_gen(2048);
    REQUIRE(key != nullptr);
    return KeyPtr(key);
}

Bytes privateDer(EVP_PKEY* key) {
    unsigned char* out = nullptr;
    int n = i2d_PrivateKey(key, &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    return result;
}

std::string kBytes(const std::string& name, const Bytes& data) {
    std::string out = "    " + name + "() : unsigned byte[]! {\n        a: unsigned byte[]! = new unsigned byte["
        + std::to_string(data.size()) + "];\n";
    for (size_t i = 0; i < data.size(); ++i) {
        out += "        a[" + std::to_string(i) + "u] = " + std::to_string(data[i]) + ";\n";
    }
    return out + "        return a;\n    }\n";
}

// A request built by OpenSSL with a SAN and a subjectKeyIdentifier extension request.
Bytes opensslRequest(EVP_PKEY* key) {
    ReqPtr req(X509_REQ_new());
    REQUIRE(req != nullptr);
    REQUIRE(X509_REQ_set_version(req.get(), X509_REQ_VERSION_1) == 1);
    X509_NAME* name = X509_NAME_new();
    REQUIRE(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_UTF8,
                reinterpret_cast<const unsigned char*>("ossl.example"), -1, -1, 0) == 1);
    REQUIRE(X509_REQ_set_subject_name(req.get(), name) == 1);
    X509_NAME_free(name);
    REQUIRE(X509_REQ_set_pubkey(req.get(), key) == 1);

    X509V3_CTX ctx;
    X509V3_set_ctx(&ctx, nullptr, nullptr, req.get(), nullptr, 0);
    STACK_OF(X509_EXTENSION)* exts = sk_X509_EXTENSION_new_null();
    X509_EXTENSION* san = X509V3_EXT_conf_nid(nullptr, &ctx, NID_subject_alt_name, "DNS:ossl.example");
    REQUIRE(san != nullptr);
    sk_X509_EXTENSION_push(exts, san);
    X509_EXTENSION* ski = X509V3_EXT_conf_nid(nullptr, &ctx, NID_subject_key_identifier, "hash");
    REQUIRE(ski != nullptr);
    sk_X509_EXTENSION_push(exts, ski);
    REQUIRE(X509_REQ_add_extensions(req.get(), exts) == 1);
    sk_X509_EXTENSION_pop_free(exts, X509_EXTENSION_free);

    REQUIRE(X509_REQ_sign(req.get(), key, nullptr) > 0);
    unsigned char* out = nullptr;
    int n = i2d_X509_REQ(req.get(), &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    return result;
}

struct Fixtures {
    KeyPtr caKey = generateEd25519();
    KeyPtr leafKey = generateEd25519();
    KeyPtr rsaKey = generateRsa();
};

std::string testSource(const Fixtures& fixtures) {
    std::string source;
    source += kBytes("caKeyDer", privateDer(fixtures.caKey.get()));
    source += kBytes("leafKeyDer", privateDer(fixtures.leafKey.get()));
    source += kBytes("rsaKeyDer", privateDer(fixtures.rsaKey.get()));
    source += kBytes("osslRequest", opensslRequest(fixtures.leafKey.get()));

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
    copyOf(a: const unsigned byte[]) : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[a.size];
        i: unsigned int = 0u;
        while (i < a.size) { out[i] = a[i]; i = i + 1u; }
        return out;
    }
    oneByte(v: unsigned int) : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[1u];
        out[0u] = (unsigned byte) v;
        return out;
    }
    opaque() : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[3u];
        out[0u] = 5;
        out[1u] = 0;
        out[2u] = 170;
        return out;
    }
    name(commonName: const String&) : X509Name! throws(CryptoException) {
        builder: X509NameBuilder;
        builder.country(String("FR"));
        builder.commonName(commonName);
        return builder.build();
    }
    usage(bit: X509KeyUsageBit) : X509KeyUsage {
        value: X509KeyUsage = X509KeyUsage::none();
        return value.with(bit);
    }
    dnsOnly() : X509GeneralNames! throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addDns(String("leaf.example.org"));
        return names.build();
    }
    dnsAndIp() : X509GeneralNames! throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addDns(String("leaf.example.org"));
        names.addIp(String("192.0.2.7"));
        return names.build();
    }

    // Request with subject, SAN (DNS+IP), keyUsage, EKU, endEntity and one opaque extension.
    fullRequest(key: const EdPrivateKey&) : X509CertificateRequest! throws(CryptoException) {
        b: X509CertificateRequestBuilder;
        subject: X509Name! = name(String("leaf.example.org"));
        b.subject(subject);
        b.endEntity();
        b.keyUsage(usage(X509KeyUsageBit::DigitalSignature));
        b.addExtendedKeyUsage(String("1.3.6.1.5.5.7.3.1"));
        sans: X509GeneralNames! = dnsAndIp();
        b.subjectAltNames(sans, false);
        b.addExtension(String("1.3.6.1.4.1.99999.7"), true, opaque());
        return b.signEdDsa(key);
    }
    plainRequest(key: const EdPrivateKey&) : X509CertificateRequest! throws(CryptoException) {
        b: X509CertificateRequestBuilder;
        subject: X509Name! = name(String("plain.example"));
        b.subject(subject);
        return b.signEdDsa(key);
    }
    caRequest(key: const EdPrivateKey&, hasPath: bool, path: unsigned int) : X509CertificateRequest! throws(CryptoException) {
        b: X509CertificateRequestBuilder;
        subject: X509Name! = name(String("sub.ca"));
        b.subject(subject);
        if (hasPath) b.certificateAuthority(path);
        else b.certificateAuthority();
        b.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
        return b.signEdDsa(key);
    }
    tampered(request: const X509CertificateRequest&) : X509CertificateRequest! throws(CryptoException) {
        der: unsigned byte[]! = request.der();
        der[der.size - 1u] = (unsigned byte) ((unsigned int) der[der.size - 1u] ^ 1u);
        return X509CertificateRequest::load(der);
    }
    plainIssuer() : X509CertificateBuilder! throws(CryptoException) {
        builder: X509CertificateBuilder! = new X509CertificateBuilder();
        builder.validity(instant(1700000000L), instant(2000000000L));
        return builder;
    }
    rootBuilder(unlimited: bool) : X509CertificateBuilder! throws(CryptoException) {
        builder: X509CertificateBuilder! = new X509CertificateBuilder();
        subject: X509Name! = name(String("Root"));
        builder.subject(subject);
        builder.validity(instant(1700000000L), instant(4102444800L));
        if (unlimited) builder.certificateAuthority();
        else builder.certificateAuthority(0u);
        builder.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
        return builder;
    }
    fullPolicy(policy: X509CertificateRequestPolicy&) throws(CryptoException) {
        policy.copySubject(true);
        policy.allowSubjectAltName(X509GeneralNameType::DnsName);
        policy.allowSubjectAltName(X509GeneralNameType::IpAddress);
        policy.allowKeyUsage(X509KeyUsageBit::DigitalSignature);
        policy.allowExtendedKeyUsage(String("1.3.6.1.5.5.7.3.1"));
        policy.allowExtension(String("1.3.6.1.4.1.99999.7"));
    }

    rsaKey() : RsaPrivateKey! throws(CryptoException) {
        none: EncryptionInputs! = new EncryptionInputs();
        nocb: NoEncryptionInputCallback! = new NoEncryptionInputCallback();
        return AsymmetricKeySerialization::loadRsaPrivate(rsaKeyDer(), KeyLoadOptions::detect(), none, nocb);
    }
    rsaRequest(key: const RsaPrivateKey&, digest: const String&) : X509CertificateRequest! throws(CryptoException) {
        b: X509CertificateRequestBuilder;
        subject: X509Name! = name(String("rsa-leaf.example.org"));
        b.subject(subject);
        b.endEntity();
        b.keyUsage(usage(X509KeyUsageBit::DigitalSignature));
        sans: X509GeneralNames! = dnsOnly();
        b.subjectAltNames(sans, false);
        return b.signRsaPkcs1(key, digest);
    }
    rsaInteropByte(index: unsigned int) : int {
        try {
            request: X509CertificateRequest! = rsaRequest(rsaKey(), String("SHA-384"));
            der: unsigned byte[]! = request.der();
            if (index == 4294967295u) return (int) der.size;
            if (index >= der.size) return -2;
            return (int) der[index];
        } catch (e: CryptoException&) {
            return -1;
        }
    }

    // 1 SHA-224/256/384/512 OIDs with verified signatures over the request info, 2 a PKCS#1 v1.5 signature
    // is not a PSS signature, 4 SHA-1 and unknown digests refused, 8 PEM round trip and tampering detected,
    // 16 deterministic for the same key
    rsaPkcs1Test() : int {
        result: int = 0;
        try {
            key: RsaPrivateKey! = rsaKey();
            pub: RsaPublicKey! = AsymmetricKeySerialization::loadRsaPublic(
                AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der()), KeyLoadOptions::detect());
            r224: X509CertificateRequest! = rsaRequest(key, String("SHA-224"));
            r256: X509CertificateRequest! = rsaRequest(key, String("SHA-256"));
            r384: X509CertificateRequest! = rsaRequest(key, String("SHA-384"));
            r512: X509CertificateRequest! = rsaRequest(key, String("SHA-512"));
            if (r224.signatureAlgorithmOid() == String("1.2.840.113549.1.1.14") &&
                r256.signatureAlgorithmOid() == String("1.2.840.113549.1.1.11") &&
                r384.signatureAlgorithmOid() == String("1.2.840.113549.1.1.12") &&
                r512.signatureAlgorithmOid() == String("1.2.840.113549.1.1.13") &&
                r224.verifySignature() && r256.verifySignature() && r384.verifySignature() && r512.verifySignature() &&
                r256.signature().size == 256u &&
                RsaPkcs1::verify(pub, String("SHA-256"), r256.infoDer(), r256.signature()) &&
                RsaPkcs1::verify(pub, String("SHA-512"), r512.infoDer(), r512.signature())) result = result | 1;
            if (!RsaPss::verify(pub, String("SHA-256"), r256.infoDer(), r256.signature())) result = result | 2;

            refused: int = 0;
            b: X509CertificateRequestBuilder;
            subject: X509Name! = name(String("refused"));
            b.subject(subject);
            try { b.signRsaPkcs1(key, String("SHA-1")); } catch (e: CryptoUnsupportedException&) { refused = refused + 1; }
            try { b.signRsaPkcs1(key, String("MD5")); } catch (e: CryptoUnsupportedException&) { refused = refused + 1; }
            if (refused == 2) result = result | 4;

            reloaded: X509CertificateRequest! = X509CertificateRequest::load(r256.pem());
            bad: X509CertificateRequest! = tampered(r256);
            if (reloaded.sameEncodingAs(r256) && reloaded.verifySignature() && !bad.verifySignature()) result = result | 8;

            again: X509CertificateRequest! = rsaRequest(key, String("SHA-256"));
            if (again.sameEncodingAs(r256)) result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Deterministic Ed25519 request (index 0xFFFFFFFF gives the size).
    interopByte(index: unsigned int) : int {
        try {
            key: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(leafKeyDer(), KeyLoadOptions::detect());
            request: X509CertificateRequest! = fullRequest(key);
            der: unsigned byte[]! = request.der();
            if (index == 4294967295u) return (int) der.size;
            if (index >= der.size) return -2;
            return (int) der[index];
        } catch (e: CryptoException&) {
            return -1;
        }
    }

    // 1 Ed25519 request fields and typed requested extensions, 2 ECDSA, 4 RSA-PSS, 8 PEM round trip,
    // 16 tampered signature fails, 32 malformed inputs refused, 64 builder refusals,
    // 128 OpenSSL-built request with SKI loads and verifies
    requestTest() : int {
        result: int = 0;
        try {
            pair: EdKeyPair! = EdKeyPair::ed25519();
            key: EdPrivateKey! = pair.privateKey();
            request: X509CertificateRequest! = fullRequest(key);
            spki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
            sans: X509GeneralNames! = request.requestedSubjectAltNames();
            if (request.verifySignature() && request.version() == 1 && same(request.subjectPublicKeyInfoDer(), spki) &&
                request.subject().firstAttributeText(String("2.5.4.3")) == String("leaf.example.org") &&
                request.attributeCount() == 1u && request.attributeOid(0u) == String("1.2.840.113549.1.9.14") &&
                request.signatureAlgorithmOid() == String("1.3.101.112") &&
                request.requestedExtensionCount() == 5u && sans.size() == 2u &&
                request.requestedKeyUsage().mask() == 1u && request.requestedExtendedKeyUsageCount() == 1u &&
                !request.requestedBasicConstraints().isCa() &&
                request.requestedExtensionIsCritical((unsigned int) request.indexOfRequestedExtension(String("1.3.6.1.4.1.99999.7"))) &&
                request.hasRequestedSubjectAltNames()) result = result | 1;

            ecPair: EcKeyPair! = EcKeyPair::P256();
            ecKey: EcPrivateKey! = ecPair.privateKey();
            ecBuilder: X509CertificateRequestBuilder;
            ecName: X509Name! = name(String("ec"));
            ecBuilder.subject(ecName);
            ecRequest: X509CertificateRequest! = ecBuilder.signEcdsa(ecKey, String("SHA-256"));
            if (ecRequest.verifySignature() && ecRequest.signatureAlgorithmOid() == String("1.2.840.10045.4.3.2") &&
                ecRequest.attributeCount() == 0u && ecRequest.requestedExtensionCount() == 0u) result = result | 2;

            rsaPair: RsaKeyPair! = RsaKeyPair::generate(2048u);
            rsaKey: RsaPrivateKey! = rsaPair.privateKey();
            rsaBuilder: X509CertificateRequestBuilder;
            rsaName: X509Name! = name(String("rsa"));
            rsaBuilder.subject(rsaName);
            rsaRequest: X509CertificateRequest! = rsaBuilder.signRsaPss(rsaKey, String("SHA-256"));
            if (rsaRequest.verifySignature() && rsaRequest.signatureAlgorithmOid() == String("1.2.840.113549.1.1.10")) result = result | 4;

            pem: unsigned byte[]! = request.pem();
            reloaded: X509CertificateRequest! = X509CertificateRequest::load(pem);
            if (pem[0u] == 45 && reloaded.sameEncodingAs(request) && reloaded.verifySignature()) result = result | 8;

            bad: X509CertificateRequest! = tampered(request);
            if (!bad.verifySignature() && request.verifySignature()) result = result | 16;

            refused: int = 0;
            der: unsigned byte[]! = request.der();
            truncated: unsigned byte[]! = new unsigned byte[der.size - 1u];
            i: unsigned int = 0u;
            while (i < truncated.size) { truncated[i] = der[i]; i = i + 1u; }
            try { X509CertificateRequest::load(truncated); } catch (e: CryptoMalformedInputException&) { refused = refused + 1; }
            trailing: unsigned byte[]! = new unsigned byte[der.size + 1u];
            i = 0u;
            while (i < der.size) { trailing[i] = der[i]; i = i + 1u; }
            try { X509CertificateRequest::load(trailing); } catch (e: CryptoMalformedInputException&) { refused = refused + 1; }
            try { X509CertificateRequest::load(oneByte(0u)); } catch (e: CryptoMalformedInputException&) { refused = refused + 1; }
            if (refused == 3) result = result | 32;

            builderRefused: int = 0;
            noSubject: X509CertificateRequestBuilder;
            try { noSubject.signEdDsa(key); } catch (e: CryptoInvalidInputException&) { builderRefused = builderRefused + 1; }
            empty: X509NameBuilder;
            emptyName: X509Name! = empty.build();
            noSan: X509CertificateRequestBuilder;
            noSan.subject(emptyName);
            try { noSan.signEdDsa(key); } catch (e: CryptoInvalidInputException&) { builderRefused = builderRefused + 1; }
            typed: X509CertificateRequestBuilder;
            try { typed.addExtension(String("2.5.29.14"), false, opaque()); } catch (e: CryptoInvalidInputException&) { builderRefused = builderRefused + 1; }
            if (builderRefused == 3) result = result | 64;

            ossl: X509CertificateRequest! = X509CertificateRequest::load(osslRequest());
            if (ossl.verifySignature() && ossl.requestedExtensionCount() == 2u &&
                ossl.requestedSubjectAltNames().size() == 1u &&
                ossl.indexOfRequestedExtension(String("2.5.29.14")) >= 0 &&
                ossl.subject().firstAttributeText(String("2.5.4.3")) == String("ossl.example")) result = result | 128;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Policy-authorised issuance. 1 default-deny refuses requested extensions, 2 empty policy takes only the key,
    // 4 full policy grants exactly the allowed data, 8 refusal leaves the builder unchanged, 16 CA/path rules,
    // 32 key usage outside the mask, 64 EKU outside the list, 128 requested SKI refused even with a rich policy,
    // 256 tampered request refused, 512 signing-key mismatch, 1024 issuer rules still apply, 2048 unlisted
    // opaque extension refused, 4096 SAN kind not allowed
    issuanceTest() : int {
        result: int = 0;
        try {
            caPair: EdKeyPair! = EdKeyPair::ed25519();
            caKey: EdPrivateKey! = caPair.privateKey();
            caPub: EdPublicKey! = caPair.publicKey();
            leafPair: EdKeyPair! = EdKeyPair::ed25519();
            leafKey: EdPrivateKey! = leafPair.privateKey();
            leafSpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(leafKey, PublicKeyExportOptions::der());
            rootSource: X509CertificateBuilder! = rootBuilder(true);
            root: X509Certificate! = rootSource.selfSignEdDsa(caKey);

            request: X509CertificateRequest! = fullRequest(leafKey);
            denyAll: X509CertificateRequestPolicy;
            deny: X509CertificateBuilder! = plainIssuer();
            try { deny.fromRequest(request, denyAll); } catch (e: CryptoInvalidInputException&) { result = result | 1; }

            plain: X509CertificateRequest! = plainRequest(leafKey);
            minimal: X509CertificateBuilder! = plainIssuer();
            minimal.fromRequest(plain, denyAll);
            minimalName: X509Name! = name(String("chosen.by.ca"));
            minimal.subject(minimalName);
            minimal.endEntity();
            minimalCert: X509Certificate! = minimal.signEdDsa(root, caKey);
            if (same(minimalCert.subjectPublicKeyInfoDer(), leafSpki) &&
                minimalCert.subject().firstAttributeText(String("2.5.4.3")) == String("chosen.by.ca") &&
                !minimalCert.hasSubjectAltNames() && !minimalCert.hasExtendedKeyUsage() &&
                EdDsa::verify(caPub, minimalCert.tbsDer(), minimalCert.signature())) result = result | 2;

            full: X509CertificateRequestPolicy;
            fullPolicy(full);
            granted: X509CertificateBuilder! = plainIssuer();
            granted.fromRequest(request, full);
            grantedCert: X509Certificate! = granted.signEdDsa(root, caKey);
            opaqueIndex: int = grantedCert.indexOfExtension(String("1.3.6.1.4.1.99999.7"));
            if (grantedCert.subjectAltNames().size() == 2u && grantedCert.keyUsage().mask() == 1u &&
                grantedCert.extendedKeyUsageCount() == 1u && !grantedCert.basicConstraints().isCa() &&
                grantedCert.subject().sameEncodingAs(request.subject()) && opaqueIndex >= 0 &&
                grantedCert.extensionIsCritical((unsigned int) opaqueIndex) &&
                same(grantedCert.extensionValue((unsigned int) opaqueIndex), opaque()) &&
                EdDsa::verify(caPub, grantedCert.tbsDer(), grantedCert.signature())) result = result | 4;

            noIpOnly: X509CertificateRequestPolicy;
            noIpOnly.copySubject(true);
            noIpOnly.allowSubjectAltName(X509GeneralNameType::DnsName);
            noIpOnly.allowKeyUsage(X509KeyUsageBit::DigitalSignature);
            noIpOnly.allowExtendedKeyUsage(String("1.3.6.1.5.5.7.3.1"));
            noIpOnly.allowExtension(String("1.3.6.1.4.1.99999.7"));
            kind: X509CertificateBuilder! = plainIssuer();
            try { kind.fromRequest(request, noIpOnly); } catch (e: CryptoInvalidInputException&) { result = result | 4096; }
            // The refused builder took nothing, not even the key.
            try { kind.signEdDsa(root, caKey); } catch (e: CryptoInvalidInputException&) { result = result | 8; }

            caPolicy: X509CertificateRequestPolicy;
            caPolicy.allowKeyUsage(X509KeyUsageBit::KeyCertSign);
            caRefusals: int = 0;
            subCaRequest: X509CertificateRequest! = caRequest(leafKey, true, 1u);
            notAllowed: X509CertificateBuilder! = plainIssuer();
            try { notAllowed.fromRequest(subCaRequest, caPolicy); } catch (e: CryptoInvalidInputException&) { caRefusals = caRefusals + 1; }
            caPolicy.allowCertificateAuthority(0u);
            tooLong: X509CertificateBuilder! = plainIssuer();
            try { tooLong.fromRequest(subCaRequest, caPolicy); } catch (e: CryptoInvalidInputException&) { caRefusals = caRefusals + 1; }
            capped: X509CertificateRequestPolicy;
            capped.copySubject(true);
            capped.allowKeyUsage(X509KeyUsageBit::KeyCertSign);
            capped.allowCertificateAuthority(2u);
            okCa: X509CertificateBuilder! = plainIssuer();
            okCa.fromRequest(subCaRequest, capped);
            subCa: X509Certificate! = okCa.signEdDsa(root, caKey);
            unboundedRequest: X509CertificateRequest! = caRequest(leafKey, false, 0u);
            clamped: X509CertificateBuilder! = plainIssuer();
            clamped.fromRequest(unboundedRequest, capped);
            clampedCert: X509Certificate! = clamped.signEdDsa(root, caKey);
            if (caRefusals == 2 && subCa.basicConstraints().isCa() && subCa.basicConstraints().pathLength() == 1u &&
                clampedCert.basicConstraints().pathLength() == 2u && subCa.keyUsage().mask() == 32u) result = result | 16;

            usageRequest: X509CertificateRequestBuilder;
            usageName: X509Name! = name(String("usage"));
            usageRequest.subject(usageName);
            both: X509KeyUsage = usage(X509KeyUsageBit::DigitalSignature);
            usageRequest.keyUsage(both.with(X509KeyUsageBit::KeyEncipherment));
            wideUsage: X509CertificateRequest! = usageRequest.signEdDsa(leafKey);
            usageBuilder: X509CertificateBuilder! = plainIssuer();
            try { usageBuilder.fromRequest(wideUsage, full); } catch (e: CryptoInvalidInputException&) { result = result | 32; }

            otherEku: X509CertificateRequestBuilder;
            ekuName: X509Name! = name(String("eku"));
            otherEku.subject(ekuName);
            otherEku.addExtendedKeyUsage(String("1.3.6.1.5.5.7.3.2"));
            ekuRequest: X509CertificateRequest! = otherEku.signEdDsa(leafKey);
            ekuBuilder: X509CertificateBuilder! = plainIssuer();
            try { ekuBuilder.fromRequest(ekuRequest, full); } catch (e: CryptoInvalidInputException&) { result = result | 64; }

            fromOpenssl: X509CertificateRequest! = X509CertificateRequest::load(osslRequest());
            rich: X509CertificateRequestPolicy;
            fullPolicy(rich);
            rich.allowSubjectAltName(X509GeneralNameType::DnsName);
            skiBuilder: X509CertificateBuilder! = plainIssuer();
            try { skiBuilder.fromRequest(fromOpenssl, rich); } catch (e: CryptoInvalidInputException&) { result = result | 128; }

            forged: X509CertificateRequest! = tampered(request);
            forgedBuilder: X509CertificateBuilder! = plainIssuer();
            try { forgedBuilder.fromRequest(forged, full); } catch (e: CryptoAuthenticationException&) { result = result | 256; }

            otherPair: EdKeyPair! = EdKeyPair::ed25519();
            otherKey: EdPrivateKey! = otherPair.privateKey();
            selfBuilder: X509CertificateBuilder! = plainIssuer();
            selfBuilder.fromRequest(plain, denyAll);
            selfName: X509Name! = name(String("self"));
            selfBuilder.subject(selfName);
            try { selfBuilder.selfSignEdDsa(otherKey); } catch (e: CryptoKeyMismatchException&) { result = result | 512; }

            limitedSource: X509CertificateBuilder! = rootBuilder(false);
            limited: X509Certificate! = limitedSource.selfSignEdDsa(caKey);
            limitedBuilder: X509CertificateBuilder! = plainIssuer();
            limitedBuilder.fromRequest(subCaRequest, capped);
            try { limitedBuilder.signEdDsa(limited, caKey); } catch (e: CryptoInvalidInputException&) { result = result | 1024; }

            boundedSource: X509CertificateBuilder! = plainIssuer();
            boundedName: X509Name! = name(String("Bounded"));
            boundedSource.subject(boundedName);
            boundedSource.certificateAuthority(1u);
            boundedSource.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
            bounded: X509Certificate! = boundedSource.selfSignEdDsa(caKey);
            boundRefusals: int = 0;
            tooDeep: X509CertificateBuilder! = plainIssuer();
            tooDeep.fromRequest(subCaRequest, capped);
            try { tooDeep.signEdDsa(bounded, caKey); } catch (e: CryptoInvalidInputException&) { boundRefusals = boundRefusals + 1; }
            absentRequest: X509CertificateRequest! = caRequest(leafKey, false, 0u);
            absentPolicy: X509CertificateRequestPolicy;
            absentPolicy.copySubject(true);
            absentPolicy.allowKeyUsage(X509KeyUsageBit::KeyCertSign);
            absentPolicy.allowCertificateAuthorityWithoutPathLimit();
            unbounded: X509CertificateBuilder! = plainIssuer();
            unbounded.fromRequest(absentRequest, absentPolicy);
            try { unbounded.signEdDsa(bounded, caKey); } catch (e: CryptoInvalidInputException&) { boundRefusals = boundRefusals + 1; }
            fitting: X509CertificateBuilder! = plainIssuer();
            fitting.fromRequest(caRequest(leafKey, true, 0u), absentPolicy);
            fitCert: X509Certificate! = fitting.signEdDsa(bounded, caKey);
            if (boundRefusals == 2 && fitCert.basicConstraints().pathLength() == 0u) result = result | 8192;

            unlisted: X509CertificateRequestPolicy;
            unlisted.copySubject(true);
            unlisted.allowSubjectAltName(X509GeneralNameType::DnsName);
            unlisted.allowSubjectAltName(X509GeneralNameType::IpAddress);
            unlisted.allowKeyUsage(X509KeyUsageBit::DigitalSignature);
            unlisted.allowExtendedKeyUsage(String("1.3.6.1.5.5.7.3.1"));
            unlistedBuilder: X509CertificateBuilder! = plainIssuer();
            try { unlistedBuilder.fromRequest(request, unlisted); } catch (e: CryptoInvalidInputException&) { result = result | 2048; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
)K";

    return "    module __x509_request_test__;\n    import k::crypto;\n" + source + body;
}

struct Harness {
    Fixtures fixtures;
    std::unique_ptr<k::model::gen::jit> jit;
    Harness() {
        static const std::string source = testSource(fixtures);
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

ReqPtr interopRequest(const char* function = "interopByte") {
    auto& h = harness();
    REQUIRE(h.jit);
    auto fn = h.jit->lookup_symbol<int(*)(unsigned int)>(function);
    REQUIRE(fn);
    int size = fn(0xFFFFFFFFu);
    REQUIRE(size > 0);
    Bytes der(static_cast<size_t>(size));
    for (int i = 0; i < size; ++i) {
        int value = fn(static_cast<unsigned int>(i));
        REQUIRE(value >= 0);
        der[static_cast<size_t>(i)] = static_cast<unsigned char>(value);
    }
    const unsigned char* p = der.data();
    ReqPtr req(d2i_X509_REQ(nullptr, &p, size));
    REQUIRE(req != nullptr);
    REQUIRE(p == der.data() + der.size());
    return req;
}

}  // namespace

TEST_CASE("X.509 certification requests are built, loaded, inspected and verified",
          "[crypto][x509][request]") {
    CHECK(run("requestTest") == 255);
}

TEST_CASE("X.509 issuance from a request is limited to what the policy authorises",
          "[crypto][x509][request][rejection]") {
    CHECK(run("issuanceTest") == 16383);
}

TEST_CASE("A certification request built by K verifies under OpenSSL",
          "[crypto][x509][request][interop]") {
    ReqPtr req = interopRequest();
    EVP_PKEY* key = X509_REQ_get0_pubkey(req.get());
    REQUIRE(key != nullptr);
    CHECK(X509_REQ_verify(req.get(), key) == 1);
    CHECK(X509_REQ_get_version(req.get()) == X509_REQ_VERSION_1);

    X509_NAME* subject = X509_REQ_get_subject_name(req.get());
    char cn[64] = {0};
    CHECK(X509_NAME_get_text_by_NID(subject, NID_commonName, cn, sizeof(cn)) > 0);
    CHECK(std::string(cn) == "leaf.example.org");

    STACK_OF(X509_EXTENSION)* exts = X509_REQ_get_extensions(req.get());
    REQUIRE(exts != nullptr);
    CHECK(sk_X509_EXTENSION_num(exts) == 5);
    sk_X509_EXTENSION_pop_free(exts, X509_EXTENSION_free);
}

TEST_CASE("X.509 certification requests are signed with RSA PKCS#1 v1.5 SHA-2",
          "[crypto][x509][request][rsa-pkcs1-request]") {
    CHECK(run("rsaPkcs1Test") == 31);
}

TEST_CASE("An RSA PKCS#1 v1.5 certification request built by K verifies under OpenSSL",
          "[crypto][x509][request][interop][rsa-pkcs1-request]") {
    ReqPtr req = interopRequest("rsaInteropByte");
    EVP_PKEY* key = X509_REQ_get0_pubkey(req.get());
    REQUIRE(key != nullptr);
    CHECK(EVP_PKEY_is_a(key, "RSA") == 1);
    CHECK(EVP_PKEY_eq(key, harness().fixtures.rsaKey.get()) == 1);
    CHECK(X509_REQ_verify(req.get(), key) == 1);
    CHECK(X509_REQ_get_signature_nid(req.get()) == NID_sha384WithRSAEncryption);
    CHECK(X509_REQ_get_version(req.get()) == X509_REQ_VERSION_1);

    X509_NAME* subject = X509_REQ_get_subject_name(req.get());
    char cn[64] = {0};
    CHECK(X509_NAME_get_text_by_NID(subject, NID_commonName, cn, sizeof(cn)) > 0);
    CHECK(std::string(cn) == "rsa-leaf.example.org");
}
