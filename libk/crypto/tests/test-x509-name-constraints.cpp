/*
 * K Language crypto X.509 name constraints integration tests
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
#include <stdexcept>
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

Bytes tlv(unsigned char tag, const Bytes& content) {
    // Used by namespace-scope constants, before Catch2 can capture assertions: no REQUIRE here.
    if (content.size() >= 128) throw std::length_error("tlv content too long");
    Bytes out = {tag, static_cast<unsigned char>(content.size())};
    out.insert(out.end(), content.begin(), content.end());
    return out;
}
Bytes cat(const Bytes& a, const Bytes& b) {
    Bytes out = a;
    out.insert(out.end(), b.begin(), b.end());
    return out;
}
Bytes text(const char* s) { return Bytes(s, s + std::string(s).size()); }

const Bytes kDnsBase = tlv(0x82, text("a"));
const Bytes kEmailBase = tlv(0x81, text("@mail.example.org"));
const Bytes kUnknownBase = {0xA3, 0x00};  // x400Address: kept untouched

Bytes subtree(const Bytes& base, const Bytes& bounds = {}) { return tlv(0x30, cat(base, bounds)); }
Bytes constraints(const Bytes& permitted, const Bytes& excluded) {
    Bytes content;
    if (!permitted.empty()) content = cat(content, tlv(0xA0, permitted));
    if (!excluded.empty()) content = cat(content, tlv(0xA1, excluded));
    return tlv(0x30, content);
}

void setIa5(GENERAL_SUBTREE* sub, int type, const char* value) {
    ASN1_IA5STRING* ia5 = ASN1_IA5STRING_new();
    REQUIRE(ia5 != nullptr);
    REQUIRE(ASN1_STRING_set(ia5, value, -1) == 1);
    sub->base->type = type;
    sub->base->d.ia5 = ia5;
}

GENERAL_SUBTREE* newSubtree() {
    GENERAL_SUBTREE* sub = GENERAL_SUBTREE_new();
    REQUIRE(sub != nullptr);
    return sub;
}

void setBound(ASN1_INTEGER** slot, long value) {
    *slot = ASN1_INTEGER_new();
    REQUIRE(*slot != nullptr);
    REQUIRE(ASN1_INTEGER_set(*slot, value) == 1);
}

// A NameConstraints value written by OpenSSL: permitted DNS and a bounded e-mail, excluded URI and IPv4 range.
Bytes opensslValue() {
    NAME_CONSTRAINTS* nc = NAME_CONSTRAINTS_new();
    REQUIRE(nc != nullptr);
    nc->permittedSubtrees = sk_GENERAL_SUBTREE_new_null();
    nc->excludedSubtrees = sk_GENERAL_SUBTREE_new_null();
    REQUIRE(nc->permittedSubtrees != nullptr);
    REQUIRE(nc->excludedSubtrees != nullptr);

    GENERAL_SUBTREE* dns = newSubtree();
    setIa5(dns, GEN_DNS, ".example.org");
    REQUIRE(sk_GENERAL_SUBTREE_push(nc->permittedSubtrees, dns) > 0);

    GENERAL_SUBTREE* email = newSubtree();
    setIa5(email, GEN_EMAIL, "@mail.example.org");
    setBound(&email->minimum, 1);
    setBound(&email->maximum, 3);
    REQUIRE(sk_GENERAL_SUBTREE_push(nc->permittedSubtrees, email) > 0);

    GENERAL_SUBTREE* uri = newSubtree();
    setIa5(uri, GEN_URI, "example.net");
    REQUIRE(sk_GENERAL_SUBTREE_push(nc->excludedSubtrees, uri) > 0);

    GENERAL_SUBTREE* ip = newSubtree();
    const unsigned char range[8] = {192, 0, 2, 0, 255, 255, 255, 0};
    ASN1_OCTET_STRING* octets = ASN1_OCTET_STRING_new();
    REQUIRE(octets != nullptr);
    REQUIRE(ASN1_OCTET_STRING_set(octets, range, 8) == 1);
    ip->base->type = GEN_IPADD;
    ip->base->d.ip = octets;
    setBound(&ip->maximum, 200);
    REQUIRE(sk_GENERAL_SUBTREE_push(nc->excludedSubtrees, ip) > 0);

    unsigned char* out = nullptr;
    int n = ASN1_item_i2d(reinterpret_cast<ASN1_VALUE*>(nc), &out, ASN1_ITEM_rptr(NAME_CONSTRAINTS));
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    NAME_CONSTRAINTS_free(nc);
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

// Vectors that must be refused; kind 1 is CryptoMalformedInputException.
std::vector<std::pair<Bytes, int>> negativeVectors() {
    std::vector<std::pair<Bytes, int>> v;
    const Bytes valid = constraints(subtree(kDnsBase), {});
    v.push_back({{}, 1});                                          // empty input
    v.push_back({{0x30, 0x00}, 1});                                // neither list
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
    v.push_back({tlv(0x30, tlv(0xA2, subtree(kDnsBase))), 1});     // unknown section tag
    v.push_back({tlv(0x30, cat(tlv(0xA1, subtree(kDnsBase)), tlv(0xA0, subtree(kDnsBase)))), 1});  // wrong order
    v.push_back({tlv(0x30, cat(tlv(0xA0, subtree(kDnsBase)), tlv(0xA0, subtree(kDnsBase)))), 1});  // duplicated section
    v.push_back({tlv(0x30, {0xA0, 0x00}), 1});                     // empty subtree list
    v.push_back({constraints(tlv(0x31, kDnsBase), {}), 1});        // subtree is not a SEQUENCE
    v.push_back({constraints(subtree({}), {}), 1});                // subtree without base
    v.push_back({constraints(subtree(tlv(0x89, text("a"))), {}), 1});  // GeneralName tag number 9
    v.push_back({constraints(subtree(tlv(0xA6, {})), {}), 1});     // URI must be primitive
    v.push_back({constraints(subtree(tlv(0x16, text("a"))), {}), 1});  // base is universal
    v.push_back({constraints(subtree(tlv(0xA4, {})), {}), 1});     // directoryName without a Name
    v.push_back({constraints(subtree(tlv(0xA0, {})), {}), 1});     // otherName without type-id
    v.push_back({constraints(subtree(kDnsBase, tlv(0x80, {0x00})), {}), 1});          // explicit default minimum
    v.push_back({constraints(subtree(kDnsBase, tlv(0x81, {0xFF})), {}), 1});          // negative maximum
    v.push_back({constraints(subtree(kDnsBase, tlv(0x81, {0x00, 0x05})), {}), 1});    // non-minimal maximum
    v.push_back({constraints(subtree(kDnsBase, tlv(0x81, {})), {}), 1});              // empty maximum
    v.push_back({constraints(subtree(kDnsBase, cat(tlv(0x81, {0x05}), tlv(0x80, {0x01}))), {}), 1});  // wrong bound order
    v.push_back({constraints(subtree(kDnsBase, cat(tlv(0x81, {0x05}), tlv(0x81, {0x06}))), {}), 1});  // duplicated maximum
    v.push_back({constraints(subtree(kDnsBase, tlv(0x82, {0x01})), {}), 1});          // unknown trailing element
    return v;
}

std::string testSource(const KeyPtr& caKey, const Bytes& openssl) {
    std::string source;
    source += kBytesBody("caKeyDer", privateDer(caKey.get()));
    source += kBytesBody("opensslValue", openssl);
    source += kBytesBody("emailBase", kEmailBase);
    source += kBytesBody("unknownBase", kUnknownBase);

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
    ipRange() : unsigned byte[]! {
        a: unsigned byte[]! = new unsigned byte[8u];
        a[0u] = 192; a[1u] = 0; a[2u] = 2; a[3u] = 0; a[4u] = 255; a[5u] = 255; a[6u] = 255; a[7u] = 0;
        return a;
    }
    leafBuilder() : X509CertificateBuilder! throws(CryptoException) {
        builder: X509CertificateBuilder! = new X509CertificateBuilder();
        names: X509NameBuilder;
        names.commonName(String("name-constraints.example.org"));
        subject: X509Name! = names.build();
        builder.subject(subject);
        builder.validity(instant(1700000000L), instant(2000000000L));
        builder.endEntity();
        value: X509KeyUsage = X509KeyUsage::none();
        builder.keyUsage(value.with(X509KeyUsageBit::DigitalSignature));
        builder.serial(oneByte(7u));
        return builder;
    }
    // Same content as the OpenSSL-written value.
    sample() : X509NameConstraints! throws(CryptoException) {
        builder: X509NameConstraintsBuilder;
        builder.addPermittedDns(String(".example.org"));
        builder.addPermittedRange(emailBase(), 1uL, 3uL);
        builder.addExcludedUri(String("example.net"));
        builder.addExcludedRange(ipBase(), 0uL, 200uL);
        return builder.build();
    }
    ipBase() : unsigned byte[]! {
        r: unsigned byte[]! = ipRange();
        out: unsigned byte[]! = new unsigned byte[10u];
        out[0u] = 135; out[1u] = 8;
        i: unsigned int = 0u;
        while (i < 8u) { out[2u + i] = r[i]; i = i + 1u; }
        return out;
    }
    constraintsCertificate() : X509Certificate! throws(CryptoException) {
        key: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
        builder: X509CertificateBuilder! = leafBuilder();
        value: X509NameConstraints! = sample();
        X509NameConstraintsExtensions::addNameConstraints(builder, value);
        return builder.selfSignEdDsa(key);
    }
    interopByte(index: unsigned int) : int {
        try {
            cert: X509Certificate! = constraintsCertificate();
            der: unsigned byte[]! = cert.der();
            if (index == 4294967295u) return (int) der.size;
            if (index >= der.size) return -2;
            return (int) der[index];
        } catch (e: CryptoException&) {
            return -1;
        }
    }
    sizeOfBuilt(builder: X509NameConstraintsBuilder&) : unsigned int throws(CryptoException) {
        built: X509NameConstraints! = builder.build();
        return built.permittedSize();
    }
    sameAsBuilt(a: const X509NameConstraints&, builder: X509NameConstraintsBuilder&) : bool throws(CryptoException) {
        b: X509NameConstraints! = builder.build();
        return a.sameEncodingAs(b);
    }

    // 1 typed accessors of every subtree, 2 unknown GeneralName form and bounds round-trip unchanged,
    // 4 reparse is byte-identical, 8 refusals leave the builder unchanged and 1024 limit applies
    buildTest() : int {
        result: int = 0;
        try {
            nc: X509NameConstraints! = sample();
            dnsName: X509GeneralNames! = nc.baseNames(false, 0u);
            emailName: X509GeneralNames! = nc.baseNames(false, 1u);
            uriName: X509GeneralNames! = nc.baseNames(true, 0u);
            if (nc.hasPermitted() && nc.hasExcluded() && nc.permittedSize() == 2u && nc.excludedSize() == 2u &&
                nc.baseType(false, 0u) == X509GeneralNameType::DnsName && same(nc.baseValue(false, 0u), dnsName.value(0u)) &&
                dnsName.text(0u) == String(".example.org") &&
                !nc.hasMinimum(false, 0u) && !nc.hasMaximum(false, 0u) && nc.minimum(false, 0u) == 0uL &&
                nc.baseType(false, 1u) == X509GeneralNameType::Rfc822Name && emailName.text(0u) == String("@mail.example.org") &&
                nc.hasMinimum(false, 1u) && nc.minimum(false, 1u) == 1uL && nc.hasMaximum(false, 1u) && nc.maximum(false, 1u) == 3uL &&
                nc.baseType(true, 0u) == X509GeneralNameType::Uri && uriName.text(0u) == String("example.net") &&
                nc.baseType(true, 1u) == X509GeneralNameType::IpAddress && nc.baseValue(true, 1u).size == 8u &&
                !nc.hasMinimum(true, 1u) && nc.maximum(true, 1u) == 200uL && nc.maximumDer(true, 1u).size == 4u) result = result | 1;

            builder: X509NameConstraintsBuilder;
            builder.addPermitted(unknownBase());
            builder.addExcludedFrom(emailBase(), 300uL);
            unknown: X509NameConstraints! = builder.build();
            if (unknown.baseType(false, 0u) == X509GeneralNameType::X400Address && same(unknown.baseDer(false, 0u), unknownBase()) &&
                unknown.minimum(true, 0u) == 300uL && unknown.minimumDer(true, 0u).size == 4u && !unknown.hasMaximum(true, 0u) &&
                same(unknown.subtreesDer(false), unknown.subtreesDer(false)) && unknown.subtreeDer(false, 0u).size == 4u) result = result | 2;

            reparsed: X509NameConstraints! = X509NameConstraints::parse(nc.der());
            if (reparsed.sameEncodingAs(nc) && same(reparsed.der(), nc.der()) &&
                same(reparsed.subtreeDer(true, 1u), nc.subtreeDer(true, 1u))) result = result | 4;

            before: X509NameConstraints! = builder.build();
            refused: int = 0;
            try { builder.addPermitted(oneByte(1u)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { builder.addPermittedIp(oneByte(1u)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { builder.addPermittedSubtreeDer(oneByte(1u)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            empty: X509NameConstraintsBuilder;
            try { empty.build(); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            filled: X509NameConstraintsBuilder;
            i: unsigned int = 0u;
            while (i < 1024u) { filled.addPermittedDns(String("a")); i = i + 1u; }
            limited: bool = false;
            try { filled.addPermittedDns(String("a")); } catch (e: CryptoLimitException&) { limited = true; }
            if (refused == 4 && builder.subtreeCount(false) == 1u && filled.subtreeCount(false) == 1024u && limited &&
                sizeOfBuilt(filled) == 1024u) result = result | 8;
            if (before.permittedSize() == 1u) result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 a certificate built with the extension exposes it as a raw extension and typed value, 2 raw
    // bytes equal the encoded value and it is critical by default, 4 absent extension, 8 a second
    // installation is refused, 16 opaque addExtension and an explicit non-critical installation work
    certificateTest() : int {
        result: int = 0;
        try {
            cert: X509Certificate! = constraintsCertificate();
            expected: X509NameConstraints! = sample();
            loaded: X509NameConstraints! = X509NameConstraintsExtensions::nameConstraints(cert);
            if (X509NameConstraintsExtensions::hasNameConstraints(cert) && loaded.sameEncodingAs(expected) &&
                loaded.maximum(true, 1u) == 200uL) result = result | 1;
            index: int = cert.indexOfExtension(X509NameConstraintsExtensions::nameConstraintsOid());
            if (index >= 0 && same(cert.extensionValue((unsigned int) index), expected.der()) &&
                X509NameConstraintsExtensions::isNameConstraintsCritical(cert)) result = result | 2;

            key: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
            plainBuilder: X509CertificateBuilder! = leafBuilder();
            plain: X509Certificate! = plainBuilder.selfSignEdDsa(key);
            missing: int = 0;
            try { X509NameConstraintsExtensions::nameConstraints(plain); } catch (e: CryptoInvalidInputException&) { missing = missing + 1; }
            try { X509NameConstraintsExtensions::isNameConstraintsCritical(plain); } catch (e: CryptoInvalidInputException&) { missing = missing + 1; }
            if (!X509NameConstraintsExtensions::hasNameConstraints(plain) && missing == 2) result = result | 4;

            twice: X509CertificateBuilder! = leafBuilder();
            X509NameConstraintsExtensions::addNameConstraints(twice, expected);
            duplicate: bool = false;
            try { X509NameConstraintsExtensions::addNameConstraints(twice, expected); } catch (e: CryptoInvalidInputException&) { duplicate = true; }
            if (duplicate) result = result | 8;

            soft: X509CertificateBuilder! = leafBuilder();
            X509NameConstraintsExtensions::addNameConstraints(soft, expected, false);
            softCert: X509Certificate! = soft.selfSignEdDsa(key);
            raw: X509CertificateBuilder! = leafBuilder();
            raw.addExtension(String("2.5.29.30"), true, expected.der());
            rawCert: X509Certificate! = raw.selfSignEdDsa(key);
            fromRaw: X509NameConstraints! = X509NameConstraintsExtensions::nameConstraints(rawCert);
            if (!X509NameConstraintsExtensions::isNameConstraintsCritical(softCert) && fromRaw.sameEncodingAs(expected)) result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 OpenSSL-written value decodes (including bounds), 2 der() is unchanged, 4 the K builder output
    // is byte-identical to OpenSSL's encoding of the same subtrees
    opensslTest() : int {
        result: int = 0;
        try {
            data: unsigned byte[]! = opensslValue();
            nc: X509NameConstraints! = X509NameConstraints::parse(data);
            dnsName: X509GeneralNames! = nc.baseNames(false, 0u);
            uriName: X509GeneralNames! = nc.baseNames(true, 0u);
            built: X509NameConstraints! = sample();
            if (nc.permittedSize() == 2u && nc.excludedSize() == 2u &&
                dnsName.text(0u) == String(".example.org") &&
                nc.minimum(false, 1u) == 1uL && nc.maximum(false, 1u) == 3uL &&
                uriName.text(0u) == String("example.net") &&
                nc.baseType(true, 1u) == X509GeneralNameType::IpAddress && nc.maximum(true, 1u) == 200uL) result = result | 1;
            if (same(nc.der(), data)) result = result | 2;
            if (same(built.der(), data)) result = result | 4;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Number of vectors refused with CryptoMalformedInputException.
    negativeTest() : int {
        rejected: int = 0;
        i: int = 0;
        try {
            while (i < negativeCount()) {
                data: unsigned byte[]! = negative(i);
                try {
                    X509NameConstraints::parse(data);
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

    // 1 1024 subtrees are accepted, 2 1025 are a CryptoLimitException, 4 a 64-bit maximum is read and a
    // wider one is CryptoUnsupportedException while der() stays exact
    limitTest() : int {
        result: int = 0;
        try {
            a: unsigned byte[]! = repeated(1024u);
            nc: X509NameConstraints! = X509NameConstraints::parse(a);
            last: X509GeneralNames! = nc.baseNames(false, 1023u);
            if (nc.permittedSize() == 1024u && last.text(0u) == String("a")) result = result | 1;
            b: unsigned byte[]! = repeated(1025u);
            try { X509NameConstraints::parse(b); } catch (e: CryptoLimitException&) { result = result | 2; }
            wide: X509NameConstraints! = X509NameConstraints::parse(bounded(false));
            tooWide: X509NameConstraints! = X509NameConstraints::parse(bounded(true));
            unsupported: bool = false;
            try { tooWide.maximum(false, 0u); } catch (e: CryptoUnsupportedException&) { unsupported = true; }
            if (wide.maximum(false, 0u) == 18446744073709551615uL && unsupported && same(tooWide.der(), bounded(true))) result = result | 4;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
    // One subtree with DNS base "a" and a 9-octet maximum: 2^64 - 1 (00 FF*8) or, when overflow, 2^64 (01 00*8).
    bounded(overflow: bool) : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[20u];
        out[0u] = 48; out[1u] = 18; out[2u] = 160; out[3u] = 16; out[4u] = 48; out[5u] = 14;
        out[6u] = 130; out[7u] = 1; out[8u] = 97; out[9u] = 129; out[10u] = 9;
        i: unsigned int = 11u;
        while (i < 20u) { out[i] = 255; i = i + 1u; }
        out[11u] = 0;
        if (overflow) {
            i = 12u;
            while (i < 20u) { out[i] = 0; i = i + 1u; }
            out[11u] = 1;
        }
        return out;
    }
    // SEQUENCE { [0] count x SEQUENCE { dNSName "a" } } with long-form lengths.
    repeated(count: unsigned int) : unsigned byte[]! {
        total: unsigned int = count * 5u;
        out: unsigned byte[]! = new unsigned byte[total + 8u];
        outer: unsigned int = total + 4u;
        out[0u] = 48; out[1u] = 130; out[2u] = (unsigned byte) (outer >> 8u); out[3u] = (unsigned byte) (outer & 255u);
        out[4u] = 160; out[5u] = 130; out[6u] = (unsigned byte) (total >> 8u); out[7u] = (unsigned byte) (total & 255u);
        pos: unsigned int = 8u;
        i: unsigned int = 0u;
        while (i < count) {
            out[pos] = 48; out[pos + 1u] = 3; out[pos + 2u] = 130; out[pos + 3u] = 1; out[pos + 4u] = 97;
            pos = pos + 5u;
            i = i + 1u;
        }
        return out;
    }
)K";

    return "    module __x509_name_constraints_test__;\n    import k::crypto;\n" + source + body;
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

}  // namespace

TEST_CASE("X.509 name constraints builder keeps every subtree, bound and unknown form",
          "[crypto][x509][name-constraints]") {
    CHECK(run("buildTest") == 31);
}

TEST_CASE("X.509 name constraints are installed and read through raw extensions",
          "[crypto][x509][name-constraints]") {
    CHECK(run("certificateTest") == 31);
}

TEST_CASE("X.509 name constraints decode an OpenSSL value and keep its exact DER",
          "[crypto][x509][name-constraints][interop]") {
    CHECK(run("opensslTest") == 7);
}

TEST_CASE("X.509 name constraints refuse malformed and oversized values",
          "[crypto][x509][name-constraints][rejection]") {
    CHECK(run("negativeTest") == static_cast<int>(negativeVectors().size()));
    CHECK(run("limitTest") == 7);
}

TEST_CASE("X.509 certificates built with name constraints are read back by OpenSSL",
          "[crypto][x509][name-constraints][interop]") {
    CertPtr cert = interopCertificate();

    int critical = -2;
    auto* nc = static_cast<NAME_CONSTRAINTS*>(X509_get_ext_d2i(cert.get(), NID_name_constraints, &critical, nullptr));
    REQUIRE(nc != nullptr);
    CHECK(critical == 1);
    REQUIRE(sk_GENERAL_SUBTREE_num(nc->permittedSubtrees) == 2);
    REQUIRE(sk_GENERAL_SUBTREE_num(nc->excludedSubtrees) == 2);
    GENERAL_SUBTREE* dns = sk_GENERAL_SUBTREE_value(nc->permittedSubtrees, 0);
    REQUIRE(dns->base->type == GEN_DNS);
    CHECK(generalNameText(dns->base) == ".example.org");
    CHECK(dns->minimum == nullptr);
    CHECK(dns->maximum == nullptr);
    GENERAL_SUBTREE* email = sk_GENERAL_SUBTREE_value(nc->permittedSubtrees, 1);
    REQUIRE(email->base->type == GEN_EMAIL);
    CHECK(generalNameText(email->base) == "@mail.example.org");
    REQUIRE(email->minimum != nullptr);
    REQUIRE(email->maximum != nullptr);
    CHECK(ASN1_INTEGER_get(email->minimum) == 1);
    CHECK(ASN1_INTEGER_get(email->maximum) == 3);
    GENERAL_SUBTREE* ip = sk_GENERAL_SUBTREE_value(nc->excludedSubtrees, 1);
    REQUIRE(ip->base->type == GEN_IPADD);
    CHECK(ASN1_STRING_length(ip->base->d.ip) == 8);
    REQUIRE(ip->maximum != nullptr);
    CHECK(ASN1_INTEGER_get(ip->maximum) == 200);

    // The value written by K is exactly what OpenSSL writes for the same data.
    unsigned char* out = nullptr;
    int n = ASN1_item_i2d(reinterpret_cast<ASN1_VALUE*>(nc), &out, ASN1_ITEM_rptr(NAME_CONSTRAINTS));
    REQUIRE(n > 0);
    int index = X509_get_ext_by_NID(cert.get(), NID_name_constraints, -1);
    REQUIRE(index >= 0);
    const ASN1_OCTET_STRING* data = X509_EXTENSION_get_data(X509_get_ext(cert.get(), index));
    CHECK(Bytes(out, out + n) == Bytes(data->data, data->data + data->length));
    OPENSSL_free(out);
    NAME_CONSTRAINTS_free(nc);
}
