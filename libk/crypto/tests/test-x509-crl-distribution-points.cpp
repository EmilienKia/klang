/*
 * K Language crypto X.509 CRL distribution points integration tests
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

#include <memory>
#include <string>
#include <utility>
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

KeyPtr generateEd25519() {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "ED25519", nullptr);
    REQUIRE(ctx != nullptr);
    REQUIRE(EVP_PKEY_keygen_init(ctx) == 1);
    EVP_PKEY* key = nullptr;
    REQUIRE(EVP_PKEY_keygen(ctx, &key) == 1);
    EVP_PKEY_CTX_free(ctx);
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

void addName(GENERAL_NAMES* names, int type, const char* text) {
    GENERAL_NAME* name = GENERAL_NAME_new();
    REQUIRE(name != nullptr);
    ASN1_IA5STRING* value = ASN1_IA5STRING_new();
    REQUIRE(value != nullptr);
    REQUIRE(ASN1_STRING_set(value, text, -1) == 1);
    name->type = type;
    name->d.ia5 = value;
    REQUIRE(sk_GENERAL_NAME_push(names, name) > 0);
}

GENERAL_NAMES* namesOf(std::initializer_list<std::pair<int, const char*>> entries) {
    GENERAL_NAMES* names = sk_GENERAL_NAME_new_null();
    REQUIRE(names != nullptr);
    for (const auto& e : entries) addName(names, e.first, e.second);
    return names;
}

DIST_POINT* newPoint(GENERAL_NAMES* full, GENERAL_NAMES* issuer, std::initializer_list<int> reasonBits) {
    DIST_POINT* dp = DIST_POINT_new();
    REQUIRE(dp != nullptr);
    if (full) {
        dp->distpoint = DIST_POINT_NAME_new();
        REQUIRE(dp->distpoint != nullptr);
        dp->distpoint->type = 0;
        dp->distpoint->name.fullname = full;
    }
    if (reasonBits.size() != 0) {
        dp->reasons = ASN1_BIT_STRING_new();
        REQUIRE(dp->reasons != nullptr);
        for (int bit : reasonBits) REQUIRE(ASN1_BIT_STRING_set_bit(dp->reasons, bit, 1) == 1);
    }
    dp->CRLissuer = issuer;
    return dp;
}

// A value written by OpenSSL: a point with fullName, reasons (keyCompromise, cACompromise) and
// cRLIssuer; a point with two names; a point with only a cRLIssuer.
Bytes opensslValue() {
    STACK_OF(DIST_POINT)* points = sk_DIST_POINT_new_null();
    REQUIRE(points != nullptr);
    sk_DIST_POINT_push(points, newPoint(namesOf({{GEN_URI, "http://crl.example.org/a.crl"}}),
                                        namesOf({{GEN_DNS, "issuer.example.org"}}), {1, 2}));
    sk_DIST_POINT_push(points, newPoint(namesOf({{GEN_URI, "http://crl.example.org/b.crl"}, {GEN_DNS, "b.example.org"}}),
                                        nullptr, {}));
    sk_DIST_POINT_push(points, newPoint(nullptr, namesOf({{GEN_DNS, "only-issuer.example.org"}}), {}));
    unsigned char* out = nullptr;
    int n = i2d_CRL_DIST_POINTS(points, &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    CRL_DIST_POINTS_free(points);
    return result;
}

std::string kBytesBody(const std::string& name, const Bytes& data) {
    std::string out = "    " + name + "() : unsigned byte[]! {\n        a: unsigned byte[]! = new unsigned byte["
        + std::to_string(data.size()) + "];\n";
    for (size_t i = 0; i < data.size(); ++i) {
        out += "        a[" + std::to_string(i) + "u] = " + std::to_string(data[i]) + ";\n";
    }
    return out + "        return a;\n    }\n";
}

Bytes tlv(unsigned char tag, const Bytes& content) {
    REQUIRE(content.size() < 128);
    Bytes out = {tag, static_cast<unsigned char>(content.size())};
    out.insert(out.end(), content.begin(), content.end());
    return out;
}
Bytes cat(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}
Bytes sequence(const Bytes& content) { return tlv(0x30, content); }

const Bytes kUri = {0x86, 0x01, 0x61};
Bytes fullName() { return tlv(0xA0, tlv(0xA0, kUri)); }   // distributionPoint [0] { fullName [0] { URI "a" } }
Bytes point(const Bytes& content) { return sequence(content); }
Bytes list(const Bytes& pointDer) { return sequence(pointDer); }

// Vectors that must be refused; kind 1 is CryptoMalformedInputException.
std::vector<std::pair<Bytes, int>> negativeVectors() {
    std::vector<std::pair<Bytes, int>> v;
    const Bytes valid = list(point(fullName()));
    v.push_back({{}, 1});                                          // empty input
    v.push_back({{0x30, 0x00}, 1});                                // empty SEQUENCE OF
    Bytes trailing = valid;
    trailing.push_back(0x00);
    v.push_back({trailing, 1});                                    // trailing data
    Bytes truncated = valid;
    truncated.pop_back();
    v.push_back({truncated, 1});                                   // truncated
    Bytes indefinite = {0x30, 0x80};
    indefinite.insert(indefinite.end(), valid.begin() + 2, valid.end());
    indefinite.push_back(0x00);
    indefinite.push_back(0x00);
    v.push_back({indefinite, 1});                                  // BER indefinite length
    Bytes nonMinimal = {0x30, 0x81, static_cast<unsigned char>(valid.size() - 2)};
    nonMinimal.insert(nonMinimal.end(), valid.begin() + 2, valid.end());
    v.push_back({nonMinimal, 1});                                  // non-minimal length
    v.push_back({sequence({0x31, 0x00}), 1});                      // element is not a SEQUENCE
    v.push_back({list(point({})), 1});                             // empty DistributionPoint
    v.push_back({list(point({0x81, 0x02, 0x07, 0x80})), 1});       // reasons only
    v.push_back({list(point(tlv(0xA0, tlv(0xA2, kUri)))), 1});     // unknown DistributionPointName choice
    v.push_back({list(point({0xA0, 0x00})), 1});                   // empty distributionPoint
    v.push_back({list(point(tlv(0xA0, {0xA0, 0x00}))), 1});        // empty fullName
    v.push_back({list(point(tlv(0xA0, tlv(0xA0, {0x16, 0x01, 0x61})))), 1});  // universal tag as GeneralName
    v.push_back({list(point(tlv(0xA0, tlv(0xA0, {0x89, 0x01, 0x61})))), 1});  // GeneralName tag number 9
    v.push_back({list(point(tlv(0xA0, tlv(0xA0, {0xA6, 0x00})))), 1});        // URI must be primitive
    v.push_back({list(point(cat({fullName(), {0x81, 0x02, 0x08, 0x80}}))), 1});  // unused bits above 7
    v.push_back({list(point(cat({fullName(), {0x81, 0x02, 0x04, 0x81}}))), 1});  // non-zero padding bits
    v.push_back({list(point(cat({fullName(), {0x81, 0x04, 0x00, 0x80, 0x80, 0x80}}))), 1});  // too many flag octets
    v.push_back({list(point(cat({fullName(), {0x81, 0x00}}))), 1});            // empty reasons
    v.push_back({list(point(cat({fullName(), {0x81, 0x03, 0x00, 0x80, 0x00}}))), 1});  // trailing zero flag octet
    v.push_back({list(point(cat({fullName(), {0x81, 0x02, 0x00, 0x00}}))), 1});        // all-zero last octet
    v.push_back({list(point(cat({fullName(), {0x81, 0x02, 0x04, 0xA0}}))), 1});        // unused bits below the last set bit
    v.push_back({list(point(cat({fullName(), {0x81, 0x02, 0x06, 0x80}}))), 1});        // unused count too small
    v.push_back({list(point(cat({fullName(), {0x81, 0x01, 0x03}}))), 1});      // unused bits without data
    v.push_back({list(point(cat({fullName(), fullName()}))), 1});              // duplicated distributionPoint
    v.push_back({list(point(cat({{0x81, 0x02, 0x07, 0x80}, fullName()}))), 1});  // fields out of order
    v.push_back({list(point(cat({fullName(), {0xA3, 0x00}}))), 1});            // unknown field
    v.push_back({list(point(tlv(0xA0, {0xA1, 0x00}))), 1});                    // empty relative name
    v.push_back({list(point(tlv(0xA0, tlv(0xA1, {0x04, 0x00})))), 1});         // relative name element not a SEQUENCE
    v.push_back({list(point(tlv(0xA0, cat({tlv(0xA0, kUri), {0x05, 0x00}})))), 1});  // extra element in distributionPoint
    v.push_back({list(point(tlv(0xA2, {}))), 1});                              // empty cRLIssuer
    return v;
}

std::string testSource(const KeyPtr& caKey, const Bytes& openssl) {
    std::string source;
    source += kBytesBody("caKeyDer", privateDer(caKey.get()));
    source += kBytesBody("opensslValue", openssl);
    source += kBytesBody("minimalReasons", list(point(cat({fullName(), {0x81, 0x02, 0x07, 0x80}}))));

    auto vectors = negativeVectors();
    for (size_t i = 0; i < vectors.size(); ++i) source += kBytesBody("negative" + std::to_string(i), vectors[i].first);
    source += "    negativeCount() : int { return " + std::to_string(vectors.size()) + "; }\n";
    source += "    negative(index: int) : unsigned byte[]! {\n";
    for (size_t i = 0; i < vectors.size(); ++i) {
        source += "        if (index == " + std::to_string(i) + ") return negative" + std::to_string(i) + "();\n";
    }
    source += "        return new unsigned byte[0u];\n    }\n";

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
    leafBuilder() : X509CertificateBuilder! throws(CryptoException) {
        builder: X509CertificateBuilder! = new X509CertificateBuilder();
        names: X509NameBuilder;
        names.commonName(String("crl-dp.example.org"));
        subject: X509Name! = names.build();
        builder.subject(subject);
        builder.validity(instant(1700000000L), instant(2000000000L));
        builder.endEntity();
        value: X509KeyUsage = X509KeyUsage::none();
        builder.keyUsage(value.with(X509KeyUsageBit::DigitalSignature));
        builder.serial(oneByte(7u));
        return builder;
    }
    dnsNames(name: const String&) : X509GeneralNames! throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addDns(name);
        return names.build();
    }
    // Same points as the OpenSSL value.
    opensslEquivalent() : X509CrlDistributionPoints! throws(CryptoException) {
        builder: X509CrlDistributionPointsBuilder;
        first: X509DistributionPointBuilder;
        first.fullNameUri(String("http://crl.example.org/a.crl"));
        first.reasons(X509CrlDistributionPointsExtensions::reasonKeyCompromise() | X509CrlDistributionPointsExtensions::reasonCaCompromise());
        issuer: X509GeneralNames! = dnsNames(String("issuer.example.org"));
        first.crlIssuer(issuer);
        builder.addPoint(first);
        second: X509DistributionPointBuilder;
        both: X509GeneralNamesBuilder;
        both.addUri(String("http://crl.example.org/b.crl"));
        both.addDns(String("b.example.org"));
        bothNames: X509GeneralNames! = both.build();
        second.fullName(bothNames);
        builder.addPoint(second);
        third: X509DistributionPointBuilder;
        only: X509GeneralNames! = dnsNames(String("only-issuer.example.org"));
        third.crlIssuer(only);
        builder.addPoint(third);
        return builder.build();
    }
    fullCount(info: const X509CrlDistributionPoints&, index: unsigned int) : unsigned int throws(CryptoException) {
        names: X509GeneralNames! = info.fullNames(index);
        return names.size();
    }
    fullText(info: const X509CrlDistributionPoints&, index: unsigned int, entry: unsigned int) : String throws(CryptoException) {
        names: X509GeneralNames! = info.fullNames(index);
        return names.text(entry);
    }
    fullIsUri(info: const X509CrlDistributionPoints&, index: unsigned int) : bool throws(CryptoException) {
        names: X509GeneralNames! = info.fullNames(index);
        return names.type(0u) == X509GeneralNameType::Uri;
    }
    fullIsOther(info: const X509CrlDistributionPoints&, index: unsigned int) : bool throws(CryptoException) {
        names: X509GeneralNames! = info.fullNames(index);
        return names.type(0u) == X509GeneralNameType::OtherName;
    }
    issuerText(info: const X509CrlDistributionPoints&, index: unsigned int) : String throws(CryptoException) {
        names: X509GeneralNames! = info.crlIssuerNames(index);
        return names.text(0u);
    }
    builtSize(builder: X509CrlDistributionPointsBuilder&) : unsigned int throws(CryptoException) {
        built: X509CrlDistributionPoints! = builder.build();
        return built.size();
    }
    infoCertificate() : X509Certificate! throws(CryptoException) {
        key: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
        builder: X509CertificateBuilder! = leafBuilder();
        points: X509CrlDistributionPoints! = opensslEquivalent();
        fresh: X509CrlDistributionPointsBuilder;
        fresh.addUri(String("http://crl.example.org/delta.crl"));
        freshest: X509CrlDistributionPoints! = fresh.build();
        X509CrlDistributionPointsExtensions::addCrlDistributionPoints(builder, points);
        X509CrlDistributionPointsExtensions::addFreshestCrl(builder, freshest);
        return builder.selfSignEdDsa(key);
    }
    interopByte(index: unsigned int) : int {
        try {
            cert: X509Certificate! = infoCertificate();
            der: unsigned byte[]! = cert.der();
            if (index == 4294967295u) return (int) der.size;
            if (index >= der.size) return -2;
            return (int) der[index];
        } catch (e: CryptoException&) {
            return -1;
        }
    }

    // 1 OpenSSL-written value decoded with every field, 2 exact DER and per-point bytes unchanged,
    // 4 the K builder output is byte-identical to OpenSSL's encoding
    opensslTest() : int {
        result: int = 0;
        try {
            data: unsigned byte[]! = opensslValue();
            info: X509CrlDistributionPoints! = X509CrlDistributionPoints::parse(data);
            if (info.size() == 3u && info.hasFullName(0u) && !info.hasRelativeName(0u) && info.hasReasons(0u) &&
                info.hasCrlIssuer(0u) && info.reasonsMask(0u) == 6u &&
                fullCount(info, 0u) == 1u && fullIsUri(info, 0u) &&
                fullText(info, 0u, 0u) == String("http://crl.example.org/a.crl") &&
                issuerText(info, 0u) == String("issuer.example.org") &&
                fullCount(info, 1u) == 2u && fullText(info, 1u, 1u) == String("b.example.org") &&
                !info.hasReasons(1u) && !info.hasCrlIssuer(1u) &&
                !info.hasDistributionPoint(2u) && info.hasCrlIssuer(2u) &&
                issuerText(info, 2u) == String("only-issuer.example.org") && info.hasUri()) result = result | 1;
            if (same(info.der(), data) && info.pointDer(0u).size > 30u && info.reasonsDer(0u).size == 4u &&
                info.distributionPointNameDer(0u).size == 32u) result = result | 2;
            equivalent: X509CrlDistributionPoints! = opensslEquivalent();
            if (same(equivalent.der(), data)) result = result | 4;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 every field kind round-trips, unknown GeneralName kinds are preserved, 2 builder refusals,
    // 4 relative names and every reason bit, 8 absent parts and range errors
    buildTest() : int {
        result: int = 0;
        try {
            // otherName [0] { OID 1.2.3, [0] { NULL } } kept unchanged inside a fullName
            other: unsigned byte[]! = new unsigned byte[12u];
            other[0u] = 48; other[1u] = 10; other[2u] = 160; other[3u] = 8;
            other[4u] = 6; other[5u] = 2; other[6u] = 42; other[7u] = 3;
            other[8u] = 160; other[9u] = 2; other[10u] = 5; other[11u] = 0;
            builder: X509DistributionPointBuilder;
            builder.fullNameDer(other);
            list: X509CrlDistributionPointsBuilder;
            list.addPoint(builder);
            info: X509CrlDistributionPoints! = list.build();
            if (info.size() == 1u && same(info.fullNameDer(0u), other) &&
                fullIsOther(info, 0u)) result = result | 1;

            refused: int = 0;
            empty: X509DistributionPointBuilder;
            try { empty.build(); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            reasonsOnly: X509DistributionPointBuilder;
            reasonsOnly.reasons(2u);
            try { reasonsOnly.build(); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { reasonsOnly.reasons(0u); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { reasonsOnly.reasons(65536u); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            badNames: unsigned byte[]! = new unsigned byte[2u];
            badNames[0u] = 48; badNames[1u] = 0;
            try { reasonsOnly.fullNameDer(badNames); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { reasonsOnly.crlIssuerDer(oneByte(0u)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            emptyList: X509CrlDistributionPointsBuilder;
            try { emptyList.build(); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            filled: X509CrlDistributionPointsBuilder;
            i: unsigned int = 0u;
            while (i < 1024u) { filled.addUri(String("http://a")); i = i + 1u; }
            limited: bool = false;
            try { filled.addUri(String("http://a")); } catch (e: CryptoLimitException&) { limited = true; }
            if (refused == 7 && limited && filled.size() == 1024u && builtSize(filled) == 1024u) result = result | 2;

            rdn: unsigned byte[]! = new unsigned byte[12u];
            rdn[0u] = 49; rdn[1u] = 10; rdn[2u] = 48; rdn[3u] = 8; rdn[4u] = 6; rdn[5u] = 3;
            rdn[6u] = 85; rdn[7u] = 4; rdn[8u] = 3; rdn[9u] = 12; rdn[10u] = 1; rdn[11u] = 97;
            relative: X509DistributionPointBuilder;
            relative.relativeNameDer(rdn);
            relative.reasons(511u);
            masks: X509DistributionPointBuilder;
            masks.fullNameUri(String("http://m")).reasons(256u);
            multi: X509CrlDistributionPointsBuilder;
            multi.addPoint(relative);
            multi.addPoint(masks);
            reparsed: X509CrlDistributionPoints! = multi.build();
            if (reparsed.hasRelativeName(0u) && !reparsed.hasFullName(0u) && same(reparsed.relativeNameDer(0u), rdn) &&
                reparsed.reasonsMask(0u) == 511u && reparsed.reasonsMask(1u) == 256u &&
                reparsed.reasonsDer(1u).size == 5u && reparsed.reasonsDer(0u).size == 5u) result = result | 4;

            absent: int = 0;
            try { reparsed.fullNameDer(0u); } catch (e: CryptoInvalidInputException&) { absent = absent + 1; }
            try { reparsed.relativeNameDer(1u); } catch (e: CryptoInvalidInputException&) { absent = absent + 1; }
            try { reparsed.crlIssuerDer(0u); } catch (e: CryptoInvalidInputException&) { absent = absent + 1; }
            try { reparsed.pointDer(2u); } catch (e: CryptoInvalidInputException&) { absent = absent + 1; }
            again: X509CrlDistributionPoints! = X509CrlDistributionPoints::parse(reparsed.der());
            if (absent == 4 && again.sameEncodingAs(reparsed)) result = result | 8;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 a certificate built with both extensions exposes them raw and typed and they are
    // non-critical, 2 absent extensions, 4 a second installation is refused, 8 opaque addExtension works
    certificateTest() : int {
        result: int = 0;
        try {
            cert: X509Certificate! = infoCertificate();
            expected: X509CrlDistributionPoints! = opensslEquivalent();
            loaded: X509CrlDistributionPoints! = X509CrlDistributionPointsExtensions::crlDistributionPoints(cert);
            fresh: X509CrlDistributionPoints! = X509CrlDistributionPointsExtensions::freshestCrl(cert);
            index: int = cert.indexOfExtension(X509CrlDistributionPointsExtensions::crlDistributionPointsOid());
            if (X509CrlDistributionPointsExtensions::hasCrlDistributionPoints(cert) && X509CrlDistributionPointsExtensions::hasFreshestCrl(cert) &&
                loaded.sameEncodingAs(expected) && fresh.size() == 1u &&
                fullText(fresh, 0u, 0u) == String("http://crl.example.org/delta.crl") &&
                index >= 0 && same(cert.extensionValue((unsigned int) index), expected.der()) &&
                !X509CrlDistributionPointsExtensions::isCrlDistributionPointsCritical(cert) &&
                !X509CrlDistributionPointsExtensions::isFreshestCrlCritical(cert)) result = result | 1;

            key: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
            plainBuilder: X509CertificateBuilder! = leafBuilder();
            plain: X509Certificate! = plainBuilder.selfSignEdDsa(key);
            missing: bool = false;
            try { X509CrlDistributionPointsExtensions::freshestCrl(plain); } catch (e: CryptoInvalidInputException&) { missing = true; }
            if (!X509CrlDistributionPointsExtensions::hasCrlDistributionPoints(plain) &&
                !X509CrlDistributionPointsExtensions::hasFreshestCrl(plain) && missing) result = result | 2;

            twice: X509CertificateBuilder! = leafBuilder();
            X509CrlDistributionPointsExtensions::addCrlDistributionPoints(twice, expected);
            duplicate: bool = false;
            try { X509CrlDistributionPointsExtensions::addCrlDistributionPoints(twice, expected); } catch (e: CryptoInvalidInputException&) { duplicate = true; }
            issued: X509Certificate! = twice.selfSignEdDsa(key);
            if (duplicate && X509CrlDistributionPointsExtensions::hasCrlDistributionPoints(issued)) result = result | 4;

            raw: X509CertificateBuilder! = leafBuilder();
            raw.addExtension(String("2.5.29.46"), false, expected.der());
            rawCert: X509Certificate! = raw.selfSignEdDsa(key);
            rawLoaded: X509CrlDistributionPoints! = X509CrlDistributionPointsExtensions::freshestCrl(rawCert);
            if (rawLoaded.sameEncodingAs(expected)) result = result | 8;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // A single reasons bit 0 encoded as 81 02 07 80 is a minimal named bit list and is accepted.
    minimalReasonsTest() : int {
        try {
            info: X509CrlDistributionPoints! = X509CrlDistributionPoints::parse(minimalReasons());
            if (info.size() == 1u && info.reasonsMask(0u) == 1u) return 1;
        } catch (x: CryptoException&) {
            return -1;
        }
        return 0;
    }

    // Number of vectors refused with CryptoMalformedInputException.
    negativeTest() : int {
        rejected: int = 0;
        i: int = 0;
        try {
            while (i < negativeCount()) {
                data: unsigned byte[]! = negative(i);
                try {
                    X509CrlDistributionPoints::parse(data);
                } catch (e: CryptoMalformedInputException&) {
                    rejected = rejected + 1;
                }
                i = i + 1;
            }
        } catch (x: CryptoException&) {
            return -1;
        }
        return rejected;
    }

    // 1 1024 points are accepted, 2 1025 are a CryptoLimitException.
    limitTest() : int {
        result: int = 0;
        try {
            a: unsigned byte[]! = repeated(1024u);
            info: X509CrlDistributionPoints! = X509CrlDistributionPoints::parse(a);
            if (info.size() == 1024u && fullText(info, 1023u, 0u) == String("a")) result = result | 1;
            b: unsigned byte[]! = repeated(1025u);
            try { X509CrlDistributionPoints::parse(b); } catch (e: CryptoLimitException&) { result = result | 2; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
    // SEQUENCE OF count identical 9-octet points (fullName URI "a") with the long-form length 0x82.
    repeated(count: unsigned int) : unsigned byte[]! {
        total: unsigned int = count * 9u;
        out: unsigned byte[]! = new unsigned byte[total + 4u];
        out[0u] = 48;
        out[1u] = 130;
        out[2u] = (unsigned byte) (total >> 8u);
        out[3u] = (unsigned byte) (total & 255u);
        pos: unsigned int = 4u;
        i: unsigned int = 0u;
        while (i < count) {
            out[pos] = 48; out[pos + 1u] = 7;
            out[pos + 2u] = 160; out[pos + 3u] = 5; out[pos + 4u] = 160; out[pos + 5u] = 3;
            out[pos + 6u] = 134; out[pos + 7u] = 1; out[pos + 8u] = 97;
            pos = pos + 9u;
            i = i + 1u;
        }
        return out;
    }
)K";

    return "    module __x509_crl_dp_test__;\n    import k::crypto;\n" + source + body;
}

struct Harness {
    KeyPtr key = generateEd25519();
    Bytes openssl = opensslValue();
    std::unique_ptr<k::model::gen::jit> jit;
    Harness() {
        static const std::string source = testSource(key, openssl);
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

CertPtr interopCertificate() {
    auto& h = harness();
    REQUIRE(h.jit);
    auto fn = h.jit->lookup_symbol<int(*)(unsigned int)>("interopByte");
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
    CertPtr cert(d2i_X509(nullptr, &p, size));
    REQUIRE(cert != nullptr);
    REQUIRE(p == der.data() + der.size());
    return cert;
}

std::string generalNameText(const GENERAL_NAME* name) {
    const ASN1_IA5STRING* ia5 = name->d.ia5;
    return std::string(reinterpret_cast<const char*>(ASN1_STRING_get0_data(ia5)),
                       static_cast<size_t>(ASN1_STRING_length(ia5)));
}

Bytes extensionOctets(X509* cert, int nid) {
    int index = X509_get_ext_by_NID(cert, nid, -1);
    REQUIRE(index >= 0);
    const ASN1_OCTET_STRING* data = X509_EXTENSION_get_data(X509_get_ext(cert, index));
    return Bytes(data->data, data->data + data->length);
}

}  // namespace

TEST_CASE("X.509 CRL distribution points decode an OpenSSL value and keep its exact DER",
          "[crypto][x509][crl-distribution-points][interop]") {
    CHECK(run("opensslTest") == 7);
}

TEST_CASE("X.509 CRL distribution points builders emit every field and keep unknown names",
          "[crypto][x509][crl-distribution-points]") {
    CHECK(run("buildTest") == 15);
}

TEST_CASE("X.509 CRL distribution points are installed and read through raw extensions",
          "[crypto][x509][crl-distribution-points]") {
    CHECK(run("certificateTest") == 15);
}

TEST_CASE("X.509 CRL distribution points refuse malformed and oversized values",
          "[crypto][x509][crl-distribution-points][rejection]") {
    CHECK(run("negativeTest") == static_cast<int>(negativeVectors().size()));
    CHECK(run("limitTest") == 3);
    CHECK(run("minimalReasonsTest") == 1);
}

TEST_CASE("X.509 certificates built with CRL distribution points are read back by OpenSSL",
          "[crypto][x509][crl-distribution-points][interop]") {
    CertPtr cert = interopCertificate();

    int critical = -2;
    auto* points = static_cast<STACK_OF(DIST_POINT)*>(
        X509_get_ext_d2i(cert.get(), NID_crl_distribution_points, &critical, nullptr));
    REQUIRE(points != nullptr);
    CHECK(critical == 0);
    REQUIRE(sk_DIST_POINT_num(points) == 3);
    DIST_POINT* first = sk_DIST_POINT_value(points, 0);
    REQUIRE(first->distpoint != nullptr);
    CHECK(first->distpoint->type == 0);
    REQUIRE(sk_GENERAL_NAME_num(first->distpoint->name.fullname) == 1);
    CHECK(generalNameText(sk_GENERAL_NAME_value(first->distpoint->name.fullname, 0)) == "http://crl.example.org/a.crl");
    REQUIRE(first->reasons != nullptr);
    CHECK(ASN1_BIT_STRING_get_bit(first->reasons, 1) == 1);
    CHECK(ASN1_BIT_STRING_get_bit(first->reasons, 2) == 1);
    CHECK(ASN1_BIT_STRING_get_bit(first->reasons, 3) == 0);
    REQUIRE(first->CRLissuer != nullptr);
    CHECK(generalNameText(sk_GENERAL_NAME_value(first->CRLissuer, 0)) == "issuer.example.org");
    DIST_POINT* third = sk_DIST_POINT_value(points, 2);
    CHECK(third->distpoint == nullptr);
    REQUIRE(third->CRLissuer != nullptr);

    // The value written by K is exactly what OpenSSL writes for the same data.
    unsigned char* out = nullptr;
    int n = i2d_CRL_DIST_POINTS(points, &out);
    REQUIRE(n > 0);
    CHECK(Bytes(out, out + n) == extensionOctets(cert.get(), NID_crl_distribution_points));
    OPENSSL_free(out);
    CRL_DIST_POINTS_free(points);

    critical = -2;
    auto* fresh = static_cast<STACK_OF(DIST_POINT)*>(
        X509_get_ext_d2i(cert.get(), NID_freshest_crl, &critical, nullptr));
    REQUIRE(fresh != nullptr);
    CHECK(critical == 0);
    REQUIRE(sk_DIST_POINT_num(fresh) == 1);
    CHECK(generalNameText(sk_GENERAL_NAME_value(sk_DIST_POINT_value(fresh, 0)->distpoint->name.fullname, 0)) ==
          "http://crl.example.org/delta.crl");
    CRL_DIST_POINTS_free(fresh);
}
