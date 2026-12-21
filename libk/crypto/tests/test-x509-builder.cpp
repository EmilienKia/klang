/*
 * K Language crypto X.509 certificate creation and signing integration tests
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
using CertPtr = std::unique_ptr<X509, Deleter<X509, X509_free>>;
using KeyPtr = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY, EVP_PKEY_free>>;
using StorePtr = std::unique_ptr<X509_STORE, Deleter<X509_STORE, X509_STORE_free>>;
using StoreCtxPtr = std::unique_ptr<X509_STORE_CTX, Deleter<X509_STORE_CTX, X509_STORE_CTX_free>>;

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

// Ed25519 keys come from OpenSSL (PKCS#8 and SPKI DER); Ed25519 signatures are deterministic, so
// the certificates built by K with explicit serials are identical on every call.
struct Fixtures {
    KeyPtr caKey = generateEd25519();
    KeyPtr leafKey = generateEd25519();
    KeyPtr rsaKey = generateRsa();
};

std::string testSource(const Fixtures& fixtures) {
    std::string source;
    source += kBytes("caKeyDer", privateDer(fixtures.caKey.get()));
    source += kBytes("leafSpki", publicDer(fixtures.leafKey.get()));
    source += kBytes("rsaKeyDer", privateDer(fixtures.rsaKey.get()));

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
    oneByte(v: unsigned int) : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[1u];
        out[0u] = (unsigned byte) v;
        return out;
    }
    name(commonName: const String&) : X509Name! throws(CryptoException) {
        builder: X509NameBuilder;
        builder.country(String("FR"));
        builder.organization(String("Example"));
        builder.commonName(commonName);
        return builder.build();
    }
    usage(bit: X509KeyUsageBit) : X509KeyUsage {
        value: X509KeyUsage = X509KeyUsage::none();
        return value.with(bit);
    }
    caBuilder(commonName: const String&) : X509CertificateBuilder! throws(CryptoException) {
        builder: X509CertificateBuilder! = new X509CertificateBuilder();
        subject: X509Name! = name(commonName);
        builder.subject(subject);
        builder.validity(instant(1700000000L), instant(4102444800L));
        builder.certificateAuthority(0u);
        builder.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
        return builder;
    }
    leafBuilder(commonName: const String&) : X509CertificateBuilder! throws(CryptoException) {
        builder: X509CertificateBuilder! = new X509CertificateBuilder();
        subject: X509Name! = name(commonName);
        builder.subject(subject);
        builder.validity(instant(1700000000L), instant(2000000000L));
        builder.endEntity();
        builder.keyUsage(usage(X509KeyUsageBit::DigitalSignature));
        return builder;
    }

    class FixedSerial : public X509SerialAllocator {
    public:
        calls: int;
        FixedSerial() : calls(0) {}
        override allocate(request: const X509SerialRequest&) : unsigned byte[]! throws(CryptoException) {
            calls = calls + 1;
            return oneByte(9u);
        }
    }

    // Deterministic RSA PKCS#1 v1.5 CA (2) and leaf (3) certificates for the OpenSSL chain verification.
    rsaInteropCertificate(which: int) : X509Certificate! throws(CryptoException) {
        none: EncryptionInputs! = new EncryptionInputs();
        nocb: NoEncryptionInputCallback! = new NoEncryptionInputCallback();
        rsaKey: RsaPrivateKey! = AsymmetricKeySerialization::loadRsaPrivate(rsaKeyDer(), KeyLoadOptions::detect(), none, nocb);
        ca: X509CertificateBuilder! = caBuilder(String("RSA PKCS1 Root CA"));
        ca.serial(oneByte(3u));
        root: X509Certificate! = ca.selfSignRsaPkcs1(rsaKey, String("SHA-256"));
        if (which == 2) return root;
        leafKey: EdPublicKey! = AsymmetricKeySerialization::loadEdPublic(leafSpki(), KeyLoadOptions::detect());
        leaf: X509CertificateBuilder! = leafBuilder(String("rsa-leaf.example.org"));
        leaf.serial(oneByte(4u));
        leaf.subjectPublicKey(leafKey);
        names: X509GeneralNamesBuilder;
        names.addDns(String("rsa-leaf.example.org"));
        sans: X509GeneralNames! = names.build();
        leaf.subjectAltNames(sans, false);
        leaf.addExtendedKeyUsage(String("1.3.6.1.5.5.7.3.1"));
        return leaf.signRsaPkcs1(root, rsaKey, String("SHA-384"));
    }

    // Deterministic CA (0) and leaf (1) certificates for the OpenSSL chain verification.
    interopCertificate(which: int) : X509Certificate! throws(CryptoException) {
        if (which >= 2) return rsaInteropCertificate(which);
        caKey: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
        ca: X509CertificateBuilder! = caBuilder(String("Test Root CA"));
        ca.serial(oneByte(1u));
        root: X509Certificate! = ca.selfSignEdDsa(caKey);
        if (which == 0) return root;
        leafKey: EdPublicKey! = AsymmetricKeySerialization::loadEdPublic(leafSpki(), KeyLoadOptions::detect());
        leaf: X509CertificateBuilder! = leafBuilder(String("leaf.example.org"));
        leaf.serial(oneByte(2u));
        leaf.subjectPublicKey(leafKey);
        names: X509GeneralNamesBuilder;
        names.addDns(String("leaf.example.org"));
        names.addIp(String("192.0.2.7"));
        sans: X509GeneralNames! = names.build();
        leaf.subjectAltNames(sans, false);
        leaf.addExtendedKeyUsage(String("1.3.6.1.5.5.7.3.1"));
        return leaf.signEdDsa(root, caKey);
    }
    interopByte(which: int, index: unsigned int) : int {
        try {
            cert: X509Certificate! = interopCertificate(which);
            der: unsigned byte[]! = cert.der();
            if (index == 4294967295u) return (int) der.size;
            if (index >= der.size) return -2;
            return (int) der[index];
        } catch (e: CryptoException&) {
            return -1;
        }
    }

    // 1 self-signed SHA-256 root with the PKCS#1 v1.5 OID and NULL parameters, 2 SHA-384 issued leaf with linkage,
    // 4 SHA-224 and SHA-512 algorithm OIDs, 8 SHA-1 and unknown digests refused, 16 PSS verification rejects a
    // PKCS#1 v1.5 signature, 32 allocator overloads, 64 allocator with explicit serial refused, 128 wrong issuer key is a key mismatch
    pkcs1Test() : int {
        result: int = 0;
        try {
            rsa: RsaKeyPair! = RsaKeyPair::generate(2048u);
            rsaKey: RsaPrivateKey! = rsa.privateKey();
            rsaPub: RsaPublicKey! = rsa.publicKey();
            ca: X509CertificateBuilder! = caBuilder(String("PKCS1 CA"));
            root: X509Certificate! = ca.selfSignRsaPkcs1(rsaKey, String("SHA-256"));
            rootSignature: unsigned byte[]! = root.signature();
            if (root.signatureAlgorithmOid() == String("1.2.840.113549.1.1.11") && root.signatureAlgorithmsMatch() &&
                rootSignature.size == 256u && root.serialNumber().size == 20u &&
                RsaPkcs1::verify(rsaPub, String("SHA-256"), root.tbsDer(), root.signature())) result = result | 1;

            leafPair: EdKeyPair! = EdKeyPair::ed25519();
            leafPub: EdPublicKey! = leafPair.publicKey();
            leaf: X509CertificateBuilder! = leafBuilder(String("PKCS1 leaf"));
            leaf.subjectPublicKey(leafPub);
            issued: X509Certificate! = leaf.signRsaPkcs1(root, rsaKey, String("SHA-384"));
            aki: X509AuthorityKeyIdentifier! = issued.authorityKeyIdentifier();
            if (same(issued.issuerDer(), root.subjectDer()) && same(aki.keyIdentifier(), root.subjectKeyIdentifier()) &&
                issued.signatureAlgorithmOid() == String("1.2.840.113549.1.1.12") && issued.signatureAlgorithmsMatch() &&
                RsaPkcs1::verify(rsaPub, String("SHA-384"), issued.tbsDer(), issued.signature())) result = result | 2;

            c224: X509CertificateBuilder! = caBuilder(String("CA224"));
            r224: X509Certificate! = c224.selfSignRsaPkcs1(rsaKey, String("SHA-224"));
            c512: X509CertificateBuilder! = caBuilder(String("CA512"));
            r512: X509Certificate! = c512.selfSignRsaPkcs1(rsaKey, String("SHA-512"));
            if (r224.signatureAlgorithmOid() == String("1.2.840.113549.1.1.14") &&
                r512.signatureAlgorithmOid() == String("1.2.840.113549.1.1.13") &&
                RsaPkcs1::verify(rsaPub, String("SHA-224"), r224.tbsDer(), r224.signature()) &&
                RsaPkcs1::verify(rsaPub, String("SHA-512"), r512.tbsDer(), r512.signature())) result = result | 4;

            refused: int = 0;
            c1: X509CertificateBuilder! = caBuilder(String("CA1"));
            try { c1.selfSignRsaPkcs1(rsaKey, String("SHA-1")); } catch (e: CryptoUnsupportedException&) { refused = refused + 1; }
            try { c1.signRsaPkcs1(root, rsaKey, String("MD5")); } catch (e: CryptoUnsupportedException&) { refused = refused + 1; }
            if (refused == 2) result = result | 8;

            if (!RsaPss::verify(rsaPub, String("SHA-256"), root.tbsDer(), root.signature())) result = result | 16;

            selfSource: FixedSerial! = new FixedSerial();
            issuedSource: FixedSerial! = new FixedSerial();
            ca2: X509CertificateBuilder! = caBuilder(String("PKCS1 CA 2"));
            root2: X509Certificate! = ca2.selfSignRsaPkcs1(rsaKey, String("SHA-256"), selfSource);
            leaf2: X509CertificateBuilder! = leafBuilder(String("PKCS1 leaf 2"));
            leaf2.subjectPublicKey(leafPub);
            issued2: X509Certificate! = leaf2.signRsaPkcs1(root2, rsaKey, String("SHA-256"), issuedSource);
            serial1: unsigned byte[]! = root2.serialNumber();
            serial2: unsigned byte[]! = issued2.serialNumber();
            if (selfSource.calls == 1 && issuedSource.calls == 1 && serial1[0u] == 9 && serial2[0u] == 9 &&
                RsaPkcs1::verify(rsaPub, String("SHA-256"), issued2.tbsDer(), issued2.signature())) result = result | 32;

            explicitSerial: X509CertificateBuilder! = caBuilder(String("CA3"));
            explicitSerial.serial(oneByte(1u));
            unused: FixedSerial! = new FixedSerial();
            conflicts: int = 0;
            try { explicitSerial.selfSignRsaPkcs1(rsaKey, String("SHA-256"), unused); }
            catch (e: CryptoInvalidInputException&) { conflicts = conflicts + 1; }
            try { explicitSerial.signRsaPkcs1(root, rsaKey, String("SHA-256"), unused); }
            catch (e: CryptoInvalidInputException&) { conflicts = conflicts + 1; }
            if (conflicts == 2 && unused.calls == 0) result = result | 64;

            other: RsaKeyPair! = RsaKeyPair::generate(2048u);
            otherKey: RsaPrivateKey! = other.privateKey();
            leaf3: X509CertificateBuilder! = leafBuilder(String("PKCS1 leaf 3"));
            leaf3.subjectPublicKey(leafPub);
            try { leaf3.signRsaPkcs1(root, otherKey, String("SHA-256")); }
            catch (e: CryptoKeyMismatchException&) { result = result | 128; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 ECDSA self-signed CA with exact extensions, 2 ECDSA-signed leaf with issuer linkage and verified
    // signature, 4 RSA-PSS self-signed with explicit parameters, 8 Ed448 with explicit serial and
    // GeneralizedTime validity, 16 Ed25519 leaf under an EC CA, 32 SHA-512 ECDSA on P-384
    signingTest() : int {
        result: int = 0;
        try {
            pair: EcKeyPair! = EcKeyPair::P256();
            key: EcPrivateKey! = pair.privateKey();
            pub: EcPublicKey! = pair.publicKey();
            ca: X509CertificateBuilder! = caBuilder(String("EC CA"));
            root: X509Certificate! = ca.selfSignEcdsa(key, String("SHA-256"));
            bc: X509BasicConstraints = root.basicConstraints();
            ski: unsigned byte[]! = root.subjectKeyIdentifier();
            if (root.version() == 3 && same(root.issuerDer(), root.subjectDer()) && bc.isCa() && bc.hasPathLength() && bc.pathLength() == 0u &&
                root.extensionIsCritical(root.indexOfExtension(String("2.5.29.19"))) &&
                root.keyUsage().mask() == 32u && root.extensionIsCritical(root.indexOfExtension(String("2.5.29.15"))) &&
                ski.size == 20u && !root.hasAuthorityKeyIdentifier() && root.serialNumber().size == 20u &&
                root.signatureAlgorithmOid() == String("1.2.840.10045.4.3.2") && root.signatureAlgorithmsMatch() &&
                Ecdsa::verify(pub, String("SHA-256"), root.tbsDer(), root.signature())) result = result | 1;

            leafPair: EcKeyPair! = EcKeyPair::P256();
            leafPub: EcPublicKey! = leafPair.publicKey();
            leaf: X509CertificateBuilder! = leafBuilder(String("EC leaf"));
            leaf.subjectPublicKey(leafPub);
            issued: X509Certificate! = leaf.signEcdsa(root, key, String("SHA-384"));
            aki: X509AuthorityKeyIdentifier! = issued.authorityKeyIdentifier();
            if (same(issued.issuerDer(), root.subjectDer()) && aki.hasKeyIdentifier() && same(aki.keyIdentifier(), ski) &&
                !aki.hasAuthorityIssuer() && !aki.hasAuthoritySerialNumber() &&
                issued.basicConstraints().isCa() == false && issued.signatureAlgorithmOid() == String("1.2.840.10045.4.3.3") &&
                same(issued.subjectPublicKeyInfoDer(), AsymmetricKeySerialization::exportPublic(leafPub, PublicKeyExportOptions::der())) &&
                Ecdsa::verify(pub, String("SHA-384"), issued.tbsDer(), issued.signature())) result = result | 2;

            rsa: RsaKeyPair! = RsaKeyPair::generate(2048u);
            rsaKey: RsaPrivateKey! = rsa.privateKey();
            rsaPub: RsaPublicKey! = rsa.publicKey();
            rsaBuilder: X509CertificateBuilder! = caBuilder(String("RSA CA"));
            rsaRoot: X509Certificate! = rsaBuilder.selfSignRsaPss(rsaKey, String("SHA-256"));
            if (rsaRoot.signatureAlgorithmOid() == String("1.2.840.113549.1.1.10") && rsaRoot.signatureAlgorithmsMatch() &&
                rsaRoot.publicKey().keyType() == AsymmetricKeyType::Rsa &&
                RsaPss::verify(rsaPub, String("SHA-256"), rsaRoot.tbsDer(), rsaRoot.signature())) result = result | 4;

            edPair: EdKeyPair! = EdKeyPair::ed448();
            edKey: EdPrivateKey! = edPair.privateKey();
            edPub: EdPublicKey! = edPair.publicKey();
            edBuilder: X509CertificateBuilder! = caBuilder(String("Ed448 CA"));
            serial: unsigned byte[]! = new unsigned byte[3u];
            serial[0u] = 0;
            serial[1u] = 0;
            serial[2u] = 5;
            edBuilder.serial(serial);
            edRoot: X509Certificate! = edBuilder.selfSignEdDsa(edKey);
            s: unsigned byte[]! = edRoot.serialNumber();
            if (s.size == 1u && s[0u] == 5 && edRoot.notBefore() == instant(1700000000L) && edRoot.notAfter() == instant(4102444800L) &&
                edRoot.notAfterText() == String("21000101000000Z") && edRoot.notBeforeText() == String("231114221320Z") &&
                edRoot.signatureAlgorithmOid() == String("1.3.101.113") &&
                EdDsa::verify(edPub, edRoot.tbsDer(), edRoot.signature())) result = result | 8;

            edLeafPair: EdKeyPair! = EdKeyPair::ed25519();
            edLeafPub: EdPublicKey! = edLeafPair.publicKey();
            edLeaf: X509CertificateBuilder! = leafBuilder(String("Ed leaf"));
            edLeaf.subjectPublicKey(edLeafPub);
            edIssued: X509Certificate! = edLeaf.signEcdsa(root, key, String("SHA-256"));
            if (edIssued.publicKey().keyType() == AsymmetricKeyType::Ed25519 &&
                Ecdsa::verify(pub, String("SHA-256"), edIssued.tbsDer(), edIssued.signature())) result = result | 16;

            p384: EcKeyPair! = EcKeyPair::P384();
            p384Key: EcPrivateKey! = p384.privateKey();
            p384Pub: EcPublicKey! = p384.publicKey();
            p384Builder: X509CertificateBuilder! = caBuilder(String("P-384 CA"));
            p384Root: X509Certificate! = p384Builder.selfSignEcdsa(p384Key, String("SHA-512"));
            if (p384Root.signatureAlgorithmOid() == String("1.2.840.10045.4.3.4") &&
                Ecdsa::verify(p384Pub, String("SHA-512"), p384Root.tbsDer(), p384Root.signature())) result = result | 32;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    bytesOf(text: const String&) : unsigned byte[]! {
        raw: unsigned byte[]! = text.toUtf8();
        n: unsigned int = raw.size;
        if (n != 0u && raw[n - 1u] == 0) n = n - 1u;
        out: unsigned byte[]! = new unsigned byte[n];
        i: unsigned int = 0u;
        while (i < n) { out[i] = raw[i]; i = i + 1u; }
        return out;
    }
    single(oid: const String&, tag: int, text: const String&) : X509Name! throws(CryptoException) {
        builder: X509NameBuilder;
        builder.addRaw(oid, tag, bytesOf(text));
        return builder.build();
    }
    // Outcome with ICU, then without ICU, as 0 Match, 1 NoMatch, 2 Unsupported.
    outcome(a: const X509Name&, b: const X509Name&) : int throws(CryptoException) {
        r: X509NameMatch = a.compare(b);
        if (r == X509NameMatch::Match) return 0;
        if (r == X509NameMatch::NoMatch) return 1;
        return 2;
    }
    expect(a: const X509Name&, b: const X509Name&, withIcu: int, withoutIcu: int) : bool throws(CryptoException) {
        want: int = withoutIcu;
        if (X509Name::isStringMatchingAvailable()) want = withIcu;
        return outcome(a, b) == want && outcome(b, a) == want;
    }

    expectText(a: const String&, b: const String&, withIcu: int, withoutIcu: int) : bool throws(CryptoException) {
        first: X509Name! = name(a);
        second: X509Name! = name(b);
        return expect(first, second, withIcu, withoutIcu);
    }

    // 1 identical DER and sameEncodingAs, 2 case and space folding, 4 Unicode normalization and
    // ignorable characters, 8 different values, 16 unknown attribute types never match unless identical,
    // 32 structure, attribute type and position differences, 64 string types and IA5 rule,
    // 128 multi-valued RDNs and matches() failing explicitly, 256 unassigned code point,
    // 512 leading, trailing and all-space runs, and a space followed by a combining mark,
    // 1024 U+FFFD is prohibited (RFC 4518 2.4; identical Names still match by byte identity),
    // 2048 U+200E is mapped to nothing (RFC 4518 2.2), 4096..65536 the Unicode 3.2 decompositions of
    // U+2F868, U+2F874, U+2F91F, U+2F95F and U+2F9BF, 131072, 262144 and 524288 the 13 code points
    // both mapped and prohibited in the ICU data (U+200E-200F, U+202A-202C; U+202D-202E, U+206A-206B;
    // U+206C-206F), 1048576 controls (U+F951, post-3.2 U+36FC not equated, U+200C)
    nameCompareTest() : int {
        result: int = 0;
        try {
            a: X509Name! = name(String("Example Org"));
            b: X509Name! = name(String("Example Org"));
            if (a.compare(b) == X509NameMatch::Match && a.matches(b) && a.sameEncodingAs(b)) result = result | 1;

            spaced: X509Name! = name(String("  example   ORG "));
            if (expect(a, spaced, 0, 2) && !a.sameEncodingAs(spaced)) result = result | 2;

            composed: X509Name! = name(String("caf\u00e9"));
            decomposed: X509Name! = name(String("cafe\u0301"));
            hyphen: X509Name! = name(String("ca\u00adf\u00e9"));
            if (expect(composed, decomposed, 0, 2) && expect(composed, hyphen, 0, 2)) result = result | 4;

            other: X509Name! = name(String("Other Org"));
            if (expect(a, other, 1, 2)) result = result | 8;

            unknown: String = String("1.3.6.1.4.1.99999.7");
            u1: X509Name! = single(unknown, 12, String("opaque"));
            u2: X509Name! = single(unknown, 12, String("opaque"));
            u3: X509Name! = single(unknown, 12, String("OPAQUE"));
            gotUnsupported: bool = false;
            try { u1.matches(u3); } catch (e: CryptoUnsupportedException&) { gotUnsupported = true; }
            if (u1.compare(u2) == X509NameMatch::Match && outcome(u1, u3) == 2 && gotUnsupported) result = result | 16;

            builderOne: X509NameBuilder;
            builderOne.commonName(String("x"));
            builderOne.organization(String("x"));
            twoRdns: X509Name! = builderOne.build();
            builderTwo: X509NameBuilder;
            builderTwo.organization(String("x"));
            builderTwo.commonName(String("x"));
            swapped: X509Name! = builderTwo.build();
            oneRdn: X509Name! = single(String("2.5.4.3"), 12, String("x"));
            organizationOnly: X509Name! = single(String("2.5.4.10"), 12, String("x"));
            if (expect(twoRdns, oneRdn, 1, 1) && expect(oneRdn, organizationOnly, 1, 1) &&
                expect(twoRdns, swapped, 1, 1)) result = result | 32;

            printable: X509Name! = single(String("2.5.4.3"), 19, String("ABC"));
            utf8: X509Name! = single(String("2.5.4.3"), 12, String("abc"));
            teletex: X509Name! = single(String("2.5.4.3"), 20, String("ABC"));
            dcIa5: X509Name! = single(String("0.9.2342.19200300.100.1.25"), 22, String("Example"));
            dcIa5Lower: X509Name! = single(String("0.9.2342.19200300.100.1.25"), 22, String("example"));
            dcUtf8: X509Name! = single(String("0.9.2342.19200300.100.1.25"), 12, String("example"));
            if (expect(printable, utf8, 0, 2) && outcome(teletex, utf8) == 2 && expect(dcIa5, dcIa5Lower, 0, 2) &&
                outcome(dcIa5, dcUtf8) == 2) result = result | 64;

            multiOne: X509NameBuilder;
            multiOne.add(String("2.5.4.3"), String("Ab"));
            multiOne.addToCurrentRdn(String("2.5.4.10"), String("x"));
            multiTwo: X509NameBuilder;
            multiTwo.add(String("2.5.4.3"), String("aB"));
            multiTwo.addToCurrentRdn(String("2.5.4.10"), String("X"));
            multiThree: X509NameBuilder;
            multiThree.add(String("2.5.4.3"), String("aB"));
            multiThree.addToCurrentRdn(String("2.5.4.10"), String("y"));
            m1: X509Name! = multiOne.build();
            m2: X509Name! = multiTwo.build();
            m3: X509Name! = multiThree.build();
            if (expect(m1, m2, 0, 2) && expect(m1, m3, 1, 2) && expect(m1, oneRdn, 1, 1)) result = result | 128;

            unassigned: X509Name! = name(String("a\u0378"));
            if (outcome(unassigned, other) == 2 && outcome(unassigned, unassigned) == 0) result = result | 256;

            leading: X509Name! = name(String("  Example Org"));
            trailing: X509Name! = name(String("Example Org  "));
            blank: X509Name! = name(String("   "));
            oneSpace: X509Name! = name(String(" "));
            marked: X509Name! = name(String(" \u0301a"));
            plain: X509Name! = name(String("a"));
            if (expect(leading, a, 0, 2) && expect(trailing, a, 0, 2) && expect(blank, oneSpace, 0, 2) &&
                expect(marked, plain, 1, 2)) result = result | 512;

            replacement: X509Name! = name(String("a\uFFFD b"));
            replacementVariant: X509Name! = name(String("A\uFFFD  B"));
            if (expect(replacement, replacementVariant, 2, 2) && outcome(replacement, other) == 2 &&
                outcome(replacement, replacement) == 0) result = result | 1024;

            lrm: X509Name! = name(String("a\u200Eb"));
            lrmPlain: X509Name! = name(String("AB"));
            if (expect(lrm, lrmPlain, 0, 2)) result = result | 2048;

            // Unicode 3.2 decompositions of the Corrigendum 4 ideographs (UnicodeData-3.2.0.txt)
            if (expectText(String("\U0002F868"), String("\U0002136A"), 0, 2)) result = result | 4096;
            if (expectText(String("\U0002F874"), String("\u5F33"), 0, 2)) result = result | 8192;
            if (expectText(String("\U0002F91F"), String("\u43AB"), 0, 2)) result = result | 16384;
            if (expectText(String("\U0002F95F"), String("\u7AAE"), 0, 2)) result = result | 32768;
            if (expectText(String("\U0002F9BF"), String("\u4D57"), 0, 2)) result = result | 65536;

            // Code points listed both as mapped and prohibited in the ICU 74.2 profile data
            if (expectText(String("a\u200Eb"), String("ab"), 0, 2) && expectText(String("a\u200Fb"), String("ab"), 0, 2) &&
                expectText(String("a\u202Ab"), String("ab"), 0, 2) && expectText(String("a\u202Bb"), String("ab"), 0, 2) &&
                expectText(String("a\u202Cb"), String("ab"), 0, 2)) result = result | 131072;
            if (expectText(String("a\u202Db"), String("ab"), 0, 2) && expectText(String("a\u202Eb"), String("ab"), 0, 2) &&
                expectText(String("a\u206Ab"), String("ab"), 0, 2) && expectText(String("a\u206Bb"), String("ab"), 0, 2)) result = result | 262144;
            if (expectText(String("a\u206Cb"), String("ab"), 0, 2) && expectText(String("a\u206Db"), String("ab"), 0, 2) &&
                expectText(String("a\u206Eb"), String("ab"), 0, 2) && expectText(String("a\u206Fb"), String("ab"), 0, 2)) result = result | 524288;

            // Controls: unchanged compatibility mapping, post-3.2 decomposition not equated, plain ignorable
            if (expectText(String("\uF951"), String("\u964B"), 0, 2) &&
                expectText(String("\U0002F868"), String("\u36FC"), 1, 2) &&
                expectText(String("a\u200Cb"), String("ab"), 0, 2)) result = result | 1048576;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Issuing a CA whose subject is self-issued under an issuer with pathLenConstraint 0 does not consume the
    // path length budget. Self-issued is decided by X509Name::compare; an undecidable comparison (no ICU or an
    // unassigned code point) counts as not self-issued, so the CA is refused (fail closed).
    // 1 a case/space-variant subject is self-issued (ICU) or refused, 2 a different subject is refused,
    // 4 an unassigned code point is refused, 8 a byte-identical subject is self-issued
    selfIssuedNameTest() : int {
        result: int = 0;
        try {
            icu: bool = X509Name::isStringMatchingAvailable();
            pair: EdKeyPair! = EdKeyPair::ed25519();
            key: EdPrivateKey! = pair.privateKey();
            other: EdKeyPair! = EdKeyPair::ed25519();
            otherPub: EdPublicKey! = other.publicKey();
            root: X509Certificate! = caBuilder(String("Example CA")).selfSignEdDsa(key);

            variant: X509CertificateBuilder! = caBuilder(String("  EXAMPLE   ca "));
            variant.subjectPublicKey(otherPub);
            variantIssued: bool = false;
            try { variant.signEdDsa(root, key); variantIssued = true; } catch (e: CryptoInvalidInputException&) { variantIssued = false; }
            if (variantIssued == icu) result = result | 1;

            different: X509CertificateBuilder! = caBuilder(String("Other CA"));
            different.subjectPublicKey(otherPub);
            try { different.signEdDsa(root, key); } catch (e: CryptoInvalidInputException&) { result = result | 2; }

            unassigned: X509CertificateBuilder! = caBuilder(String("Example CA\u0378"));
            unassigned.subjectPublicKey(otherPub);
            try { unassigned.signEdDsa(root, key); } catch (e: CryptoInvalidInputException&) { result = result | 4; }

            identical: X509CertificateBuilder! = caBuilder(String("Example CA"));
            identical.subjectPublicKey(otherPub);
            identicalIssued: X509Certificate! = identical.signEdDsa(root, key);
            if (identicalIssued.subject().sameEncodingAs(root.subject())) result = result | 8;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 name round trip and string types, 2 multi-valued RDN sorted by encoding, 3-bit rejections,
    // 16 empty name, 32 raw string type, 64 general names with all entry types
    nameTest() : int {
        result: int = 0;
        try {
            built: X509Name! = name(String("example.org"));
            if (built.rdnCount() == 3u && built.toRfc4514() == String("CN=example.org,O=Example,C=FR") &&
                built.attributeTag(0u, 0u) == 19 && built.attributeTag(1u, 0u) == 12 &&
                built.attributeText(2u, 0u) == String("example.org")) result = result | 1;

            multi: X509NameBuilder;
            multi.add(String("2.5.4.5"), String("1234"));
            multi.addToCurrentRdn(String("2.5.4.3"), String("a"));
            multiName: X509Name! = multi.build();
            if (multiName.rdnCount() == 1u && multiName.attributeCount(0u) == 2u &&
                multiName.attributeOid(0u, 0u) == String("2.5.4.3") && multiName.attributeOid(0u, 1u) == String("2.5.4.5") &&
                multiName.attributeTag(0u, 1u) == 19) result = result | 2;

            refused: int = 0;
            bad: X509NameBuilder;
            try { bad.country(String("FRA")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { bad.commonName(String("")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { bad.addToCurrentRdn(String("2.5.4.3"), String("x")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { bad.add(String("2.5.4.5"), String("a@b")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { bad.add(String("2.5.04.3"), String("x")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { bad.addRaw(String("2.5.4.3"), 4, oneByte(65u)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            if (refused == 6) result = result | 4;

            empty: X509NameBuilder;
            emptyName: X509Name! = empty.build();
            if (emptyName.rdnCount() == 0u && emptyName.toRfc4514() == String("")) result = result | 16;

            raw: X509NameBuilder;
            bmp: unsigned byte[]! = new unsigned byte[2u];
            bmp[0u] = 0;
            bmp[1u] = 65;
            raw.addRaw(String("2.5.4.3"), 30, bmp);
            raw.addRawToCurrentRdn(String("2.5.4.10"), 12, oneByte(66u));
            rawName: X509Name! = raw.build();
            if (rawName.attributeTag(0u, 0u) == 30 || rawName.attributeTag(0u, 1u) == 30) result = result | 32;

            general: X509GeneralNamesBuilder;
            general.addDns(String("example.org"));
            general.addEmail(String("a@example.org"));
            general.addIp(String("192.0.2.1"));
            general.addIp(String("2001:db8::1"));
            general.addUri(String("http://example.org/x"));
            general.addRegisteredId(String("1.2.3.4"));
            sans: X509GeneralNames! = general.build();
            if (sans.size() == 6u && sans.type(0u) == X509GeneralNameType::DnsName && sans.text(0u) == String("example.org") &&
                sans.type(1u) == X509GeneralNameType::Rfc822Name && sans.text(2u) == String("192.0.2.1") &&
                sans.value(3u).size == 16u && sans.text(3u) == String("2001:db8::1") &&
                sans.type(4u) == X509GeneralNameType::Uri && sans.text(5u) == String("1.2.3.4")) result = result | 64;
            noNames: X509GeneralNamesBuilder;
            sanRefused: int = 0;
            try { noNames.build(); } catch (e: CryptoInvalidInputException&) { sanRefused = sanRefused + 1; }
            try { noNames.addIp(String("999.1.1.1")); } catch (e: CryptoInvalidInputException&) { sanRefused = sanRefused + 1; }
            try { noNames.addIpOctets(oneByte(1u)); } catch (e: CryptoInvalidInputException&) { sanRefused = sanRefused + 1; }
            try { noNames.addDns(String("")); } catch (e: CryptoInvalidInputException&) { sanRefused = sanRefused + 1; }
            if (sanRefused == 4) result = result | 128;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 missing subject/validity, 2 reversed validity, 4 CA without keyCertSign, 8 end entity with keyCertSign,
    // 16 empty subject needs a critical subjectAltName, 32 explicit subject key must match the signing key,
    // 64 issuer key must match, 128 issuer must be a CA, 256 pathLenConstraint 0 forbids CA subjects,
    // 512 subject key required when issuing, 1024 raw extensions refuse typed or duplicate OIDs and stay
    // opaque otherwise, 2048 invalid serials, 4096 empty subject with a critical subjectAltName is accepted
    policyTest() : int {
        result: int = 0;
        try {
            pair: EdKeyPair! = EdKeyPair::ed25519();
            key: EdPrivateKey! = pair.privateKey();
            other: EdKeyPair! = EdKeyPair::ed25519();
            otherKey: EdPrivateKey! = other.privateKey();
            otherPub: EdPublicKey! = other.publicKey();

            bare: X509CertificateBuilder! = new X509CertificateBuilder();
            count: int = 0;
            try { bare.selfSignEdDsa(key); } catch (e: CryptoInvalidInputException&) { count = count + 1; }
            subject: X509Name! = name(String("x"));
            bare.subject(subject);
            try { bare.selfSignEdDsa(key); } catch (e: CryptoInvalidInputException&) { count = count + 1; }
            if (count == 2) result = result | 1;

            reversed: X509CertificateBuilder! = new X509CertificateBuilder();
            try { reversed.validity(instant(2L), instant(1L)); } catch (e: CryptoInvalidInputException&) { result = result | 2; }

            noCertSign: X509CertificateBuilder! = caBuilder(String("ca"));
            noCertSign.keyUsage(usage(X509KeyUsageBit::DigitalSignature));
            try { noCertSign.selfSignEdDsa(key); } catch (e: CryptoInvalidInputException&) { result = result | 4; }

            endCertSign: X509CertificateBuilder! = leafBuilder(String("leaf"));
            endCertSign.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
            try { endCertSign.selfSignEdDsa(key); } catch (e: CryptoInvalidInputException&) { result = result | 8; }

            nameless: X509CertificateBuilder! = leafBuilder(String("leaf"));
            emptyBuilder: X509NameBuilder;
            emptyName: X509Name! = emptyBuilder.build();
            nameless.subject(emptyName);
            sanBuilder: X509GeneralNamesBuilder;
            sanBuilder.addDns(String("example.org"));
            sans: X509GeneralNames! = sanBuilder.build();
            nameless.subjectAltNames(sans, false);
            emptyRefused: bool = false;
            try { nameless.selfSignEdDsa(key); } catch (e: CryptoInvalidInputException&) { emptyRefused = true; }
            if (emptyRefused) result = result | 16;
            nameless.subjectAltNames(sans, true);
            accepted: X509Certificate! = nameless.selfSignEdDsa(key);
            if (accepted.subject().rdnCount() == 0u &&
                accepted.extensionIsCritical(accepted.indexOfExtension(String("2.5.29.17")))) result = result | 4096;

            mismatch: X509CertificateBuilder! = leafBuilder(String("leaf"));
            mismatch.subjectPublicKey(otherPub);
            try { mismatch.selfSignEdDsa(key); } catch (e: CryptoKeyMismatchException&) { result = result | 32; }

            ca: X509CertificateBuilder! = caBuilder(String("ca"));
            root: X509Certificate! = ca.selfSignEdDsa(key);
            wrongKey: X509CertificateBuilder! = leafBuilder(String("leaf"));
            wrongKey.subjectPublicKey(otherPub);
            try { wrongKey.signEdDsa(root, otherKey); } catch (e: CryptoKeyMismatchException&) { result = result | 64; }

            endBuilder: X509CertificateBuilder! = leafBuilder(String("end"));
            endBuilder.subjectPublicKey(otherPub);
            endEntity: X509Certificate! = endBuilder.selfSignEdDsa(otherKey);
            child: X509CertificateBuilder! = leafBuilder(String("child"));
            child.subjectPublicKey(otherPub);
            try { child.signEdDsa(endEntity, otherKey); } catch (e: CryptoInvalidInputException&) { result = result | 128; }

            subCa: X509CertificateBuilder! = caBuilder(String("sub"));
            subCa.subjectPublicKey(otherPub);
            try { subCa.signEdDsa(root, key); } catch (e: CryptoInvalidInputException&) { result = result | 256; }

            noKey: X509CertificateBuilder! = leafBuilder(String("leaf"));
            try { noKey.signEdDsa(root, key); } catch (e: CryptoInvalidInputException&) { result = result | 512; }

            extras: X509CertificateBuilder! = leafBuilder(String("leaf"));
            opaque: unsigned byte[]! = new unsigned byte[3u];
            opaque[0u] = 5;
            opaque[1u] = 0;
            opaque[2u] = 170;
            extras.addExtension(String("1.3.6.1.4.1.99999.1"), true, opaque);
            // A second, distinct OID is accepted: the duplicate scan runs on a non-empty list.
            extras.addExtension(String("1.3.6.1.4.1.99999.2"), false, opaque);
            ext: int = 0;
            try { extras.addExtension(String("1.3.6.1.4.1.99999.1"), false, opaque); } catch (e: CryptoInvalidInputException&) { ext = ext + 1; }
            try { extras.addExtension(String("2.5.29.19"), true, opaque); } catch (e: CryptoInvalidInputException&) { ext = ext + 1; }
            withExtension: X509Certificate! = extras.selfSignEdDsa(key);
            index: int = withExtension.indexOfExtension(String("1.3.6.1.4.1.99999.1"));
            if (ext == 2 && withExtension.indexOfExtension(String("1.3.6.1.4.1.99999.2")) >= 0 && index >= 0 && withExtension.extensionIsCritical((unsigned int) index) &&
                same(withExtension.extensionValue((unsigned int) index), opaque)) result = result | 1024;

            serials: int = 0;
            zero: X509CertificateBuilder! = leafBuilder(String("leaf"));
            zero.serial(oneByte(0u));
            try { zero.selfSignEdDsa(key); } catch (e: CryptoInvalidInputException&) { serials = serials + 1; }
            long21: X509CertificateBuilder! = leafBuilder(String("leaf"));
            big: unsigned byte[]! = new unsigned byte[21u];
            big[0u] = 1;
            long21.serial(big);
            try { long21.selfSignEdDsa(key); } catch (e: CryptoInvalidInputException&) { serials = serials + 1; }
            high: X509CertificateBuilder! = leafBuilder(String("leaf"));
            highSerial: unsigned byte[]! = new unsigned byte[1u];
            highSerial[0u] = 200;
            high.serial(highSerial);
            highCert: X509Certificate! = high.selfSignEdDsa(key);
            if (serials == 2 && highCert.serialNumber().size == 2u && !highCert.serialNumberIsNegative()) result = result | 2048;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
)K";

    return "    module __x509_builder_test__;\n    import k::crypto;\n" + source + body;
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

CertPtr interopCertificate(int which) {
    auto& h = harness();
    REQUIRE(h.jit);
    auto fn = h.jit->lookup_symbol<int(*)(int, unsigned int)>("interopByte");
    REQUIRE(fn);
    int size = fn(which, 0xFFFFFFFFu);
    REQUIRE(size > 0);
    Bytes der(static_cast<size_t>(size));
    for (int i = 0; i < size; ++i) {
        int value = fn(which, static_cast<unsigned int>(i));
        REQUIRE(value >= 0);
        der[static_cast<size_t>(i)] = static_cast<unsigned char>(value);
    }
    const unsigned char* p = der.data();
    CertPtr cert(d2i_X509(nullptr, &p, size));
    REQUIRE(cert != nullptr);
    REQUIRE(p == der.data() + der.size());
    return cert;
}

}  // namespace

TEST_CASE("X.509 builder signs with ECDSA, RSA-PSS and EdDSA and links issuer and subject",
          "[crypto][x509][builder]") {
    CHECK(run("signingTest") == 63);
}

TEST_CASE("X.509 builder signs with RSA PKCS#1 v1.5 SHA-2 and serial allocators",
          "[crypto][x509][builder][rsa-pkcs1]") {
    CHECK(run("pkcs1Test") == 255);
}

TEST_CASE("X.509 RSA PKCS#1 v1.5 certificates built by K verify and chain under OpenSSL",
          "[crypto][x509][builder][interop][rsa-pkcs1]") {
    CertPtr ca = interopCertificate(2);
    CertPtr leaf = interopCertificate(3);

    CertPtr again = interopCertificate(3);
    CHECK(X509_cmp(leaf.get(), again.get()) == 0);

    EVP_PKEY* caPublic = X509_get0_pubkey(ca.get());
    REQUIRE(caPublic != nullptr);
    CHECK(EVP_PKEY_is_a(caPublic, "RSA") == 1);
    CHECK(X509_get_signature_nid(ca.get()) == NID_sha256WithRSAEncryption);
    CHECK(X509_get_signature_nid(leaf.get()) == NID_sha384WithRSAEncryption);
    CHECK(X509_verify(ca.get(), caPublic) == 1);
    CHECK(X509_verify(leaf.get(), caPublic) == 1);
    CHECK(X509_check_issued(ca.get(), leaf.get()) == X509_V_OK);

    StorePtr store(X509_STORE_new());
    REQUIRE(X509_STORE_add_cert(store.get(), ca.get()) == 1);
    StoreCtxPtr ctx(X509_STORE_CTX_new());
    REQUIRE(X509_STORE_CTX_init(ctx.get(), store.get(), leaf.get(), nullptr) == 1);
    X509_STORE_CTX_set_purpose(ctx.get(), X509_PURPOSE_SSL_SERVER);
    X509_VERIFY_PARAM_set_time(X509_STORE_CTX_get0_param(ctx.get()), 1800000000);
    CHECK(X509_verify_cert(ctx.get()) == 1);
}

TEST_CASE("X.509 name and general-name builders encode and reject values strictly",
          "[crypto][x509][builder]") {
    CHECK(run("nameTest") == 255 - 8);
}

TEST_CASE("X.509 name comparison applies RFC 4518 rules and fails closed when undecided",
          "[crypto][x509][builder][x509-name]") {
    CHECK(run("nameCompareTest") == 2097151);
}

TEST_CASE("X.509 builder decides self-issued CAs by Name comparison and fails closed when undecided",
          "[crypto][x509][builder][x509-name]") {
    CHECK(run("selfIssuedNameTest") == 15);
}

TEST_CASE("X.509 builder enforces CA, key matching, serial and extension policy",
          "[crypto][x509][builder][rejection]") {
    CHECK(run("policyTest") == 8191);
}

TEST_CASE("X.509 certificates built by K verify and chain under OpenSSL",
          "[crypto][x509][builder][interop]") {
    CertPtr ca = interopCertificate(0);
    CertPtr leaf = interopCertificate(1);

    // Rebuilding is deterministic for explicit serials and Ed25519.
    CertPtr again = interopCertificate(1);
    CHECK(X509_cmp(leaf.get(), again.get()) == 0);

    EVP_PKEY* caPublic = X509_get0_pubkey(ca.get());
    REQUIRE(caPublic != nullptr);
    CHECK(X509_verify(ca.get(), caPublic) == 1);
    CHECK(X509_verify(leaf.get(), caPublic) == 1);
    CHECK(X509_check_issued(ca.get(), leaf.get()) == X509_V_OK);
    CHECK(X509_check_ca(ca.get()) == 1);
    CHECK(X509_check_ca(leaf.get()) == 0);
    CHECK(X509_get_version(leaf.get()) == 2);
    CHECK((X509_get_key_usage(leaf.get()) & KU_DIGITAL_SIGNATURE) != 0);
    CHECK((X509_get_key_usage(ca.get()) & KU_KEY_CERT_SIGN) != 0);
    CHECK((X509_get_extended_key_usage(leaf.get()) & XKU_SSL_SERVER) != 0);
    CHECK(X509_check_host(leaf.get(), "leaf.example.org", 0, 0, nullptr) == 1);
    CHECK(X509_check_ip_asc(leaf.get(), "192.0.2.7", 0) == 1);
    CHECK(X509_check_ip_asc(leaf.get(), "192.0.2.8", 0) != 1);

    StorePtr store(X509_STORE_new());
    REQUIRE(X509_STORE_add_cert(store.get(), ca.get()) == 1);
    StoreCtxPtr ctx(X509_STORE_CTX_new());
    REQUIRE(X509_STORE_CTX_init(ctx.get(), store.get(), leaf.get(), nullptr) == 1);
    X509_STORE_CTX_set_purpose(ctx.get(), X509_PURPOSE_SSL_SERVER);
    X509_VERIFY_PARAM* param = X509_STORE_CTX_get0_param(ctx.get());
    X509_VERIFY_PARAM_set_time(param, 1800000000);
    CHECK(X509_verify_cert(ctx.get()) == 1);
}
