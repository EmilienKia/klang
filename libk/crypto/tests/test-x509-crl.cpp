/*
 * K Language crypto X.509 direct complete CRL integration tests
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
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <ctime>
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
using CertPtr = std::unique_ptr<X509, Deleter<X509, X509_free>>;
using CrlPtr = std::unique_ptr<X509_CRL, Deleter<X509_CRL, X509_CRL_free>>;

constexpr long kThisUpdate = 1700000000L;
constexpr long kNextUpdate = 1800000000L;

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

template <typename T, int (*I2D)(const T*, unsigned char**)>
Bytes encode(const T* object) {
    unsigned char* out = nullptr;
    int n = I2D(object, &out);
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

X509_NAME* caName() {
    X509_NAME* name = X509_NAME_new();
    REQUIRE(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_UTF8,
                reinterpret_cast<const unsigned char*>("CRL Test CA"), -1, -1, 0) == 1);
    return name;
}

// CA certificate built by OpenSSL: cA, optional keyUsage and a subjectKeyIdentifier.
CertPtr opensslCa(EVP_PKEY* key, bool crlSign, bool isCa = true, const char* ski = "hash") {
    CertPtr cert(X509_new());
    REQUIRE(X509_set_version(cert.get(), 2) == 1);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1);
    X509_gmtime_adj(X509_getm_notBefore(cert.get()), 0);
    X509_gmtime_adj(X509_getm_notAfter(cert.get()), 3600L * 24 * 365 * 30);
    X509_NAME* name = caName();
    REQUIRE(X509_set_subject_name(cert.get(), name) == 1);
    REQUIRE(X509_set_issuer_name(cert.get(), name) == 1);
    X509_NAME_free(name);
    REQUIRE(X509_set_pubkey(cert.get(), key) == 1);

    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, cert.get(), cert.get(), nullptr, nullptr, 0);
    auto add = [&](int nid, const char* value) {
        X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value);
        REQUIRE(ext != nullptr);
        REQUIRE(X509_add_ext(cert.get(), ext, -1) == 1);
        X509_EXTENSION_free(ext);
    };
    add(NID_basic_constraints, isCa ? "critical,CA:TRUE" : "critical,CA:FALSE");
    add(NID_key_usage, crlSign ? "critical,cRLSign,keyCertSign" : "critical,keyCertSign");
    add(NID_subject_key_identifier, ski);
    REQUIRE(X509_sign(cert.get(), key, nullptr) > 0);
    return cert;
}

enum class Variant { Plain, Delta, IssuingDistributionPoint, CriticalUnknown, Indirect, RemoveFromCrl, WrongAki };

void addEntry(X509_CRL* crl, long serial, long time, int reason, Variant variant) {
    X509_REVOKED* revoked = X509_REVOKED_new();
    ASN1_INTEGER* sn = ASN1_INTEGER_new();
    ASN1_INTEGER_set(sn, serial);
    X509_REVOKED_set_serialNumber(revoked, sn);
    ASN1_INTEGER_free(sn);
    ASN1_TIME* when = ASN1_TIME_set(nullptr, time);
    X509_REVOKED_set_revocationDate(revoked, when);
    ASN1_TIME_free(when);
    if (variant == Variant::RemoveFromCrl) reason = 8;
    if (reason >= 0) {
        ASN1_ENUMERATED* code = ASN1_ENUMERATED_new();
        ASN1_ENUMERATED_set(code, reason);
        REQUIRE(X509_REVOKED_add1_ext_i2d(revoked, NID_crl_reason, code, 0, 0) == 1);
        ASN1_ENUMERATED_free(code);
    }
    if (variant == Variant::Indirect) {
        GENERAL_NAMES* names = GENERAL_NAMES_new();
        GENERAL_NAME* gn = GENERAL_NAME_new();
        GENERAL_NAME_set0_value(gn, GEN_DNS, [] {
            ASN1_IA5STRING* s = ASN1_IA5STRING_new();
            ASN1_STRING_set(s, "other.example", -1);
            return s;
        }());
        sk_GENERAL_NAME_push(names, gn);
        REQUIRE(X509_REVOKED_add1_ext_i2d(revoked, NID_certificate_issuer, names, 1, 0) == 1);
        GENERAL_NAMES_free(names);
    }
    REQUIRE(X509_CRL_add0_revoked(crl, revoked) == 1);
}

// CRL built and signed by OpenSSL listing serials 5 (keyCompromise) and 6 (no reason).
X509_NAME* commonNameOnly(const std::string& commonName) {
    X509_NAME* name = X509_NAME_new();
    REQUIRE(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_UTF8,
                reinterpret_cast<const unsigned char*>(commonName.c_str()), -1, -1, 0) == 1);
    return name;
}

// A non-empty issuerCommonName replaces the CRL issuer Name by a differently encoded one.
Bytes opensslCrl(X509* ca, EVP_PKEY* key, Variant variant, long next = kNextUpdate,
                 const std::string& issuerCommonName = "") {
    CrlPtr crl(X509_CRL_new());
    REQUIRE(X509_CRL_set_version(crl.get(), 1) == 1);
    if (issuerCommonName.empty()) {
        REQUIRE(X509_CRL_set_issuer_name(crl.get(), X509_get_subject_name(ca)) == 1);
    } else {
        X509_NAME* name = commonNameOnly(issuerCommonName);
        REQUIRE(X509_CRL_set_issuer_name(crl.get(), name) == 1);
        X509_NAME_free(name);
    }
    ASN1_TIME* last = ASN1_TIME_set(nullptr, kThisUpdate);
    REQUIRE(X509_CRL_set1_lastUpdate(crl.get(), last) == 1);
    ASN1_TIME_free(last);
    ASN1_TIME* after = ASN1_TIME_set(nullptr, next);
    REQUIRE(X509_CRL_set1_nextUpdate(crl.get(), after) == 1);
    ASN1_TIME_free(after);

    addEntry(crl.get(), 5, kThisUpdate + 100, 1, variant);
    addEntry(crl.get(), 6, kThisUpdate + 200, -1, Variant::Plain);

    ASN1_INTEGER* number = ASN1_INTEGER_new();
    ASN1_INTEGER_set(number, 7);
    REQUIRE(X509_CRL_add1_ext_i2d(crl.get(), NID_crl_number, number, 0, 0) == 1);
    if (variant == Variant::Delta) {
        ASN1_INTEGER_set(number, 6);
        REQUIRE(X509_CRL_add1_ext_i2d(crl.get(), NID_delta_crl, number, 1, 0) == 1);
    }
    ASN1_INTEGER_free(number);
    if (variant == Variant::IssuingDistributionPoint) {
        ISSUING_DIST_POINT* idp = ISSUING_DIST_POINT_new();
        idp->onlyuser = 0xFF;
        REQUIRE(X509_CRL_add1_ext_i2d(crl.get(), NID_issuing_distribution_point, idp, 1, 0) == 1);
        ISSUING_DIST_POINT_free(idp);
    }
    if (variant == Variant::WrongAki) {
        AUTHORITY_KEYID* aki = AUTHORITY_KEYID_new();
        aki->keyid = ASN1_OCTET_STRING_new();
        const unsigned char id[4] = {0xAA, 0xBB, 0xCC, 0xDD};
        ASN1_OCTET_STRING_set(aki->keyid, id, 4);
        REQUIRE(X509_CRL_add1_ext_i2d(crl.get(), NID_authority_key_identifier, aki, 0, 0) == 1);
        AUTHORITY_KEYID_free(aki);
    }
    if (variant == Variant::CriticalUnknown) {
        ASN1_OBJECT* oid = OBJ_txt2obj("1.3.6.1.4.1.99999.9", 1);
        ASN1_OCTET_STRING* value = ASN1_OCTET_STRING_new();
        const unsigned char nul[2] = {0x05, 0x00};
        ASN1_OCTET_STRING_set(value, nul, 2);
        X509_EXTENSION* ext = X509_EXTENSION_create_by_OBJ(nullptr, oid, 1, value);
        REQUIRE(X509_CRL_add_ext(crl.get(), ext, -1) == 1);
        X509_EXTENSION_free(ext);
        ASN1_OCTET_STRING_free(value);
        ASN1_OBJECT_free(oid);
    }
    REQUIRE(X509_CRL_sign(crl.get(), key, nullptr) > 0);
    return encode<X509_CRL, i2d_X509_CRL>(crl.get());
}

// Certificate with serial 5 whose issuer Name is the given Name; only its issuer field is used.
Bytes opensslLeafWithIssuer(EVP_PKEY* key, const std::string& issuerCommonName) {
    CertPtr cert(X509_new());
    REQUIRE(X509_set_version(cert.get(), 2) == 1);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 5);
    X509_gmtime_adj(X509_getm_notBefore(cert.get()), 0);
    X509_gmtime_adj(X509_getm_notAfter(cert.get()), 3600L * 24 * 365);
    X509_NAME* subject = commonNameOnly("leaf");
    X509_NAME* issuer = commonNameOnly(issuerCommonName);
    REQUIRE(X509_set_subject_name(cert.get(), subject) == 1);
    REQUIRE(X509_set_issuer_name(cert.get(), issuer) == 1);
    X509_NAME_free(subject);
    X509_NAME_free(issuer);
    REQUIRE(X509_set_pubkey(cert.get(), key) == 1);
    REQUIRE(X509_sign(cert.get(), key, nullptr) > 0);
    return encode<X509, i2d_X509>(cert.get());
}

struct Fixtures {
    KeyPtr caKey = generateEd25519();
    KeyPtr otherKey = generateEd25519();
    KeyPtr leafKey = generateEd25519();
    KeyPtr rsaKey = generateRsa();
    CertPtr ca = opensslCa(caKey.get(), true);
    CertPtr rsaCa = opensslCa(rsaKey.get(), true);
    CertPtr noCrlSignCa = opensslCa(caKey.get(), false);
    CertPtr notCa = opensslCa(caKey.get(), true, false);
    CertPtr altSkiCa = opensslCa(caKey.get(), true, true, "00:01:02:03:04:05:06:07:08:09:0A:0B:0C:0D:0E:0F:10:11:12:13");
};

std::string testSource(const Fixtures& f) {
    std::string source;
    source += kBytes("caKeyDer", privateDer(f.caKey.get()));
    source += kBytes("otherKeyDer", privateDer(f.otherKey.get()));
    source += kBytes("leafKeyDer", privateDer(f.leafKey.get()));
    source += kBytes("rsaKeyDer", privateDer(f.rsaKey.get()));
    source += kBytes("rsaCaCertDer", encode<X509, i2d_X509>(f.rsaCa.get()));
    source += kBytes("caCertDer", encode<X509, i2d_X509>(f.ca.get()));
    source += kBytes("noCrlSignCertDer", encode<X509, i2d_X509>(f.noCrlSignCa.get()));
    source += kBytes("notCaCertDer", encode<X509, i2d_X509>(f.notCa.get()));
    source += kBytes("altSkiCertDer", encode<X509, i2d_X509>(f.altSkiCa.get()));
    source += kBytes("osslWrongAki", opensslCrl(f.ca.get(), f.caKey.get(), Variant::WrongAki));
    source += kBytes("osslCrl", opensslCrl(f.ca.get(), f.caKey.get(), Variant::Plain));
    source += kBytes("osslDelta", opensslCrl(f.ca.get(), f.caKey.get(), Variant::Delta));
    source += kBytes("osslIdp", opensslCrl(f.ca.get(), f.caKey.get(), Variant::IssuingDistributionPoint));
    source += kBytes("osslCritical", opensslCrl(f.ca.get(), f.caKey.get(), Variant::CriticalUnknown));
    source += kBytes("osslIndirect", opensslCrl(f.ca.get(), f.caKey.get(), Variant::Indirect));
    source += kBytes("osslRemove", opensslCrl(f.ca.get(), f.caKey.get(), Variant::RemoveFromCrl));
    source += kBytes("osslWrongKey", opensslCrl(f.ca.get(), f.otherKey.get(), Variant::Plain));
    // Issuer Names differing from "CRL Test CA" by case and spacing, by value, or by an unassigned
    // code point (U+0378). Only the first is semantically equal.
    source += kBytes("osslCaseNameCrl", opensslCrl(f.ca.get(), f.caKey.get(), Variant::Plain, kNextUpdate, "  crl   TEST ca "));
    source += kBytes("osslOtherNameCrl", opensslCrl(f.ca.get(), f.caKey.get(), Variant::Plain, kNextUpdate, "Another CA"));
    source += kBytes("osslUnassignedNameCrl",
                     opensslCrl(f.ca.get(), f.caKey.get(), Variant::Plain, kNextUpdate, "CRL Test CA\xCD\xB8"));
    source += kBytes("caseNameLeafDer", opensslLeafWithIssuer(f.leafKey.get(), "  crl   TEST ca "));
    source += kBytes("otherNameLeafDer", opensslLeafWithIssuer(f.leafKey.get(), "Another CA"));
    source += kBytes("osslExpired", opensslCrl(f.ca.get(), f.caKey.get(), Variant::Plain, kThisUpdate + 1000));

    static const char* body = R"K(
    same(a: const unsigned byte[], b: const unsigned byte[]) : bool {
        if (a.size != b.size) return false;
        i: unsigned int = 0u;
        while (i < a.size) { if (a[i] != b[i]) return false; i = i + 1u; }
        return true;
    }
    serialOf(v: unsigned int) : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[1u];
        out[0u] = (unsigned byte) v;
        return out;
    }
    name(commonName: const String&) : X509Name! throws(CryptoException) {
        builder: X509NameBuilder;
        builder.commonName(commonName);
        return builder.build();
    }
    at(seconds: long) : k::time::Instant {
        return k::time::Instant::fromPosixTimestamp(k::time::PosixTimestamp::ofSeconds(seconds));
    }
    // The instant of a POSIX second shifted by a number of nanoseconds on the continuous timeline.
    shifted(seconds: long, nanos: int) : k::time::Instant {
        base: k::time::Instant = at(seconds);
        if (nanos < 0) return k::time::Instant(base.epochSeconds() - 1L, 1000000000 + nanos);
        return k::time::Instant(base.epochSeconds(), nanos);
    }
    caCert() : X509Certificate! throws(CryptoException) { return X509Certificate::load(caCertDer()); }

    // Leaf certificate issued by the OpenSSL CA with an explicit serial.
    leaf(serial: unsigned int) : X509Certificate! throws(CryptoException) {
        caKey: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
        leafKey: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(leafKeyDer(), KeyLoadOptions::detect());
        pair: EdKeyPair! = EdKeyPair::ed25519();
        builder: X509CertificateBuilder! = new X509CertificateBuilder();
        subject: X509Name! = name(String("leaf"));
        builder.subject(subject);
        builder.serial(serialOf(serial));
        builder.validity(at(1700000000L), at(1900000000L));
        builder.subjectPublicKey(pair.publicKey());
        issuer: X509Certificate! = caCert();
        return builder.signEdDsa(issuer, caKey);
    }
    builtCrl() : X509Crl! throws(CryptoException) {
        caKey: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
        issuer: X509Certificate! = caCert();
        b: X509CrlBuilder;
        b.updates(at(1700000000L), at(1800000000L));
        b.crlNumber(serialOf(9u));
        b.revoke(serialOf(5u), at(1700000100L), X509CrlReason::KeyCompromise);
        b.revoke(serialOf(6u), at(1700000200L));
        return b.signEdDsa(issuer, caKey);
    }
    rsaKey() : RsaPrivateKey! throws(CryptoException) {
        none: EncryptionInputs! = new EncryptionInputs();
        nocb: NoEncryptionInputCallback! = new NoEncryptionInputCallback();
        return AsymmetricKeySerialization::loadRsaPrivate(rsaKeyDer(), KeyLoadOptions::detect(), none, nocb);
    }
    rsaCrl(key: const RsaPrivateKey&, digest: const String&) : X509Crl! throws(CryptoException) {
        issuer: X509Certificate! = X509Certificate::load(rsaCaCertDer());
        b: X509CrlBuilder;
        b.updates(at(1700000000L), at(1800000000L));
        b.crlNumber(serialOf(9u));
        b.revoke(serialOf(5u), at(1700000100L), X509CrlReason::KeyCompromise);
        b.revoke(serialOf(6u), at(1700000200L));
        return b.signRsaPkcs1(issuer, key, digest);
    }
    rsaInteropByte(index: unsigned int) : int {
        try {
            der: unsigned byte[]! = rsaCrl(rsaKey(), String("SHA-384")).der();
            if (index == 4294967295u) return (int) der.size;
            if (index >= der.size) return -2;
            return (int) der[index];
        } catch (e: CryptoException&) {
            return -1;
        }
    }

    // 1 SHA-224/256/384/512 OIDs, matching TBS/outer algorithms and verified signatures,
    // 2 a PKCS#1 v1.5 signature is not a PSS signature, 4 SHA-1 and unknown digests refused,
    // 8 a mismatching key and a non-RSA issuer are refused, 16 verified lookup and deterministic output
    rsaPkcs1Test() : int {
        result: int = 0;
        try {
            key: RsaPrivateKey! = rsaKey();
            issuer: X509Certificate! = X509Certificate::load(rsaCaCertDer());
            pub: RsaPublicKey! = AsymmetricKeySerialization::loadRsaPublic(
                AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der()), KeyLoadOptions::detect());
            c224: X509Crl! = rsaCrl(key, String("SHA-224"));
            c256: X509Crl! = rsaCrl(key, String("SHA-256"));
            c384: X509Crl! = rsaCrl(key, String("SHA-384"));
            c512: X509Crl! = rsaCrl(key, String("SHA-512"));
            if (c224.signatureAlgorithmOid() == String("1.2.840.113549.1.1.14") &&
                c256.signatureAlgorithmOid() == String("1.2.840.113549.1.1.11") &&
                c384.signatureAlgorithmOid() == String("1.2.840.113549.1.1.12") &&
                c512.signatureAlgorithmOid() == String("1.2.840.113549.1.1.13") &&
                c256.signatureAlgorithmsMatch() && c512.signatureAlgorithmsMatch() &&
                c224.verifySignature(issuer) && c256.verifySignature(issuer) &&
                c384.verifySignature(issuer) && c512.verifySignature(issuer) &&
                c256.signature().size == 256u &&
                RsaPkcs1::verify(pub, String("SHA-256"), c256.tbsDer(), c256.signature())) result = result | 1;
            if (!RsaPss::verify(pub, String("SHA-256"), c256.tbsDer(), c256.signature())) result = result | 2;

            refused: int = 0;
            b: X509CrlBuilder;
            b.updates(at(1700000000L), at(1800000000L));
            b.crlNumber(serialOf(1u));
            try { b.signRsaPkcs1(issuer, key, String("SHA-1")); } catch (e: CryptoUnsupportedException&) { refused = refused + 1; }
            try { b.signRsaPkcs1(issuer, key, String("MD5")); } catch (e: CryptoUnsupportedException&) { refused = refused + 1; }
            if (refused == 2) result = result | 4;

            mismatch: int = 0;
            other: RsaKeyPair! = RsaKeyPair::generate(2048u);
            try { b.signRsaPkcs1(issuer, other.privateKey(), String("SHA-256")); } catch (e: CryptoKeyMismatchException&) { mismatch = mismatch + 1; }
            edIssuer: X509Certificate! = caCert();
            try { b.signRsaPkcs1(edIssuer, key, String("SHA-256")); } catch (e: CryptoKeyMismatchException&) { mismatch = mismatch + 1; }
            if (mismatch == 2) result = result | 8;

            verified: X509VerifiedCrl! = X509VerifiedCrl::verify(c256, issuer, at(1750000000L));
            again: X509Crl! = rsaCrl(key, String("SHA-256"));
            if (verified.crl().entryCount() == 2u && same(again.der(), c256.der())) result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    interopByte(index: unsigned int) : int {
        try {
            der: unsigned byte[]! = builtCrl().der();
            if (index == 4294967295u) return (int) der.size;
            if (index >= der.size) return -2;
            return (int) der[index];
        } catch (e: CryptoException&) {
            return -1;
        }
    }
    refuses(der: const unsigned byte[], when: k::time::Instant) : bool {
        try {
            crl: X509Crl! = X509Crl::load(der);
            issuer: X509Certificate! = caCert();
            verified: X509VerifiedCrl! = X509VerifiedCrl::verify(crl, issuer, when);
            return false;
        } catch (e: CryptoException&) {
            return true;
        }
    }
    unsupported(der: const unsigned byte[]) : bool {
        try {
            crl: X509Crl! = X509Crl::load(der);
            if (crl.isDirectComplete()) return false;
            issuer: X509Certificate! = caCert();
            verified: X509VerifiedCrl! = X509VerifiedCrl::verify(crl, issuer, at(1750000000L));
            return false;
        } catch (e: CryptoUnsupportedException&) {
            return true;
        } catch (e: CryptoException&) {
            return false;
        }
    }

    // Freshness boundaries and authorityKeyIdentifier applicability.
    // 1 verify accepts exactly thisUpdate and nextUpdate and refuses one second outside with CryptoStateException,
    // 2 lookup accepts both boundaries and refuses one second outside with CryptoStateException,
    // 4 a CRL authorityKeyIdentifier differing from the issuer key identifier is refused with CryptoKeyMismatchException,
    // 8 a certificate issued under another key identifier of the same issuer name is refused at lookup with
    // CryptoKeyMismatchException, 16 a certificate from another issuer name is refused with CryptoInvalidInputException
    boundaryTest() : int {
        result: int = 0;
        try {
            issuer: X509Certificate! = caCert();
            crl: X509Crl! = X509Crl::load(osslCrl());
            states: int = 0;
            X509VerifiedCrl::verify(crl, issuer, at(1700000000L));
            X509VerifiedCrl::verify(crl, issuer, at(1800000000L));
            try { X509VerifiedCrl::verify(crl, issuer, at(1699999999L)); } catch (e: CryptoStateException&) { states = states + 1; }
            try { X509VerifiedCrl::verify(crl, issuer, at(1800000001L)); } catch (e: CryptoStateException&) { states = states + 1; }
            if (states == 2) result = result | 1;

            verified: X509VerifiedCrl! = X509VerifiedCrl::verify(crl, issuer, at(1750000000L));
            subject: X509Certificate! = leaf(5u);
            lookups: int = 0;
            if (verified.lookup(subject, at(1700000000L)).isRevoked()) lookups = lookups + 1;
            if (verified.lookup(subject, at(1800000000L)).isRevoked()) lookups = lookups + 1;
            try { verified.lookup(subject, at(1699999999L)); } catch (e: CryptoStateException&) { lookups = lookups + 1; }
            try { verified.lookup(subject, at(1800000001L)); } catch (e: CryptoStateException&) { lookups = lookups + 1; }
            if (lookups == 4) result = result | 2;

            wrongAki: X509Crl! = X509Crl::load(osslWrongAki());
            try { X509VerifiedCrl::verify(wrongAki, issuer, at(1750000000L)); } catch (e: CryptoKeyMismatchException&) { result = result | 4; }

            caKey: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
            altIssuer: X509Certificate! = X509Certificate::load(altSkiCertDer());
            pair: EdKeyPair! = EdKeyPair::ed25519();
            builder: X509CertificateBuilder! = new X509CertificateBuilder();
            leafName: X509Name! = name(String("leaf"));
            builder.subject(leafName);
            builder.serial(serialOf(5u));
            builder.validity(at(1700000000L), at(1900000000L));
            builder.subjectPublicKey(pair.publicKey());
            foreign: X509Certificate! = builder.signEdDsa(altIssuer, caKey);
            try { verified.lookup(foreign, at(1750000000L)); } catch (e: CryptoKeyMismatchException&) { result = result | 8; }

            otherBuilder: X509CertificateBuilder! = new X509CertificateBuilder();
            otherSubject: X509Name! = name(String("other leaf"));
            otherBuilder.subject(otherSubject);
            otherBuilder.serial(serialOf(5u));
            otherBuilder.validity(at(1700000000L), at(1900000000L));
            otherBuilder.subjectPublicKey(pair.publicKey());
            otherRoot: X509CertificateBuilder! = new X509CertificateBuilder();
            rootName: X509Name! = name(String("Another CA"));
            otherRoot.subject(rootName);
            otherRoot.validity(at(1700000000L), at(1900000000L));
            otherRoot.certificateAuthority();
            otherRoot.keyUsage(X509KeyUsage::none().with(X509KeyUsageBit::KeyCertSign));
            otherCa: X509Certificate! = otherRoot.selfSignEdDsa(caKey);
            stranger: X509Certificate! = otherBuilder.signEdDsa(otherCa, caKey);
            try { verified.lookup(stranger, at(1750000000L)); } catch (e: CryptoInvalidInputException&) { result = result | 16; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Outcome of verifying a DER CRL: 0 accepted, 1 CryptoInvalidInputException,
    // 2 CryptoUnsupportedException, 3 anything else.
    verifyOutcome(der: const unsigned byte[]) : int {
        try {
            X509VerifiedCrl::verify(X509Crl::load(der), caCert(), at(1750000000L));
            return 0;
        } catch (e: CryptoInvalidInputException&) {
            return 1;
        } catch (e: CryptoUnsupportedException&) {
            return 2;
        } catch (e: CryptoException&) {
            return 3;
        }
    }
    lookupOutcome(verified: const X509VerifiedCrl&, der: const unsigned byte[]) : int {
        try {
            return verified.lookup(X509Certificate::load(der), at(1750000000L)).isRevoked() ? 0 : 4;
        } catch (e: CryptoInvalidInputException&) {
            return 1;
        } catch (e: CryptoUnsupportedException&) {
            return 2;
        } catch (e: CryptoException&) {
            return 3;
        }
    }

    // CRL issuer and certificate issuer linkage use X509Name::compare. Without ICU every
    // non-identical value is undecided and fails closed with CryptoUnsupportedException.
    // 1 a case/space-variant CRL issuer verifies (ICU) or is Unsupported, 2 a different CRL issuer is
    // InvalidInput (ICU) or Unsupported, 4 an unassigned code point is Unsupported,
    // 8 lookup with a case/space-variant certificate issuer finds the revoked serial (ICU) or is Unsupported,
    // 16 lookup with a different certificate issuer is InvalidInput (ICU) or Unsupported,
    // 32 a byte-identical issuer still verifies and looks up
    nameLinkageTest() : int {
        result: int = 0;
        try {
            icu: bool = X509Name::isStringMatchingAvailable();
            if (verifyOutcome(osslCaseNameCrl()) == (icu ? 0 : 2)) result = result | 1;
            if (verifyOutcome(osslOtherNameCrl()) == (icu ? 1 : 2)) result = result | 2;
            if (verifyOutcome(osslUnassignedNameCrl()) == 2) result = result | 4;
            verified: X509VerifiedCrl! = X509VerifiedCrl::verify(X509Crl::load(osslCrl()), caCert(), at(1750000000L));
            if (lookupOutcome(verified, caseNameLeafDer()) == (icu ? 0 : 2)) result = result | 8;
            if (lookupOutcome(verified, otherNameLeafDer()) == (icu ? 1 : 2)) result = result | 16;
            if (verifyOutcome(osslCrl()) == 0 && verified.lookup(leaf(5u), at(1750000000L)).isRevoked()) result = result | 32;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Exact nanosecond comparison on the k::time timeline and POSIX/continuous (leap-second offset) conversion.
    // 1 verify accepts exactly thisUpdate and nextUpdate and refuses one nanosecond outside,
    // 2 lookup does the same, 4 CRL dates are POSIX seconds converted to instants (not raw epoch seconds),
    // 8 the builder refuses sub-second instants, 16 the builder refuses an inserted leap second,
    // 32 built dates round-trip, 64 entry dates equal the encoded POSIX seconds
    instantTest() : int {
        result: int = 0;
        try {
            issuer: X509Certificate! = caCert();
            crl: X509Crl! = X509Crl::load(osslCrl());
            exact: int = 0;
            X509VerifiedCrl::verify(crl, issuer, shifted(1700000000L, 0));
            X509VerifiedCrl::verify(crl, issuer, shifted(1800000000L, 0));
            try { X509VerifiedCrl::verify(crl, issuer, shifted(1700000000L, -1)); } catch (e: CryptoStateException&) { exact = exact + 1; }
            try { X509VerifiedCrl::verify(crl, issuer, shifted(1800000000L, 1)); } catch (e: CryptoStateException&) { exact = exact + 1; }
            if (exact == 2) result = result | 1;

            verified: X509VerifiedCrl! = X509VerifiedCrl::verify(crl, issuer, at(1750000000L));
            subject: X509Certificate! = leaf(5u);
            lookups: int = 0;
            if (verified.lookup(subject, shifted(1700000000L, 0)).isRevoked()) lookups = lookups + 1;
            if (verified.lookup(subject, shifted(1800000000L, 0)).isRevoked()) lookups = lookups + 1;
            try { verified.lookup(subject, shifted(1700000000L, -1)); } catch (e: CryptoStateException&) { lookups = lookups + 1; }
            try { verified.lookup(subject, shifted(1800000000L, 1)); } catch (e: CryptoStateException&) { lookups = lookups + 1; }
            if (lookups == 4) result = result | 2;

            raw: k::time::Instant = k::time::Instant::ofEpochSecond(1700000000L);
            if (crl.thisUpdate() == at(1700000000L) && crl.thisUpdate() != raw &&
                crl.thisUpdate().epochSeconds() != 1700000000L && crl.nextUpdate() == at(1800000000L)) result = result | 4;

            refused: int = 0;
            b: X509CrlBuilder;
            try { b.updates(shifted(1700000000L, 1), at(1800000000L)); } catch (e: CryptoException&) { refused = refused + 1; }
            try { b.updates(at(1700000000L), shifted(1800000000L, 500000000)); } catch (e: CryptoException&) { refused = refused + 1; }
            try { b.revoke(serialOf(5u), shifted(1700000100L, 1)); } catch (e: CryptoException&) { refused = refused + 1; }
            if (refused == 3) result = result | 8;

            leap: k::time::Instant = k::time::Instant(at(1483228799L).epochSeconds() + 1L, 0);
            leapRefused: int = 0;
            try { b.updates(leap, at(1800000000L)); } catch (e: CryptoException&) { leapRefused = leapRefused + 1; }
            try { b.revoke(serialOf(5u), leap); } catch (e: CryptoException&) { leapRefused = leapRefused + 1; }
            if (leapRefused == 2) result = result | 16;

            built: X509Crl! = builtCrl();
            if (built.thisUpdate() == at(1700000000L) && built.nextUpdate() == at(1800000000L)) result = result | 32;
            if (built.entryRevocationTime(0u) == at(1700000100L) && built.entryRevocationTime(1u) == at(1700000200L)) result = result | 64;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    preEpochCrl() : X509Crl! throws(CryptoException) {
        caKey: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
        issuer: X509Certificate! = caCert();
        b: X509CrlBuilder;
        b.updates(at(-631152000L), at(-1L));
        b.crlNumber(serialOf(3u));
        b.revoke(serialOf(5u), at(-1262304000L), X509CrlReason::Superseded);
        b.revoke(serialOf(6u), at(-62135596800L));
        return b.signEdDsa(issuer, caKey);
    }
    preEpochByte(index: unsigned int) : int {
        try {
            der: unsigned byte[]! = preEpochCrl().der();
            if (index == 4294967295u) return (int) der.size;
            if (index >= der.size) return -2;
            return (int) der[index];
        } catch (e: CryptoException&) {
            return -1;
        }
    }
    // 1 pre-1970 builder dates (1950, 1930, year 1) round-trip and are fresh at an instant before 1970,
    // 2 years outside 1 to 9999 and unordered updates are refused
    preEpochTest() : int {
        result: int = 0;
        try {
            issuer: X509Certificate! = caCert();
            crl: X509Crl! = preEpochCrl();
            reloaded: X509Crl! = X509Crl::load(crl.der());
            verified: X509VerifiedCrl! = X509VerifiedCrl::verify(reloaded, issuer, at(-315576000L));
            if (reloaded.thisUpdate() == at(-631152000L) && reloaded.nextUpdate() == at(-1L) &&
                reloaded.entryRevocationTime(0u) == at(-1262304000L) &&
                reloaded.entryRevocationTime(1u) == at(-62135596800L) &&
                reloaded.entryReason(0u) == X509CrlReason::Superseded) result = result | 1;
            refused: int = 0;
            b: X509CrlBuilder;
            try { b.updates(at(-62135596801L), at(0L)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { b.revoke(serialOf(5u), at(253402300800L)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { b.updates(at(-5L), at(-5L)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            if (refused == 3) result = result | 2;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // The verified CRL keeps the policy its source CRL was loaded with, for crl() and lookup.
    policyTest() : int {
        result: int = 0;
        try {
            issuer: X509Certificate! = caCert();
            policy: CryptoLoadPolicy = CryptoLoadPolicy::defaults().withMaxInput(2097152uL).withMaxDepth(20uL);
            crl: X509Crl! = X509Crl::load(osslCrl(), CryptoEncoding::Der, policy);
            if (crl.loadPolicy().maxInput() == 2097152uL && crl.loadPolicy().maxDepth() == 20uL) result = result | 1;
            verified: X509VerifiedCrl! = X509VerifiedCrl::verify(crl, issuer, at(1750000000L));
            if (verified.loadPolicy().maxInput() == 2097152uL && verified.loadPolicy().maxDepth() == 20uL) result = result | 2;
            copy: X509Crl! = verified.crl();
            if (copy.loadPolicy().maxInput() == 2097152uL && copy.sameEncodingAs(crl)) result = result | 4;
            if (verified.lookup(leaf(5u), at(1750000000L)).isRevoked()) result = result | 8;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 revocationTime of a revoked entry works, 2 it throws CryptoInvalidInputException for an unlisted serial
    unlistedTimeTest() : int {
        result: int = 0;
        try {
            verified: X509VerifiedCrl! = X509VerifiedCrl::verify(X509Crl::load(osslCrl()), caCert(), at(1750000000L));
            if (verified.lookup(leaf(5u), at(1750000000L)).revocationTime() == at(1700000100L)) result = result | 1;
            refused: bool = false;
            try { verified.lookup(leaf(7u), at(1750000000L)).revocationTime(); } catch (e: CryptoInvalidInputException&) { refused = true; }
            if (refused) result = result | 2;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
    // 1 OpenSSL CRL loads and verifies, fields and lookup; 2 K-built CRL round trip (DER, PEM) and lookup;
    // 4 not-listed serial, 8 tampered signature and wrong key refused, 16 freshness (past, future, stale) refused,
    // 32 delta/IDP/critical-unknown/indirect/removeFromCRL fail closed, 64 issuer without cA or cRLSign refused,
    // 128 builder refusals
    crlTest() : int {
        result: int = 0;
        try {
            now: k::time::Instant = at(1750000000L);
            issuer: X509Certificate! = caCert();
            crl: X509Crl! = X509Crl::load(osslCrl());
            verified: X509VerifiedCrl! = X509VerifiedCrl::verify(crl, issuer, now);
            five: X509CrlLookup = verified.lookup(leaf(5u), now);
            six: X509CrlLookup = verified.lookup(leaf(6u), now);
            if (crl.isDirectComplete() && crl.version() == 2 && crl.entryCount() == 2u &&
                crl.thisUpdate() == at(1700000000L) && crl.nextUpdate() == at(1800000000L) &&
                same(crl.crlNumber(), serialOf(7u)) && crl.entryHasReason(0u) &&
                crl.entryReason(0u) == X509CrlReason::KeyCompromise && !crl.entryHasReason(1u) &&
                five.isRevoked() && five.hasReason() && five.reason() == X509CrlReason::KeyCompromise &&
                five.revocationTime() == at(1700000100L) && six.isRevoked() && !six.hasReason() &&
                crl.signatureAlgorithmOid() == String("1.3.101.112")) result = result | 1;

            built: X509Crl! = builtCrl();
            reloaded: X509Crl! = X509Crl::load(built.pem());
            builtVerified: X509VerifiedCrl! = X509VerifiedCrl::verify(reloaded, issuer, now);
            if (reloaded.sameEncodingAs(built) && reloaded.verifySignature(issuer) && reloaded.version() == 2 &&
                same(reloaded.crlNumber(), serialOf(9u)) && reloaded.hasAuthorityKeyId() &&
                builtVerified.lookup(leaf(5u), now).isRevoked() &&
                builtVerified.lookup(leaf(6u), now).revocationTime() == at(1700000200L)) result = result | 2;

            if (!verified.lookup(leaf(7u), now).isRevoked() && !builtVerified.lookup(leaf(8u), now).isRevoked()) result = result | 4;

            der: unsigned byte[]! = osslCrl();
            tampered: unsigned byte[]! = osslCrl();
            tampered[tampered.size - 1u] = (unsigned byte) ((unsigned int) tampered[tampered.size - 1u] ^ 1u);
            if (refuses(tampered, now) && refuses(osslWrongKey(), now) && !refuses(der, now)) result = result | 8;

            if (refuses(der, at(1699999999L)) && refuses(der, at(1800000001L)) && refuses(osslExpired(), at(1750000000L)) &&
                !refuses(der, at(1700000000L))) {
                stale: X509VerifiedCrl! = X509VerifiedCrl::verify(crl, issuer, now);
                lookupRefused: bool = false;
                try { stale.lookup(leaf(5u), at(1900000000L)); } catch (e: CryptoStateException&) { lookupRefused = true; }
                if (lookupRefused) result = result | 16;
            }

            if (unsupported(osslDelta()) && unsupported(osslIdp()) && unsupported(osslRemove()) &&
                refuses(osslCritical(), now) && unsupported(osslIndirect())) result = result | 32;

            noUsage: X509Certificate! = X509Certificate::load(noCrlSignCertDer());
            notCa: X509Certificate! = X509Certificate::load(notCaCertDer());
            refusedIssuers: int = 0;
            try { X509VerifiedCrl::verify(crl, noUsage, now); } catch (e: CryptoInvalidInputException&) { refusedIssuers = refusedIssuers + 1; }
            try { X509VerifiedCrl::verify(crl, notCa, now); } catch (e: CryptoInvalidInputException&) { refusedIssuers = refusedIssuers + 1; }
            if (refusedIssuers == 2) result = result | 64;

            caKey: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
            otherKey: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(otherKeyDer(), KeyLoadOptions::detect());
            refusals: int = 0;
            noTimes: X509CrlBuilder;
            noTimes.crlNumber(serialOf(1u));
            try { noTimes.signEdDsa(issuer, caKey); } catch (e: CryptoException&) { refusals = refusals + 1; }
            wrongKey: X509CrlBuilder;
            wrongKey.updates(at(1700000000L), at(1800000000L));
            wrongKey.crlNumber(serialOf(1u));
            try { wrongKey.signEdDsa(issuer, otherKey); } catch (e: CryptoKeyMismatchException&) { refusals = refusals + 1; }
            badIssuer: X509CrlBuilder;
            badIssuer.updates(at(1700000000L), at(1800000000L));
            badIssuer.crlNumber(serialOf(1u));
            try { badIssuer.signEdDsa(noUsage, caKey); } catch (e: CryptoInvalidInputException&) { refusals = refusals + 1; }
            duplicate: X509CrlBuilder;
            duplicate.revoke(serialOf(5u), at(1700000100L));
            try { duplicate.revoke(serialOf(5u), at(1700000200L)); } catch (e: CryptoInvalidInputException&) { refusals = refusals + 1; }
            if (refusals == 4) result = result | 128;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
)K";

    return "    module __x509_crl_test__;\n    import k::crypto;\n" + source + body;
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
    REQUIRE(h.jit->lookup_symbol<int(*)()>(name) != nullptr);
    auto fn = h.jit->lookup_symbol<int(*)()>(name);
    REQUIRE(fn);
    return fn();
}

CrlPtr interopCrl(const char* symbol = "interopByte") {
    auto& h = harness();
    REQUIRE(h.jit);
    auto fn = h.jit->lookup_symbol<int(*)(unsigned int)>(symbol);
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
    CrlPtr crl(d2i_X509_CRL(nullptr, &p, size));
    REQUIRE(crl != nullptr);
    REQUIRE(p == der.data() + der.size());
    return crl;
}

}  // namespace

TEST_CASE("X.509 direct complete CRLs are built, verified and looked up",
          "[crypto][x509][crl]") {
    CHECK(run("crlTest") == 255);
    CHECK(run("unlistedTimeTest") == 3);
}

TEST_CASE("X.509 CRL freshness boundaries and issuer key identifiers are enforced",
          "[crypto][x509][crl][boundary]") {
    CHECK(run("boundaryTest") == 31);
}

TEST_CASE("X.509 CRL issuer linkage compares Names with RFC 4518 matching and fails closed",
          "[crypto][x509][crl][x509-name]") {
    CHECK(run("nameLinkageTest") == 63);
}

TEST_CASE("X.509 CRL instants are exact to the nanosecond and leap-second aware",
          "[crypto][x509][crl][instant]") {
    CHECK(run("instantTest") == 127);
}

TEST_CASE("X.509 CRLs built with pre-1970 dates round-trip and verify under OpenSSL",
          "[crypto][x509][crl][instant][interop]") {
    CHECK(run("preEpochTest") == 3);
    auto& h = harness();
    REQUIRE(h.jit);
    auto fn = h.jit->lookup_symbol<int(*)(unsigned int)>("preEpochByte");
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
    CrlPtr crl(d2i_X509_CRL(nullptr, &p, size));
    REQUIRE(crl != nullptr);
    CHECK(X509_CRL_verify(crl.get(), X509_get0_pubkey(h.fixtures.ca.get())) == 1);

    // 1950-01-01 is UTCTime, 1930-01-01 and 0001-01-01 are GeneralizedTime.
    CHECK(ASN1_TIME_to_tm(X509_CRL_get0_lastUpdate(crl.get()), nullptr) == 1);
    STACK_OF(X509_REVOKED)* revoked = X509_CRL_get_REVOKED(crl.get());
    REQUIRE(sk_X509_REVOKED_num(revoked) == 2);
    struct tm first {};
    struct tm second {};
    REQUIRE(ASN1_TIME_to_tm(X509_REVOKED_get0_revocationDate(sk_X509_REVOKED_value(revoked, 0)), &first) == 1);
    REQUIRE(ASN1_TIME_to_tm(X509_REVOKED_get0_revocationDate(sk_X509_REVOKED_value(revoked, 1)), &second) == 1);
    CHECK(first.tm_year == 30);
    CHECK(second.tm_year == 1 - 1900);
    CHECK(X509_CRL_get0_lastUpdate(crl.get())->type == V_ASN1_UTCTIME);
    CHECK(X509_REVOKED_get0_revocationDate(sk_X509_REVOKED_value(revoked, 0))->type == V_ASN1_GENERALIZEDTIME);
}

TEST_CASE("A verified CRL keeps the load policy of its source CRL",
          "[crypto][x509][crl][policy]") {
    CHECK(run("policyTest") == 15);
}

TEST_CASE("A CRL built by K verifies under OpenSSL",
          "[crypto][x509][crl][interop]") {
    auto& h = harness();
    CrlPtr crl = interopCrl();
    CHECK(X509_CRL_verify(crl.get(), X509_get0_pubkey(h.fixtures.ca.get())) == 1);
    CHECK(X509_CRL_get_version(crl.get()) == 1);
    CHECK(X509_NAME_cmp(X509_CRL_get_issuer(crl.get()), X509_get_subject_name(h.fixtures.ca.get())) == 0);

    STACK_OF(X509_REVOKED)* revoked = X509_CRL_get_REVOKED(crl.get());
    REQUIRE(sk_X509_REVOKED_num(revoked) == 2);
    X509_REVOKED* first = sk_X509_REVOKED_value(revoked, 0);
    CHECK(ASN1_INTEGER_get(X509_REVOKED_get0_serialNumber(first)) == 5);
    int critical = 0;
    auto* reason = static_cast<ASN1_ENUMERATED*>(
        X509_REVOKED_get_ext_d2i(first, NID_crl_reason, &critical, nullptr));
    REQUIRE(reason != nullptr);
    CHECK(ASN1_ENUMERATED_get(reason) == 1);
    ASN1_ENUMERATED_free(reason);

    auto* number = static_cast<ASN1_INTEGER*>(X509_CRL_get_ext_d2i(crl.get(), NID_crl_number, &critical, nullptr));
    REQUIRE(number != nullptr);
    CHECK(ASN1_INTEGER_get(number) == 9);
    ASN1_INTEGER_free(number);
    auto* aki = static_cast<AUTHORITY_KEYID*>(
        X509_CRL_get_ext_d2i(crl.get(), NID_authority_key_identifier, &critical, nullptr));
    CHECK(aki != nullptr);
    AUTHORITY_KEYID_free(aki);
}

TEST_CASE("X.509 CRLs are signed with RSA PKCS#1 v1.5 SHA-2",
          "[crypto][x509][crl][rsa-pkcs1-crl]") {
    CHECK(run("rsaPkcs1Test") == 31);
}

TEST_CASE("An RSA PKCS#1 v1.5 CRL built by K verifies under OpenSSL",
          "[crypto][x509][crl][interop][rsa-pkcs1-crl]") {
    auto& h = harness();
    CrlPtr crl = interopCrl("rsaInteropByte");
    CHECK(X509_CRL_verify(crl.get(), X509_get0_pubkey(h.fixtures.rsaCa.get())) == 1);
    CHECK(X509_CRL_verify(crl.get(), h.fixtures.rsaKey.get()) == 1);
    CHECK(X509_CRL_get_signature_nid(crl.get()) == NID_sha384WithRSAEncryption);
    CHECK(X509_CRL_get_version(crl.get()) == 1);
    CHECK(X509_NAME_cmp(X509_CRL_get_issuer(crl.get()), X509_get_subject_name(h.fixtures.rsaCa.get())) == 0);
    CHECK(sk_X509_REVOKED_num(X509_CRL_get_REVOKED(crl.get())) == 2);
}
