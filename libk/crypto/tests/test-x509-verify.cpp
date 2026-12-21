/*
 * K Language crypto X.509 signature and direct issuer check integration tests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */

#include <catch2/catch_all.hpp>

#include <openssl/asn1.h>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "crypto_test_helpers.hpp"

namespace {

using Bytes = std::vector<unsigned char>;
using Extensions = std::vector<std::pair<int, std::string>>;

template <typename T, void (*F)(T*)>
struct Deleter {
    void operator()(T* p) const { F(p); }
};
using CertPtr = std::unique_ptr<X509, Deleter<X509, X509_free>>;
using KeyPtr = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY, EVP_PKEY_free>>;
using NamePtr = std::unique_ptr<X509_NAME, Deleter<X509_NAME, X509_NAME_free>>;

KeyPtr generateKey(const char* algorithm) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, algorithm, nullptr);
    REQUIRE(ctx != nullptr);
    REQUIRE(EVP_PKEY_keygen_init(ctx) == 1);
    EVP_PKEY* key = nullptr;
    REQUIRE(EVP_PKEY_keygen(ctx, &key) == 1);
    EVP_PKEY_CTX_free(ctx);
    return KeyPtr(key);
}

KeyPtr generateRsa() {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr);
    REQUIRE(ctx != nullptr);
    REQUIRE(EVP_PKEY_keygen_init(ctx) == 1);
    REQUIRE(EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048) > 0);
    EVP_PKEY* key = nullptr;
    REQUIRE(EVP_PKEY_keygen(ctx, &key) == 1);
    EVP_PKEY_CTX_free(ctx);
    return KeyPtr(key);
}

Bytes certDer(X509* cert) {
    unsigned char* out = nullptr;
    int n = i2d_X509(cert, &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    return result;
}

Bytes privateDer(EVP_PKEY* key) {
    unsigned char* out = nullptr;
    int n = i2d_PrivateKey(key, &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    return result;
}

Bytes publicDer(EVP_PKEY* key) {
    unsigned char* out = nullptr;
    int n = i2d_PUBKEY(key, &out);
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

// A v3 certificate valid from 1700000000 to 2000000000. Extensions are added in order, so an
// authority key identifier needs a subject key identifier on the issuer (or on itself when
// self-signed). The unknown critical extension, when requested, is 1.3.6.1.4.1.99999.1.
CertPtr makeCert(EVP_PKEY* subjectKey, const std::string& commonName, X509* issuer, EVP_PKEY* signKey,
                 const EVP_MD* digest, const Extensions& extensions, long serial,
                 bool unknownCritical = false, const std::string& issuerCommonName = "") {
    CertPtr x(X509_new());
    REQUIRE(x != nullptr);
    REQUIRE(X509_set_version(x.get(), 2) == 1);
    REQUIRE(ASN1_INTEGER_set(X509_get_serialNumber(x.get()), serial) == 1);
    REQUIRE(ASN1_TIME_set(X509_getm_notBefore(x.get()), 1700000000) != nullptr);
    REQUIRE(ASN1_TIME_set(X509_getm_notAfter(x.get()), 2000000000) != nullptr);
    X509_NAME* subject = X509_get_subject_name(x.get());
    REQUIRE(X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_UTF8,
                reinterpret_cast<const unsigned char*>(commonName.c_str()), -1, -1, 0) == 1);
    if (issuerCommonName.empty()) {
        REQUIRE(X509_set_issuer_name(x.get(), issuer ? X509_get_subject_name(issuer) : subject) == 1);
    } else {
        // An issuer Name that differs in encoding from the issuer certificate's subject Name.
        NamePtr issuerName(X509_NAME_new());
        REQUIRE(issuerName != nullptr);
        REQUIRE(X509_NAME_add_entry_by_txt(issuerName.get(), "CN", MBSTRING_UTF8,
                    reinterpret_cast<const unsigned char*>(issuerCommonName.c_str()), -1, -1, 0) == 1);
        REQUIRE(X509_set_issuer_name(x.get(), issuerName.get()) == 1);
    }
    REQUIRE(X509_set_pubkey(x.get(), subjectKey) == 1);

    X509V3_CTX ctx;
    X509V3_set_ctx(&ctx, issuer ? issuer : x.get(), x.get(), nullptr, nullptr, 0);
    for (const auto& [nid, value] : extensions) {
        X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value.c_str());
        REQUIRE(ext != nullptr);
        REQUIRE(X509_add_ext(x.get(), ext, -1) == 1);
        X509_EXTENSION_free(ext);
    }
    if (unknownCritical) {
        ASN1_OBJECT* oid = OBJ_txt2obj("1.3.6.1.4.1.99999.1", 1);
        REQUIRE(oid != nullptr);
        ASN1_OCTET_STRING* value = ASN1_OCTET_STRING_new();
        static const unsigned char nullDer[] = {0x05, 0x00};
        REQUIRE(ASN1_OCTET_STRING_set(value, nullDer, sizeof(nullDer)) == 1);
        X509_EXTENSION* ext = X509_EXTENSION_create_by_OBJ(nullptr, oid, 1, value);
        REQUIRE(ext != nullptr);
        REQUIRE(X509_add_ext(x.get(), ext, -1) == 1);
        X509_EXTENSION_free(ext);
        ASN1_OCTET_STRING_free(value);
        ASN1_OBJECT_free(oid);
    }
    REQUIRE(X509_sign(x.get(), signKey, digest) > 0);
    return x;
}

Extensions caExtensions(const std::string& basicConstraints, const std::string& keyUsage) {
    return {{NID_subject_key_identifier, "hash"},
            {NID_basic_constraints, basicConstraints},
            {NID_key_usage, keyUsage}};
}

Extensions leafExtensions(const std::string& san) {
    Extensions exts = {{NID_subject_key_identifier, "hash"},
                       {NID_authority_key_identifier, "keyid"},
                       {NID_basic_constraints, "CA:FALSE"},
                       {NID_key_usage, "critical,digitalSignature"},
                       {NID_ext_key_usage, "serverAuth"}};
    if (!san.empty()) exts.push_back({NID_subject_alt_name, san});
    return exts;
}

struct Fixtures {
    KeyPtr caKey = generateKey("ED25519");
    KeyPtr leafKey = generateKey("ED25519");
    KeyPtr otherCaKey = generateKey("ED25519");
    KeyPtr plainKey = generateKey("ED25519");
    KeyPtr noSignKey = generateKey("ED25519");
    KeyPtr pathKey = generateKey("ED25519");
    KeyPtr subCaKey = generateKey("ED25519");
    KeyPtr rsaKey = generateRsa();
    KeyPtr ekuKey = generateKey("ED25519");
    KeyPtr critEkuKey = generateKey("ED25519");
    std::map<std::string, CertPtr> certs;

    Fixtures() {
        auto& c = certs;
        c["ca"] = makeCert(caKey.get(), "Test CA", nullptr, caKey.get(), nullptr,
                           caExtensions("critical,CA:TRUE", "critical,keyCertSign,cRLSign"), 1);
        X509* ca = c["ca"].get();
        c["leaf"] = makeCert(leafKey.get(), "www.example.org", ca, caKey.get(), nullptr,
                             leafExtensions("DNS:www.example.org,IP:192.0.2.7"), 2);
        c["wild"] = makeCert(leafKey.get(), "wild", ca, caKey.get(), nullptr,
                             leafExtensions("DNS:*.example.org"), 3);
        c["cnOnly"] = makeCert(leafKey.get(), "www.example.org", ca, caKey.get(), nullptr, {}, 4);
        c["unknownCritical"] = makeCert(leafKey.get(), "unknown", ca, caKey.get(), nullptr,
                                        leafExtensions("DNS:www.example.org"), 5, true);

        // Same subject Name as "ca", different key.
        c["otherCa"] = makeCert(otherCaKey.get(), "Test CA", nullptr, otherCaKey.get(), nullptr,
                                caExtensions("critical,CA:TRUE", "critical,keyCertSign,cRLSign"), 6);
        c["forged"] = makeCert(leafKey.get(), "www.example.org", c["otherCa"].get(), otherCaKey.get(),
                               nullptr, leafExtensions("DNS:www.example.org"), 7);

        c["notCa"] = makeCert(plainKey.get(), "Not A CA", ca, caKey.get(), nullptr,
                              caExtensions("CA:FALSE", "digitalSignature"), 8);
        c["underNotCa"] = makeCert(leafKey.get(), "under.notca", c["notCa"].get(), plainKey.get(), nullptr,
                                   leafExtensions("DNS:www.example.org"), 9);
        c["noCertSign"] = makeCert(noSignKey.get(), "No Cert Sign CA", ca, caKey.get(), nullptr,
                                   caExtensions("CA:TRUE", "digitalSignature"), 10);
        c["underNoCertSign"] = makeCert(leafKey.get(), "under.nosign", c["noCertSign"].get(), noSignKey.get(),
                                        nullptr, leafExtensions("DNS:www.example.org"), 11);
        c["path0"] = makeCert(pathKey.get(), "Path0 CA", ca, caKey.get(), nullptr,
                              caExtensions("critical,CA:TRUE,pathlen:0", "keyCertSign"), 12);
        c["subCa"] = makeCert(subCaKey.get(), "Sub CA", c["path0"].get(), pathKey.get(), nullptr,
                              caExtensions("CA:TRUE", "keyCertSign"), 13);

        c["rsaCa"] = makeCert(rsaKey.get(), "RSA CA", nullptr, rsaKey.get(), EVP_sha256(),
                              caExtensions("critical,CA:TRUE", "critical,keyCertSign"), 14);
        c["rsaLeaf"] = makeCert(leafKey.get(), "rsa.example.org", c["rsaCa"].get(), rsaKey.get(), EVP_sha256(),
                                leafExtensions("DNS:rsa.example.org"), 15);
        c["rsaSha1Leaf"] = makeCert(leafKey.get(), "rsa.example.org", c["rsaCa"].get(), rsaKey.get(), EVP_sha1(),
                                    leafExtensions("DNS:rsa.example.org"), 16);

        // Issuer extendedKeyUsage restrictions, critical extendedKeyUsage, and an AKI that
        // carries authorityCertIssuer (which the evaluation cannot match).
        Extensions clientCa = caExtensions("critical,CA:TRUE", "critical,keyCertSign");
        clientCa.push_back({NID_ext_key_usage, "clientAuth"});
        c["ekuCa"] = makeCert(ekuKey.get(), "EKU CA", ca, caKey.get(), nullptr, clientCa, 17);
        Extensions critCa = caExtensions("critical,CA:TRUE", "critical,keyCertSign");
        critCa.push_back({NID_ext_key_usage, "critical,serverAuth"});
        c["critEkuCa"] = makeCert(critEkuKey.get(), "Critical EKU CA", ca, caKey.get(), nullptr, critCa, 18);
        Extensions noEku = {{NID_basic_constraints, "CA:FALSE"},
                            {NID_key_usage, "critical,digitalSignature"},
                            {NID_subject_alt_name, "DNS:www.example.org"}};
        c["underEkuCa"] = makeCert(leafKey.get(), "www.example.org", c["ekuCa"].get(), ekuKey.get(),
                                   nullptr, noEku, 19);
        c["underCritEkuCa"] = makeCert(leafKey.get(), "www.example.org", c["critEkuCa"].get(),
                                       critEkuKey.get(), nullptr, noEku, 20);
        Extensions critLeaf = noEku;
        critLeaf.push_back({NID_ext_key_usage, "critical,serverAuth"});
        c["critEkuLeaf"] = makeCert(leafKey.get(), "www.example.org", ca, caKey.get(), nullptr, critLeaf, 21);
        Extensions akiIssuer = noEku;
        akiIssuer.push_back({NID_authority_key_identifier, "keyid,issuer:always"});
        c["akiIssuerLeaf"] = makeCert(leafKey.get(), "www.example.org", ca, caKey.get(), nullptr, akiIssuer, 22);

        // Issuer Names that differ from the issuer subject "Test CA" only in case and spacing,
        // by value, or by an unassigned code point (U+0378); and a self-issued key rollover
        // under "Path0 CA" whose subject differs from its issuer only in case and spacing.
        c["caseLeaf"] = makeCert(leafKey.get(), "www.example.org", ca, caKey.get(), nullptr,
                                 leafExtensions("DNS:www.example.org"), 23, false, "  test   ca ");
        c["otherNameLeaf"] = makeCert(leafKey.get(), "www.example.org", ca, caKey.get(), nullptr,
                                      leafExtensions("DNS:www.example.org"), 24, false, "Other CA");
        c["unassignedLeaf"] = makeCert(leafKey.get(), "www.example.org", ca, caKey.get(), nullptr,
                                       leafExtensions("DNS:www.example.org"), 25, false, "Test CA\xCD\xB8");
        c["rolloverCa"] = makeCert(subCaKey.get(), "path0  ca", c["path0"].get(), pathKey.get(), nullptr,
                                   caExtensions("CA:TRUE", "keyCertSign"), 26);
    }

    X509* operator[](const std::string& name) const { return certs.at(name).get(); }
};

std::string testSource(const Fixtures& f) {
    std::string source;
    for (const auto& [name, cert] : f.certs) source += kBytes(name + "Der", certDer(cert.get()));
    source += kBytes("caKeyDer", privateDer(f.caKey.get()));
    source += kBytes("leafSpki", publicDer(f.leafKey.get()));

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
    load(der: const unsigned byte[]) : X509Certificate! throws(CryptoException) {
        return X509Certificate::load(der);
    }
    at(seconds: long) : X509DirectCheckPolicy! {
        return X509DirectCheckPolicy::atTime(instant(seconds));
    }
    name(commonName: const String&) : X509Name! throws(CryptoException) {
        builder: X509NameBuilder;
        builder.commonName(commonName);
        return builder.build();
    }
    usage(bit: X509KeyUsageBit) : X509KeyUsage {
        value: X509KeyUsage = X509KeyUsage::none();
        return value.with(bit);
    }
    // True when the subject satisfies a policy at the given time with the default algorithm set.
    ok(subject: const X509Certificate&, issuer: const X509Certificate&, p: const X509DirectCheckPolicy&) : bool throws(CryptoException) {
        r: X509DirectCheckResult! = X509DirectCheckResult::evaluate(subject, issuer, p);
        return r.satisfiesPolicy();
    }

    // Certificates built by K: a CA (pathLength 0) and an end-entity with a SAN and a server purpose.
    builtLeaf(kind: int) : int {
        try {
            leafPair: EdKeyPair! = EdKeyPair::ed25519();
            leafPub: EdPublicKey! = leafPair.publicKey();
            caName: X509Name! = name(String("K CA"));
            leafName: X509Name! = name(String("k.example.org"));
            ca: X509CertificateBuilder! = new X509CertificateBuilder();
            ca.subject(caName);
            ca.validity(instant(1700000000L), instant(4102444800L));
            ca.certificateAuthority(0u);
            ca.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
            leaf: X509CertificateBuilder! = new X509CertificateBuilder();
            leaf.subject(leafName);
            leaf.validity(instant(1700000000L), instant(2000000000L));
            leaf.endEntity();
            leaf.keyUsage(usage(X509KeyUsageBit::DigitalSignature));
            leaf.addExtendedKeyUsage(String("1.3.6.1.5.5.7.3.1"));
            leaf.subjectPublicKey(leafPub);
            sans: X509GeneralNamesBuilder;
            sans.addDns(String("k.example.org"));
            sans.addIp(String("2001:db8::1"));
            names: X509GeneralNames! = sans.build();
            leaf.subjectAltNames(names, false);
            p: X509DirectCheckPolicy! = at(1800000000L);
            p.expectDnsName(String("k.example.org"));
            p.expectIpAddress(String("2001:db8:0:0:0:0:0:1"));
            p.requirePurpose(X509Purpose::TlsServer);
            if (kind == 0) {
                pair: EdKeyPair! = EdKeyPair::ed25519();
                key: EdPrivateKey! = pair.privateKey();
                root: X509Certificate! = ca.selfSignEdDsa(key);
                issued: X509Certificate! = leaf.signEdDsa(root, key);
                if (!ok(issued, root, p)) return 0;
                if (issued.verifySignatureBy(root) != X509SignatureStatus::Valid) return 0;
                return 1;
            }
            if (kind == 1) {
                pair: EcKeyPair! = EcKeyPair::P256();
                key: EcPrivateKey! = pair.privateKey();
                root: X509Certificate! = ca.selfSignEcdsa(key, String("SHA-256"));
                issued: X509Certificate! = leaf.signEcdsa(root, key, String("SHA-384"));
                if (!ok(issued, root, p)) return 0;
                if (issued.verifySignatureBy(root) != X509SignatureStatus::Valid) return 0;
                return 1;
            }
            pair: RsaKeyPair! = RsaKeyPair::generate(2048u);
            key: RsaPrivateKey! = pair.privateKey();
            root: X509Certificate! = ca.selfSignRsaPss(key, String("SHA-256"));
            issued: X509Certificate! = leaf.signRsaPss(root, key, String("SHA-256"));
            if (!ok(issued, root, p)) return 0;
            if (issued.verifySignatureBy(root) != X509SignatureStatus::Valid) return 0;
            return 1;
        } catch (e: CryptoException&) {
            return -1;
        }
    }

    // Fresh builders for a PKCS#1 v1.5 CA and an end-entity whose key is an Ed25519 public key.
    pkcs1Ca() : X509CertificateBuilder! throws(CryptoException) {
        caName: X509Name! = name(String("K RSA CA"));
        ca: X509CertificateBuilder! = new X509CertificateBuilder();
        ca.subject(caName);
        ca.validity(instant(1700000000L), instant(4102444800L));
        ca.certificateAuthority(0u);
        ca.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
        return ca;
    }
    pkcs1Leaf() : X509CertificateBuilder! throws(CryptoException) {
        leafPair: EdKeyPair! = EdKeyPair::ed25519();
        leafPub: EdPublicKey! = leafPair.publicKey();
        leafName: X509Name! = name(String("rsa.k.example.org"));
        leaf: X509CertificateBuilder! = new X509CertificateBuilder();
        leaf.subject(leafName);
        leaf.validity(instant(1700000000L), instant(2000000000L));
        leaf.endEntity();
        leaf.keyUsage(usage(X509KeyUsageBit::DigitalSignature));
        leaf.subjectPublicKey(leafPub);
        return leaf;
    }
    // True when the K-issued leaf fails only the SignatureAlgorithm check and never reaches Signature.
    algorithmRefused(subject: const X509Certificate&, issuer: const X509Certificate&, p: const X509DirectCheckPolicy&) : bool throws(CryptoException) {
        r: X509DirectCheckResult! = X509DirectCheckResult::evaluate(subject, issuer, p);
        return !r.satisfiesPolicy() && r.hasFailures() &&
            r.status(X509DirectCheck::SignatureAlgorithm) == X509CheckStatus::Failed &&
            r.status(X509DirectCheck::Signature) == X509CheckStatus::NotChecked;
    }
    // Direct-check algorithm selection on certificates newly issued with RSA PKCS#1 v1.5 SHA-2.
    // 1 default policy, 2 exact algorithm allowed, 4 other PKCS#1 digests refused,
    // 8 RSA-PSS and ECDSA allow-lists refuse PKCS#1, 16 empty allow-list refuses,
    // 32 each digest maps to its own algorithm, 64 several allowed algorithms,
    // 128 wrong issuer key still fails Signature when the algorithm is allowed
    pkcs1DirectTest() : int {
        result: int = 0;
        try {
            pair: RsaKeyPair! = RsaKeyPair::generate(2048u);
            key: RsaPrivateKey! = pair.privateKey();
            root: X509Certificate! = pkcs1Ca().selfSignRsaPkcs1(key, String("SHA-256"));
            issued: X509Certificate! = pkcs1Leaf().signRsaPkcs1(root, key, String("SHA-384"));

            plain: X509DirectCheckPolicy! = at(1800000000L);
            plainResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(issued, root, plain);
            if (plainResult.satisfiesPolicy() && !plainResult.hasFailures() &&
                plainResult.status(X509DirectCheck::SignatureAlgorithm) == X509CheckStatus::Passed &&
                plainResult.status(X509DirectCheck::Signature) == X509CheckStatus::Passed &&
                plain.allowsSignatureAlgorithm(X509SignatureAlgorithm::RsaSha224) &&
                plain.allowsSignatureAlgorithm(X509SignatureAlgorithm::RsaSha512) &&
                ok(root, root, plain)) result = result | 1;

            exact: X509DirectCheckPolicy! = at(1800000000L);
            exact.clearSignatureAlgorithms();
            exact.allowSignatureAlgorithm(X509SignatureAlgorithm::RsaSha384);
            if (ok(issued, root, exact) && exact.allowsSignatureAlgorithm(X509SignatureAlgorithm::RsaSha384) &&
                !exact.allowsSignatureAlgorithm(X509SignatureAlgorithm::RsaSha256)) result = result | 2;

            others: int = 0;
            sha256Only: X509DirectCheckPolicy! = at(1800000000L);
            sha256Only.clearSignatureAlgorithms();
            sha256Only.allowSignatureAlgorithm(X509SignatureAlgorithm::RsaSha256);
            if (algorithmRefused(issued, root, sha256Only) && ok(root, root, sha256Only)) others = others + 1;
            sha512Only: X509DirectCheckPolicy! = at(1800000000L);
            sha512Only.clearSignatureAlgorithms();
            sha512Only.allowSignatureAlgorithm(X509SignatureAlgorithm::RsaSha512);
            if (algorithmRefused(issued, root, sha512Only) && algorithmRefused(root, root, sha512Only)) others = others + 1;
            if (others == 2) result = result | 4;

            pss: X509DirectCheckPolicy! = at(1800000000L);
            pss.clearSignatureAlgorithms();
            pss.allowSignatureAlgorithm(X509SignatureAlgorithm::RsaPssSha384);
            pss.allowSignatureAlgorithm(X509SignatureAlgorithm::EcdsaSha384);
            pss.allowSignatureAlgorithm(X509SignatureAlgorithm::Ed25519);
            if (algorithmRefused(issued, root, pss)) result = result | 8;

            none: X509DirectCheckPolicy! = at(1800000000L);
            none.clearSignatureAlgorithms();
            if (algorithmRefused(issued, root, none)) result = result | 16;

            mapped: int = 0;
            digest224: X509Certificate! = pkcs1Leaf().signRsaPkcs1(root, key, String("SHA-224"));
            digest256: X509Certificate! = pkcs1Leaf().signRsaPkcs1(root, key, String("SHA-256"));
            digest512: X509Certificate! = pkcs1Leaf().signRsaPkcs1(root, key, String("SHA-512"));
            only224: X509DirectCheckPolicy! = at(1800000000L);
            only224.clearSignatureAlgorithms();
            only224.allowSignatureAlgorithm(X509SignatureAlgorithm::RsaSha224);
            only256: X509DirectCheckPolicy! = at(1800000000L);
            only256.clearSignatureAlgorithms();
            only256.allowSignatureAlgorithm(X509SignatureAlgorithm::RsaSha256);
            if (ok(digest224, root, only224) && algorithmRefused(digest224, root, only256)) mapped = mapped + 1;
            if (ok(digest256, root, only256) && algorithmRefused(digest256, root, only224)) mapped = mapped + 1;
            if (ok(digest512, root, sha512Only) && algorithmRefused(digest512, root, only256)) mapped = mapped + 1;
            if (mapped == 3) result = result | 32;

            several: X509DirectCheckPolicy! = at(1800000000L);
            several.clearSignatureAlgorithms();
            several.allowSignatureAlgorithm(X509SignatureAlgorithm::RsaSha224);
            several.allowSignatureAlgorithm(X509SignatureAlgorithm::RsaSha256);
            several.allowSignatureAlgorithm(X509SignatureAlgorithm::RsaSha384);
            if (ok(issued, root, several) && ok(digest224, root, several) && ok(root, root, several) &&
                algorithmRefused(digest512, root, several)) result = result | 64;

            otherPair: RsaKeyPair! = RsaKeyPair::generate(2048u);
            otherKey: RsaPrivateKey! = otherPair.privateKey();
            otherRoot: X509Certificate! = pkcs1Ca().selfSignRsaPkcs1(otherKey, String("SHA-256"));
            forged: X509Certificate! = pkcs1Leaf().signRsaPkcs1(otherRoot, otherKey, String("SHA-384"));
            forgedResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(forged, root, exact);
            if (!forgedResult.satisfiesPolicy() &&
                forgedResult.status(X509DirectCheck::SignatureAlgorithm) == X509CheckStatus::Passed &&
                forgedResult.status(X509DirectCheck::Signature) == X509CheckStatus::Failed) result = result | 128;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 full policy on an OpenSSL leaf, 2 no requested names leave Identity and Purpose unchecked,
    // 4 self-issued CA, 8 bare signature checks, 16 wildcard, 32 RSA PKCS#1 under an RSA CA,
    // 64 K-built Ed25519, 128 K-built ECDSA, 256 K-built RSA-PSS, 512 policy accessors
    positiveTest() : int {
        result: int = 0;
        try {
            ca: X509Certificate! = load(caDer());
            leaf: X509Certificate! = load(leafDer());
            p: X509DirectCheckPolicy! = at(1800000000L);
            p.expectDnsName(String("WWW.Example.ORG"));
            p.expectIpAddress(String("192.0.2.7"));
            p.requirePurpose(X509Purpose::TlsServer);
            r: X509DirectCheckResult! = X509DirectCheckResult::evaluate(leaf, ca, p);
            if (r.satisfiesPolicy() && !r.hasFailures() && r.evaluationTime() == instant(1800000000L) &&
                r.status(X509DirectCheck::Identity) == X509CheckStatus::Passed &&
                r.status(X509DirectCheck::Purpose) == X509CheckStatus::Passed &&
                r.status(X509DirectCheck::Signature) == X509CheckStatus::Passed) result = result | 1;

            plain: X509DirectCheckPolicy! = at(1800000000L);
            plainResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(leaf, ca, plain);
            if (plainResult.satisfiesPolicy() &&
                plainResult.status(X509DirectCheck::Identity) == X509CheckStatus::NotChecked &&
                plainResult.status(X509DirectCheck::Purpose) == X509CheckStatus::NotChecked) result = result | 2;

            if (ok(ca, ca, plain)) result = result | 4;

            if (leaf.verifySignatureBy(ca) == X509SignatureStatus::Valid &&
                ca.verifySignatureBy(ca) == X509SignatureStatus::Valid &&
                leaf.verifySignatureBy(leaf) == X509SignatureStatus::Invalid &&
                leaf.verifySignature(ca.subjectPublicKeyInfoDer()) == X509SignatureStatus::Valid) result = result | 8;

            wild: X509Certificate! = load(wildDer());
            wildPolicy: X509DirectCheckPolicy! = at(1800000000L);
            wildPolicy.expectDnsName(String("a.example.org"));
            if (ok(wild, ca, wildPolicy)) result = result | 16;

            rsaCa: X509Certificate! = load(rsaCaDer());
            rsaLeaf: X509Certificate! = load(rsaLeafDer());
            rsaPolicy: X509DirectCheckPolicy! = at(1800000000L);
            rsaPolicy.expectDnsName(String("rsa.example.org"));
            if (ok(rsaLeaf, rsaCa, rsaPolicy) && ok(rsaCa, rsaCa, plain)) result = result | 32;

            if (builtLeaf(0) == 1) result = result | 64;
            if (builtLeaf(1) == 1) result = result | 128;
            if (builtLeaf(2) == 1) result = result | 256;

            narrowed: X509DirectCheckPolicy! = at(1800000000L);
            narrowed.clearSignatureAlgorithms();
            narrowed.allowSignatureAlgorithm(X509SignatureAlgorithm::Ed25519);
            if (narrowed.allowsSignatureAlgorithm(X509SignatureAlgorithm::Ed25519) &&
                !narrowed.allowsSignatureAlgorithm(X509SignatureAlgorithm::EcdsaSha256) &&
                plain.allowsSignatureAlgorithm(X509SignatureAlgorithm::RsaPssSha256) &&
                p.hasDnsName() && p.hasIpAddress() && p.hasPurpose() && !plain.hasDnsName() &&
                ok(leaf, ca, narrowed)) result = result | 512;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Each bit: the stated defect makes satisfiesPolicy() false and the named check Failed.
    // 1 expired, 2 not yet valid, 4 DNS mismatches (wrong name, wildcard span, CN only),
    // 8 wrong IP, 16 wrong purpose, 32 unknown critical extension, 64 issuer is not a CA,
    // 128 issuer lacks keyCertSign, 256 pathLenConstraint 0 with a CA subject,
    // 512 wrong key under the same issuer Name, 1024 SHA-1 signature algorithm,
    // 2048 tampered signature, 4096 issuer Name differs, 8192 algorithm not allowed by the policy,
    // 16384 refused policy inputs, 32768 subject and issuer swapped
    negativeTest() : int {
        result: int = 0;
        try {
            ca: X509Certificate! = load(caDer());
            leaf: X509Certificate! = load(leafDer());

            expired: X509DirectCheckResult! = X509DirectCheckResult::evaluate(leaf, ca, at(2100000000L));
            if (!expired.satisfiesPolicy() && expired.status(X509DirectCheck::SubjectValidity) == X509CheckStatus::Failed &&
                expired.status(X509DirectCheck::IssuerValidity) == X509CheckStatus::Failed &&
                expired.status(X509DirectCheck::Signature) == X509CheckStatus::Passed) result = result | 1;
            early: X509DirectCheckResult! = X509DirectCheckResult::evaluate(leaf, ca, at(1600000000L));
            if (!early.satisfiesPolicy() && early.status(X509DirectCheck::SubjectValidity) == X509CheckStatus::Failed) result = result | 2;

            dnsRefusals: int = 0;
            wrongName: X509DirectCheckPolicy! = at(1800000000L);
            wrongName.expectDnsName(String("evil.example.org"));
            if (!ok(leaf, ca, wrongName)) dnsRefusals = dnsRefusals + 1;
            wild: X509Certificate! = load(wildDer());
            bare: X509DirectCheckPolicy! = at(1800000000L);
            bare.expectDnsName(String("example.org"));
            if (!ok(wild, ca, bare)) dnsRefusals = dnsRefusals + 1;
            deep: X509DirectCheckPolicy! = at(1800000000L);
            deep.expectDnsName(String("a.b.example.org"));
            if (!ok(wild, ca, deep)) dnsRefusals = dnsRefusals + 1;
            cnOnly: X509Certificate! = load(cnOnlyDer());
            cn: X509DirectCheckPolicy! = at(1800000000L);
            cn.expectDnsName(String("www.example.org"));
            cnResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(cnOnly, ca, cn);
            if (!cnResult.satisfiesPolicy() && cnResult.status(X509DirectCheck::Identity) == X509CheckStatus::Failed) dnsRefusals = dnsRefusals + 1;
            ipAsDns: X509DirectCheckPolicy! = at(1800000000L);
            ipAsDns.expectDnsName(String("192.0.2.7"));
            if (!ok(leaf, ca, ipAsDns)) dnsRefusals = dnsRefusals + 1;
            if (dnsRefusals == 5) result = result | 4;

            ipRefusals: int = 0;
            wrongIp: X509DirectCheckPolicy! = at(1800000000L);
            wrongIp.expectIpAddress(String("192.0.2.8"));
            if (!ok(leaf, ca, wrongIp)) ipRefusals = ipRefusals + 1;
            v6: X509DirectCheckPolicy! = at(1800000000L);
            v6.expectIpAddress(String("::ffff:192.0.2.7"));
            if (!ok(leaf, ca, v6)) ipRefusals = ipRefusals + 1;
            if (ipRefusals == 2) result = result | 8;

            client: X509DirectCheckPolicy! = at(1800000000L);
            client.requirePurpose(X509Purpose::TlsClient);
            clientResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(leaf, ca, client);
            if (!clientResult.satisfiesPolicy() && clientResult.status(X509DirectCheck::Purpose) == X509CheckStatus::Failed) result = result | 16;

            unknown: X509Certificate! = load(unknownCriticalDer());
            unknownResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(unknown, ca, at(1800000000L));
            if (!unknownResult.satisfiesPolicy() && unknownResult.status(X509DirectCheck::Extensions) == X509CheckStatus::Failed &&
                unknownResult.status(X509DirectCheck::Signature) == X509CheckStatus::Passed) result = result | 32;

            notCa: X509Certificate! = load(notCaDer());
            underNotCa: X509Certificate! = load(underNotCaDer());
            notCaResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(underNotCa, notCa, at(1800000000L));
            if (!notCaResult.satisfiesPolicy() && notCaResult.status(X509DirectCheck::IssuerCa) == X509CheckStatus::Failed &&
                notCaResult.status(X509DirectCheck::Signature) == X509CheckStatus::Passed) result = result | 64;

            noCertSign: X509Certificate! = load(noCertSignDer());
            underNoCertSign: X509Certificate! = load(underNoCertSignDer());
            signResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(underNoCertSign, noCertSign, at(1800000000L));
            if (!signResult.satisfiesPolicy() && signResult.status(X509DirectCheck::IssuerKeyUsage) == X509CheckStatus::Failed &&
                signResult.status(X509DirectCheck::IssuerCa) == X509CheckStatus::Passed) result = result | 128;

            path0: X509Certificate! = load(path0Der());
            subCa: X509Certificate! = load(subCaDer());
            pathResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(subCa, path0, at(1800000000L));
            if (!pathResult.satisfiesPolicy() && pathResult.status(X509DirectCheck::IssuerPathLength) == X509CheckStatus::Failed &&
                ok(path0, ca, at(1800000000L))) result = result | 256;

            forged: X509Certificate! = load(forgedDer());
            otherCa: X509Certificate! = load(otherCaDer());
            forgedResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(forged, ca, at(1800000000L));
            if (!forgedResult.satisfiesPolicy() && forgedResult.status(X509DirectCheck::IssuerName) == X509CheckStatus::Passed &&
                forgedResult.status(X509DirectCheck::Signature) == X509CheckStatus::Failed &&
                forgedResult.status(X509DirectCheck::IssuerKeyIdentifier) == X509CheckStatus::Failed &&
                ok(forged, otherCa, at(1800000000L)) &&
                forged.verifySignatureBy(ca) == X509SignatureStatus::Invalid) result = result | 512;

            rsaCa: X509Certificate! = load(rsaCaDer());
            sha1: X509Certificate! = load(rsaSha1LeafDer());
            sha1Result: X509DirectCheckResult! = X509DirectCheckResult::evaluate(sha1, rsaCa, at(1800000000L));
            if (!sha1Result.satisfiesPolicy() && sha1Result.status(X509DirectCheck::SignatureAlgorithm) == X509CheckStatus::Failed &&
                sha1Result.status(X509DirectCheck::Signature) == X509CheckStatus::NotChecked &&
                sha1.verifySignatureBy(rsaCa) == X509SignatureStatus::Valid) result = result | 1024;

            der: unsigned byte[]! = leaf.der();
            der[der.size - 1u] = (unsigned byte) ((unsigned int) der[der.size - 1u] ^ 1u);
            tampered: X509Certificate! = load(der);
            tamperedResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(tampered, ca, at(1800000000L));
            if (!tamperedResult.satisfiesPolicy() && tamperedResult.status(X509DirectCheck::Signature) == X509CheckStatus::Failed &&
                tampered.verifySignatureBy(ca) == X509SignatureStatus::Invalid) result = result | 2048;

            rsaRoot: X509Certificate! = load(rsaCaDer());
            nameResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(leaf, rsaRoot, at(1800000000L));
            if (!nameResult.satisfiesPolicy() && nameResult.status(X509DirectCheck::IssuerName) == X509CheckStatus::Failed) result = result | 4096;

            restricted: X509DirectCheckPolicy! = at(1800000000L);
            restricted.clearSignatureAlgorithms();
            restricted.allowSignatureAlgorithm(X509SignatureAlgorithm::EcdsaSha256);
            restrictedResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(leaf, ca, restricted);
            if (!restrictedResult.satisfiesPolicy() && restrictedResult.status(X509DirectCheck::SignatureAlgorithm) == X509CheckStatus::Failed &&
                restrictedResult.status(X509DirectCheck::Signature) == X509CheckStatus::NotChecked) result = result | 8192;

            refused: int = 0;
            badInputs: X509DirectCheckPolicy! = at(1800000000L);
            try { badInputs.expectDnsName(String("*.example.org")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { badInputs.expectDnsName(String("a..example.org")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { badInputs.expectDnsName(String("example.org.")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { badInputs.expectDnsName(String("")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { badInputs.expectIpAddress(String("999.1.1.1")); } catch (e: CryptoException&) { refused = refused + 1; }
            if (refused == 5 && !badInputs.hasDnsName() && !badInputs.hasIpAddress()) result = result | 16384;

            swapped: X509DirectCheckResult! = X509DirectCheckResult::evaluate(ca, leaf, at(1800000000L));
            if (!swapped.satisfiesPolicy() && swapped.status(X509DirectCheck::IssuerCa) == X509CheckStatus::Failed) result = result | 32768;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    derByte(cert: const X509Certificate&, index: unsigned int) : int throws(CryptoException) {
        der: unsigned byte[]! = cert.der();
        if (index == 4294967295u) return (int) der.size;
        if (index >= der.size) return -2;
        return (int) der[index];
    }

    // Issuer-name linkage and self-issued detection use RFC 4518 name comparison. Where ICU is
    // unavailable the undecided cases fail closed. 1 case/space-variant issuer name,
    // 2 different issuer name, 4 unassigned code point, 8 self-issued rollover under pathLength 0
    nameMatchingTest() : int {
        result: int = 0;
        try {
            icu: bool = X509Name::isStringMatchingAvailable();
            ca: X509Certificate! = load(caDer());
            caseLeaf: X509Certificate! = load(caseLeafDer());
            caseResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(caseLeaf, ca, at(1800000000L));
            caseNameOk: bool = caseResult.status(X509DirectCheck::IssuerName) == X509CheckStatus::Passed;
            if (caseResult.status(X509DirectCheck::Signature) == X509CheckStatus::Passed &&
                caseNameOk == icu && caseResult.satisfiesPolicy() == icu) result = result | 1;

            otherLeaf: X509Certificate! = load(otherNameLeafDer());
            otherResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(otherLeaf, ca, at(1800000000L));
            if (otherResult.status(X509DirectCheck::IssuerName) == X509CheckStatus::Failed &&
                otherResult.status(X509DirectCheck::Signature) == X509CheckStatus::Passed &&
                !otherResult.satisfiesPolicy()) result = result | 2;

            unassignedLeaf: X509Certificate! = load(unassignedLeafDer());
            unassignedResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(unassignedLeaf, ca, at(1800000000L));
            if (unassignedResult.status(X509DirectCheck::IssuerName) == X509CheckStatus::Failed &&
                !unassignedResult.satisfiesPolicy()) result = result | 4;

            path0: X509Certificate! = load(path0Der());
            rollover: X509Certificate! = load(rolloverCaDer());
            rolloverResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(rollover, path0, at(1800000000L));
            pathOk: bool = rolloverResult.status(X509DirectCheck::IssuerPathLength) == X509CheckStatus::Passed;
            if (rolloverResult.status(X509DirectCheck::IssuerName) == X509CheckStatus::Passed &&
                rolloverResult.status(X509DirectCheck::Signature) == X509CheckStatus::Passed &&
                pathOk == icu) result = result | 8;
        } catch (e: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 AKI authorityCertIssuer fails closed, 2 issuer EKU restricts the requested purpose,
    // 4 critical issuer EKU is refused without a purpose and honoured with one,
    // 8 critical subject EKU is refused without a purpose and honoured with one,
    // 16 a refused DNS name or IP keeps the previously requested values,
    // 32 a replaced DNS name takes effect
    hardeningTest() : int {
        result: int = 0;
        try {
            ca: X509Certificate! = load(caDer());
            plain: X509DirectCheckPolicy! = at(1800000000L);
            server: X509DirectCheckPolicy! = at(1800000000L);
            server.requirePurpose(X509Purpose::TlsServer);
            client: X509DirectCheckPolicy! = at(1800000000L);
            client.requirePurpose(X509Purpose::TlsClient);

            aki: X509Certificate! = load(akiIssuerLeafDer());
            akiResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(aki, ca, plain);
            if (!akiResult.satisfiesPolicy() && akiResult.status(X509DirectCheck::IssuerKeyIdentifier) == X509CheckStatus::Failed &&
                akiResult.status(X509DirectCheck::Signature) == X509CheckStatus::Passed) result = result | 1;

            ekuCa: X509Certificate! = load(ekuCaDer());
            underEku: X509Certificate! = load(underEkuCaDer());
            if (ok(underEku, ekuCa, plain) && ok(underEku, ekuCa, client) && !ok(underEku, ekuCa, server)) result = result | 2;

            critCa: X509Certificate! = load(critEkuCaDer());
            underCrit: X509Certificate! = load(underCritEkuCaDer());
            critResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(underCrit, critCa, plain);
            if (!critResult.satisfiesPolicy() && critResult.status(X509DirectCheck::Extensions) == X509CheckStatus::Failed &&
                ok(underCrit, critCa, server) && !ok(underCrit, critCa, client)) result = result | 4;

            critLeaf: X509Certificate! = load(critEkuLeafDer());
            leafResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(critLeaf, ca, plain);
            if (!leafResult.satisfiesPolicy() && leafResult.status(X509DirectCheck::Extensions) == X509CheckStatus::Failed &&
                ok(critLeaf, ca, server)) result = result | 8;

            leaf: X509Certificate! = load(leafDer());
            kept: X509DirectCheckPolicy! = at(1800000000L);
            kept.expectDnsName(String("www.example.org"));
            kept.expectIpAddress(String("192.0.2.7"));
            refusedAfter: int = 0;
            try { kept.expectDnsName(String("a..example.org")); } catch (e: CryptoInvalidInputException&) { refusedAfter = refusedAfter + 1; }
            try { kept.expectIpAddress(String("999.1.1.1")); } catch (e: CryptoException&) { refusedAfter = refusedAfter + 1; }
            if (refusedAfter == 2 && kept.hasDnsName() && kept.hasIpAddress() && ok(leaf, ca, kept)) result = result | 16;
            kept.expectDnsName(String("evil.example.org"));
            if (!ok(leaf, ca, kept)) result = result | 32;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 parsed dates are exact continuous-timeline instants (leap offset applied),
    // 2 coversTime is exact at and around both bounds, 4 policy times keep their fraction,
    // 8 an inserted leap second is after a 23:59:59 notAfter, 16 builder refuses sub-second and
    // leap-second instants and keeps its previous validity, 32 successful K-built round trip
    dateTest() : int {
        result: int = 0;
        try {
            nano: k::time::Duration = k::time::Duration::ofNanos(1L);
            half: k::time::Duration = k::time::Duration::ofMillis(500L);
            ca: X509Certificate! = load(caDer());
            leaf: X509Certificate! = load(leafDer());
            first: k::time::Instant = leaf.notBefore();
            last: k::time::Instant = leaf.notAfter();
            if (first == instant(1700000000L) && last == instant(2000000000L) &&
                first.nanoAdjustment() == 0 && last.nanoAdjustment() == 0 &&
                first.epochSeconds() - 1700000000L == 27L && first.toPosixSeconds() == 1700000000L &&
                first != k::time::Instant::ofEpochSecond(1700000000L)) result = result | 1;

            if (leaf.coversTime(first) && leaf.coversTime(last) && !leaf.coversTime(first.minus(nano)) &&
                !leaf.coversTime(last.plus(nano)) && leaf.coversTime(first.plus(half)) &&
                leaf.coversTime(last.minus(nano)) && !leaf.coversTime(last.plus(half))) result = result | 2;

            exactPolicy: X509DirectCheckPolicy! = X509DirectCheckPolicy::atTime(last);
            exactResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(leaf, ca, exactPolicy);
            lateInstant: k::time::Instant = last.plus(nano);
            latePolicy: X509DirectCheckPolicy! = X509DirectCheckPolicy::atTime(lateInstant);
            lateResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(leaf, ca, latePolicy);
            earlyInstant: k::time::Instant = first.minus(nano);
            earlyPolicy: X509DirectCheckPolicy! = X509DirectCheckPolicy::atTime(earlyInstant);
            earlyResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(leaf, ca, earlyPolicy);
            if (exactResult.satisfiesPolicy() && exactResult.evaluationTime() == last &&
                latePolicy.evaluationTime() == lateInstant && lateResult.evaluationTime() == lateInstant &&
                lateResult.status(X509DirectCheck::SubjectValidity) == X509CheckStatus::Failed &&
                earlyResult.status(X509DirectCheck::SubjectValidity) == X509CheckStatus::Failed &&
                earlyResult.status(X509DirectCheck::Signature) == X509CheckStatus::Passed) result = result | 4;

            // 2016-12-31 23:59:59 UTC, then the inserted leap second 23:59:60, then 2017-01-01.
            lastSecond: k::time::Instant = instant(1483228799L);
            leapSecond: k::time::Instant = lastSecond.plus(k::time::Duration::ofSeconds(1L));
            nextDay: k::time::Instant = instant(1483228800L);
            pair: EdKeyPair! = EdKeyPair::ed25519();
            key: EdPrivateKey! = pair.privateKey();
            builder: X509CertificateBuilder! = new X509CertificateBuilder();
            subject: X509Name! = name(String("Leap CA"));
            builder.subject(subject);
            builder.validity(instant(1483228000L), lastSecond);
            builder.certificateAuthority(0u);
            builder.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
            leapCert: X509Certificate! = builder.selfSignEdDsa(key);
            leapPolicy: X509DirectCheckPolicy! = X509DirectCheckPolicy::atTime(leapSecond);
            leapResult: X509DirectCheckResult! = X509DirectCheckResult::evaluate(leapCert, leapCert, leapPolicy);
            if (nextDay.minus(lastSecond) == k::time::Duration::ofSeconds(2L) && leapCert.notAfter() == lastSecond &&
                leapCert.coversTime(lastSecond) && !leapCert.coversTime(leapSecond) && !leapCert.coversTime(nextDay) &&
                leapResult.status(X509DirectCheck::SubjectValidity) == X509CheckStatus::Failed) result = result | 8;

            refused: int = 0;
            kept: X509CertificateBuilder! = new X509CertificateBuilder();
            keptName: X509Name! = name(String("Kept"));
            kept.subject(keptName);
            kept.validity(instant(1700000000L), instant(1800000000L));
            kept.certificateAuthority(0u);
            kept.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
            try { kept.validity(instant(1700000000L).plus(nano), instant(1800000000L)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { kept.validity(instant(1700000000L), instant(1800000000L).plus(half)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { kept.validity(instant(1700000000L), leapSecond); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { kept.validity(instant(1800000000L), instant(1700000000L)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { kept.validity(instant(1800000000L).plus(nano), instant(1700000000L)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            keptCert: X509Certificate! = kept.selfSignEdDsa(key);
            if (refused == 5 && keptCert.notBefore() == instant(1700000000L) && keptCert.notAfter() == instant(1800000000L)) result = result | 16;

            if (keptCert.notBeforeText() == String("231114221320Z") && keptCert.notAfterText() == String("270115080000Z") &&
                leapCert.notAfterText() == String("161231235959Z")) result = result | 32;
        } catch (x: CryptoException&) {
            return -1;
        } catch (t: k::time::TemporalException&) {
            return -2;
        }
        return result;
    }

    // Deterministic K-built chain for OpenSSL interoperability: 0 CA, 1 leaf.
    // Each certificate is used by reference only: assigning an owner would move it.
    interopByte(which: int, index: unsigned int) : int {
        try {
            leafKey: EdPublicKey! = AsymmetricKeySerialization::loadEdPublic(leafSpki(), KeyLoadOptions::detect());
            caKey: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
            caName: X509Name! = name(String("Interop CA"));
            ca: X509CertificateBuilder! = new X509CertificateBuilder();
            ca.subject(caName);
            ca.validity(instant(1700000000L), instant(4102444800L));
            ca.certificateAuthority(0u);
            ca.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
            one: unsigned byte[]! = new unsigned byte[1u];
            one[0u] = 1;
            ca.serial(one);
            root: X509Certificate! = ca.selfSignEdDsa(caKey);
            if (which == 0) return derByte(root, index);
            {
                leafName: X509Name! = name(String("interop.example.org"));
                leaf: X509CertificateBuilder! = new X509CertificateBuilder();
                leaf.subject(leafName);
                leaf.validity(instant(1700000000L), instant(2000000000L));
                leaf.endEntity();
                leaf.keyUsage(usage(X509KeyUsageBit::DigitalSignature));
                leaf.addExtendedKeyUsage(String("1.3.6.1.5.5.7.3.1"));
                leaf.subjectPublicKey(leafKey);
                sans: X509GeneralNamesBuilder;
                sans.addDns(String("interop.example.org"));
                names: X509GeneralNames! = sans.build();
                leaf.subjectAltNames(names, false);
                two: unsigned byte[]! = new unsigned byte[1u];
                two[0u] = 2;
                leaf.serial(two);
                issued: X509Certificate! = leaf.signEdDsa(root, caKey);
                return derByte(issued, index);
            }
            return -3;
        } catch (e: CryptoException&) {
            return -1;
        }
    }
)K";

    return "    module __x509_verify_test__;\n    import k::crypto;\n" + source + body;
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

}  // namespace

TEST_CASE("X.509 direct issuer checks accept OpenSSL and K certificates under an explicit policy",
          "[crypto][x509][verify]") {
    CHECK(run("positiveTest") == 1023);
}

TEST_CASE("X.509 direct issuer checks fail closed on every locally detectable defect",
          "[crypto][x509][verify][rejection]") {
    CHECK(run("negativeTest") == 65535);
}

TEST_CASE("X.509 direct checks select algorithms for K-issued RSA PKCS#1 v1.5 SHA-2 certificates",
          "[crypto][x509][verify][rsa-pkcs1-direct]") {
    CHECK(run("pkcs1DirectTest") == 255);
}

TEST_CASE("X.509 direct issuer checks fail closed on semantics they cannot enforce",
          "[crypto][x509][verify][rejection]") {
    CHECK(run("hardeningTest") == 63);
}

TEST_CASE("X.509 direct checks compare issuer and self-issued Names with RFC 4518 matching",
          "[crypto][x509][verify][x509-name]") {
    CHECK(run("nameMatchingTest") == 15);
}

TEST_CASE("X.509 dates are exact k::time::Instant values and refuse lossy encoding",
          "[crypto][x509][verify][time]") {
    CHECK(run("dateTest") == 63);
}

TEST_CASE("X.509 signature verification and name checks agree with OpenSSL",
          "[crypto][x509][verify][interop]") {
    auto& h = harness();
    const Fixtures& f = h.fixtures;
    EVP_PKEY* ca = X509_get0_pubkey(f["ca"]);
    REQUIRE(ca != nullptr);

    // The certificates the K tests accept or reject are valid or invalid under OpenSSL too.
    CHECK(X509_verify(f["leaf"], ca) == 1);
    CHECK(X509_verify(f["forged"], ca) != 1);
    CHECK(X509_verify(f["rsaSha1Leaf"], X509_get0_pubkey(f["rsaCa"])) == 1);
    CHECK(X509_check_issued(f["ca"], f["leaf"]) == X509_V_OK);

    CHECK(X509_check_host(f["leaf"], "www.example.org", 0, 0, nullptr) == 1);
    CHECK(X509_check_host(f["leaf"], "evil.example.org", 0, 0, nullptr) != 1);
    CHECK(X509_check_host(f["wild"], "a.example.org", 0, 0, nullptr) == 1);
    CHECK(X509_check_host(f["wild"], "example.org", 0, 0, nullptr) != 1);
    CHECK(X509_check_host(f["wild"], "a.b.example.org", 0, 0, nullptr) != 1);
    CHECK(X509_check_ip_asc(f["leaf"], "192.0.2.7", 0) == 1);
    CHECK(X509_check_ip_asc(f["leaf"], "192.0.2.8", 0) != 1);

    // Self-issued, non-CA and critical-extension facts used by the policy.
    CHECK(X509_check_ca(f["ca"]) != 0);
    CHECK(X509_check_ca(f["notCa"]) == 0);
    CHECK((X509_get_key_usage(f["noCertSign"]) & KU_KEY_CERT_SIGN) == 0);
    CHECK((X509_get_extension_flags(f["unknownCritical"]) & EXFLAG_CRITICAL) != 0);

    // A K-built chain verifies under OpenSSL as well.
    REQUIRE(h.jit);
    auto fn = h.jit->lookup_symbol<int(*)(int, unsigned int)>("interopByte");
    REQUIRE(fn);
    CertPtr built[2];
    for (int which = 0; which < 2; ++which) {
        int size = fn(which, 0xFFFFFFFFu);
        REQUIRE(size > 0);
        Bytes der(static_cast<size_t>(size));
        for (int i = 0; i < size; ++i) {
            int value = fn(which, static_cast<unsigned int>(i));
            REQUIRE(value >= 0);
            der[static_cast<size_t>(i)] = static_cast<unsigned char>(value);
        }
        const unsigned char* p = der.data();
        built[which].reset(d2i_X509(nullptr, &p, size));
        REQUIRE(built[which] != nullptr);
    }
    EVP_PKEY* builtCa = X509_get0_pubkey(built[0].get());
    REQUIRE(builtCa != nullptr);
    CHECK(X509_verify(built[1].get(), builtCa) == 1);
    CHECK(X509_check_host(built[1].get(), "interop.example.org", 0, 0, nullptr) == 1);
}
