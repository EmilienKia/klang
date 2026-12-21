/*
 * K Language crypto X.509 certificate policy extensions integration tests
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

ASN1_OBJECT* oid(const char* text) {
    ASN1_OBJECT* o = OBJ_txt2obj(text, 1);
    REQUIRE(o != nullptr);
    return o;
}

// certificatePolicies written by OpenSSL: a CPS and an unknown qualifier, then anyPolicy.
Bytes opensslPolicies() {
    CERTIFICATEPOLICIES* policies = sk_POLICYINFO_new_null();
    REQUIRE(policies != nullptr);

    POLICYINFO* first = POLICYINFO_new();
    REQUIRE(first != nullptr);
    ASN1_OBJECT_free(first->policyid);
    first->policyid = oid("1.3.6.1.4.1.99999.1");
    first->qualifiers = sk_POLICYQUALINFO_new_null();
    REQUIRE(first->qualifiers != nullptr);

    POLICYQUALINFO* cps = POLICYQUALINFO_new();
    REQUIRE(cps != nullptr);
    ASN1_OBJECT_free(cps->pqualid);
    cps->pqualid = OBJ_nid2obj(NID_id_qt_cps);
    cps->d.cpsuri = ASN1_IA5STRING_new();
    REQUIRE(cps->d.cpsuri != nullptr);
    REQUIRE(ASN1_STRING_set(cps->d.cpsuri, "http://cps.example.org", -1) == 1);
    REQUIRE(sk_POLICYQUALINFO_push(first->qualifiers, cps) > 0);

    POLICYQUALINFO* other = POLICYQUALINFO_new();
    REQUIRE(other != nullptr);
    ASN1_OBJECT_free(other->pqualid);
    other->pqualid = oid("1.3.6.1.4.1.99999.9");
    other->d.other = ASN1_TYPE_new();
    REQUIRE(other->d.other != nullptr);
    unsigned char five = 5;
    REQUIRE(ASN1_TYPE_set_octetstring(other->d.other, &five, 1) == 1);
    REQUIRE(sk_POLICYQUALINFO_push(first->qualifiers, other) > 0);
    REQUIRE(sk_POLICYINFO_push(policies, first) > 0);

    POLICYINFO* any = POLICYINFO_new();
    REQUIRE(any != nullptr);
    ASN1_OBJECT_free(any->policyid);
    any->policyid = oid("2.5.29.32.0");
    REQUIRE(sk_POLICYINFO_push(policies, any) > 0);

    unsigned char* out = nullptr;
    int n = i2d_CERTIFICATEPOLICIES(policies, &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    CERTIFICATEPOLICIES_free(policies);
    return result;
}

Bytes opensslMappings() {
    POLICY_MAPPINGS* maps = sk_POLICY_MAPPING_new_null();
    REQUIRE(maps != nullptr);
    const char* pairs[2][2] = {{"1.3.6.1.4.1.99999.1", "1.3.6.1.4.1.99999.3"},
                               {"1.3.6.1.4.1.99999.2", "1.3.6.1.4.1.99999.4"}};
    for (auto& pair : pairs) {
        POLICY_MAPPING* m = POLICY_MAPPING_new();
        REQUIRE(m != nullptr);
        ASN1_OBJECT_free(m->issuerDomainPolicy);
        ASN1_OBJECT_free(m->subjectDomainPolicy);
        m->issuerDomainPolicy = oid(pair[0]);
        m->subjectDomainPolicy = oid(pair[1]);
        REQUIRE(sk_POLICY_MAPPING_push(maps, m) > 0);
    }
    unsigned char* out = nullptr;
    int n = ASN1_item_i2d(reinterpret_cast<const ASN1_VALUE*>(maps), &out, ASN1_ITEM_rptr(POLICY_MAPPINGS));
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    sk_POLICY_MAPPING_pop_free(maps, POLICY_MAPPING_free);
    return result;
}

Bytes opensslConstraints() {
    POLICY_CONSTRAINTS* pc = POLICY_CONSTRAINTS_new();
    REQUIRE(pc != nullptr);
    pc->requireExplicitPolicy = ASN1_INTEGER_new();
    pc->inhibitPolicyMapping = ASN1_INTEGER_new();
    REQUIRE(pc->requireExplicitPolicy != nullptr);
    REQUIRE(pc->inhibitPolicyMapping != nullptr);
    REQUIRE(ASN1_INTEGER_set(pc->requireExplicitPolicy, 2) == 1);
    REQUIRE(ASN1_INTEGER_set(pc->inhibitPolicyMapping, 0) == 1);
    unsigned char* out = nullptr;
    int n = ASN1_item_i2d(reinterpret_cast<const ASN1_VALUE*>(pc), &out, ASN1_ITEM_rptr(POLICY_CONSTRAINTS));
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    POLICY_CONSTRAINTS_free(pc);
    return result;
}

Bytes opensslInhibit() {
    ASN1_INTEGER* value = ASN1_INTEGER_new();
    REQUIRE(value != nullptr);
    REQUIRE(ASN1_INTEGER_set(value, 3) == 1);
    unsigned char* out = nullptr;
    int n = i2d_ASN1_INTEGER(value, &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    ASN1_INTEGER_free(value);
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
Bytes seq(std::initializer_list<Bytes> parts) { return tlv(0x30, cat(parts)); }

const Bytes kOid1 = {0x06, 0x03, 0x2B, 0x06, 0x01};
const Bytes kOid2 = {0x06, 0x03, 0x2B, 0x06, 0x02};
const Bytes kQualifierValue = {0x16, 0x01, 0x61};
Bytes qualifier() { return seq({kOid2, kQualifierValue}); }
Bytes policy(std::initializer_list<Bytes> parts) { return seq(parts); }

// Vector kinds: 1 CryptoMalformedInputException, 2 CryptoLimitException.
// Types: 0 certificatePolicies, 1 policyMappings, 2 policyConstraints, 3 inhibitAnyPolicy.
struct Negative {
    int type;
    Bytes data;
    int kind;
};

std::vector<Negative> negativeVectors() {
    std::vector<Negative> v;
    Bytes valid = seq({policy({kOid1, seq({qualifier()})})});
    v.push_back({0, {}, 1});
    v.push_back({0, {0x30, 0x00}, 1});
    Bytes trailing = valid;
    trailing.push_back(0x00);
    v.push_back({0, trailing, 1});
    Bytes truncated = valid;
    truncated.pop_back();
    v.push_back({0, truncated, 1});
    Bytes indefinite = {0x30, 0x80};
    indefinite.insert(indefinite.end(), valid.begin() + 2, valid.end());
    indefinite.push_back(0x00);
    indefinite.push_back(0x00);
    v.push_back({0, indefinite, 1});
    Bytes nonMinimal = {0x30, 0x81, static_cast<unsigned char>(valid.size() - 2)};
    nonMinimal.insert(nonMinimal.end(), valid.begin() + 2, valid.end());
    v.push_back({0, nonMinimal, 1});
    v.push_back({0, seq({{0x31, 0x00}}), 1});                                     // element is not a SEQUENCE
    v.push_back({0, seq({policy({})}), 1});                                       // policy without identifier
    v.push_back({0, seq({policy({{0x04, 0x01, 0x00}})}), 1});                     // identifier is not an OID
    v.push_back({0, seq({policy({{0x06, 0x02, 0x2B, 0x81}})}), 1});               // unterminated OID arc
    v.push_back({0, seq({policy({kOid1, seq({})})}), 1});                         // empty qualifier list
    v.push_back({0, seq({policy({kOid1, {0x31, 0x00}})}), 1});                    // qualifier list is not a SEQUENCE
    v.push_back({0, seq({policy({kOid1, seq({seq({kOid2})})})}), 1});             // qualifier without value
    v.push_back({0, seq({policy({kOid1, seq({seq({kOid2, kQualifierValue, kQualifierValue})})})}), 1});  // two values
    v.push_back({0, seq({policy({kOid1, seq({qualifier()}), kQualifierValue})}), 1});  // data after the list
    v.push_back({0, seq({policy({kOid1, seq({seq({kOid2, {0x1F, 0x01, 0x00}})})})}), 1});  // high tag number below 31
    v.push_back({0, seq({policy({kOid1, seq({seq({kOid2, {0x1F, 0x80, 0x1F, 0x00}})})})}), 1});  // padded tag number
    v.push_back({0, seq({policy({kOid1, seq({seq({kOid2, {0xDF, 0x81}})})})}), 1});  // tag number truncated
    v.push_back({0, seq({policy({kOid1, seq({seq({kOid2, {0xDF, 0x81, 0x81, 0x81, 0x81, 0x01, 0x00}})})})}), 1});  // tag too long
    v.push_back({0, seq({policy({kOid1, seq({seq({kOid2, {0xDF, 0x81, 0x00, 0x05, 0x01}})})})}), 1});  // value truncated after tag
    v.push_back({0, seq({policy({kOid1, seq({seq({kOid2, {0x16, 0x05, 0x61}})})})}), 1});  // value truncated
    v.push_back({0, seq({policy({kOid1, seq({seq({{0x04, 0x00}, kQualifierValue})})})}), 1});  // qualifier id not an OID

    Bytes many;
    const Bytes oneQualifier = qualifier();
    for (int i = 0; i < 65; ++i) many.insert(many.end(), oneQualifier.begin(), oneQualifier.end());
    Bytes manyList = {0x30, 0x82, static_cast<unsigned char>(many.size() >> 8), static_cast<unsigned char>(many.size() & 255)};
    manyList.insert(manyList.end(), many.begin(), many.end());
    Bytes manyPolicy = cat({kOid1, manyList});
    Bytes manyOuter = {0x30, 0x82, static_cast<unsigned char>(manyPolicy.size() >> 8), static_cast<unsigned char>(manyPolicy.size() & 255)};
    manyOuter.insert(manyOuter.end(), manyPolicy.begin(), manyPolicy.end());
    Bytes top = {0x30, 0x82, static_cast<unsigned char>(manyOuter.size() >> 8), static_cast<unsigned char>(manyOuter.size() & 255)};
    top.insert(top.end(), manyOuter.begin(), manyOuter.end());
    v.push_back({0, top, 2});                                                     // 65 qualifiers

    v.push_back({1, {}, 1});
    v.push_back({1, {0x30, 0x00}, 1});
    v.push_back({1, seq({seq({kOid1})}), 1});                                     // mapping with one OID
    v.push_back({1, seq({seq({kOid1, kOid2, kOid1})}), 1});                       // mapping with three OIDs
    v.push_back({1, seq({seq({kOid1, {0x04, 0x01, 0x00}})}), 1});                 // not an OID
    v.push_back({1, seq({kOid1}), 1});                                            // element is not a SEQUENCE
    v.push_back({1, cat({seq({seq({kOid1, kOid2})}), {0x00}}), 1});               // trailing data

    v.push_back({2, {}, 1});
    v.push_back({2, {0x30, 0x00}, 1});                                            // no field
    v.push_back({2, seq({{0x82, 0x01, 0x00}}), 1});                               // unknown field
    v.push_back({2, seq({{0x81, 0x01, 0x01}, {0x80, 0x01, 0x01}}), 1});           // wrong order
    v.push_back({2, seq({{0x80, 0x01, 0x01}, {0x80, 0x01, 0x02}}), 1});           // duplicated field
    v.push_back({2, seq({{0x80, 0x01, 0xFF}}), 1});                               // negative
    v.push_back({2, seq({{0x80, 0x02, 0x00, 0x01}}), 1});                         // non-minimal integer
    v.push_back({2, seq({{0x80, 0x00}}), 1});                                     // empty integer
    v.push_back({2, seq({{0x02, 0x01, 0x01}}), 1});                               // universal INTEGER, not implicit
    v.push_back({2, seq({{0xA0, 0x01, 0x01}}), 1});                               // constructed
    v.push_back({2, seq({{0x80, 0x05, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}}), 2});       // above 2^31 - 1
    v.push_back({2, seq({{0x81, 0x06, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00}}), 2}); // too many octets

    v.push_back({3, {}, 1});
    v.push_back({3, {0x04, 0x01, 0x01}, 1});                                      // wrong tag
    v.push_back({3, {0x02, 0x00}, 1});                                            // empty
    v.push_back({3, {0x02, 0x01, 0xFF}, 1});                                      // negative
    v.push_back({3, {0x02, 0x02, 0x00, 0x01}, 1});                                // non-minimal
    v.push_back({3, {0x02, 0x01, 0x01, 0x00}, 1});                                // trailing data
    v.push_back({3, {0x02, 0x03, 0x01}, 1});                                      // truncated
    v.push_back({3, {0x02, 0x05, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}, 2});              // above 2^31 - 1
    return v;
}

std::string testSource(const KeyPtr& caKey) {
    std::string source;
    source += kBytesBody("caKeyDer", privateDer(caKey.get()));
    source += kBytesBody("opensslPolicies", opensslPolicies());
    source += kBytesBody("opensslMappings", opensslMappings());
    source += kBytesBody("opensslConstraints", opensslConstraints());
    source += kBytesBody("opensslInhibit", opensslInhibit());

    auto vectors = negativeVectors();
    for (size_t i = 0; i < vectors.size(); ++i) source += kBytesBody("negative" + std::to_string(i), vectors[i].data);
    source += "    negativeCount() : int { return " + std::to_string(vectors.size()) + "; }\n";
    source += "    negative(index: int) : unsigned byte[]! {\n";
    for (size_t i = 0; i < vectors.size(); ++i) {
        source += "        if (index == " + std::to_string(i) + ") return negative" + std::to_string(i) + "();\n";
    }
    source += "        return new unsigned byte[0u];\n    }\n";
    source += "    negativeType(index: int) : int {\n";
    for (size_t i = 0; i < vectors.size(); ++i) {
        source += "        if (index == " + std::to_string(i) + ") return " + std::to_string(vectors[i].type) + ";\n";
    }
    source += "        return -1;\n    }\n";
    source += "    negativeKind(index: int) : int {\n";
    for (size_t i = 0; i < vectors.size(); ++i) {
        source += "        if (index == " + std::to_string(i) + ") return " + std::to_string(vectors[i].kind) + ";\n";
    }
    source += "        return 0;\n    }\n";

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
        names.commonName(String("policies.example.org"));
        subject: X509Name! = names.build();
        builder.subject(subject);
        builder.validity(instant(1700000000L), instant(2000000000L));
        builder.endEntity();
        value: X509KeyUsage = X509KeyUsage::none();
        builder.keyUsage(value.with(X509KeyUsageBit::DigitalSignature));
        builder.serial(oneByte(7u));
        return builder;
    }
    unknownValue() : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[3u];
        out[0u] = 4; out[1u] = 1; out[2u] = 5;
        return out;
    }
    // Private-class tag numbers 128 (DF 81 00), 31 (DF 1F) and a 5-octet tag (DF 81 80 80 00).
    highTagValue(kind: int) : unsigned byte[]! {
        if (kind == 0) {
            a: unsigned byte[]! = new unsigned byte[5u];
            a[0u] = 223; a[1u] = 129; a[2u] = 0; a[3u] = 1; a[4u] = 5;
            return a;
        }
        if (kind == 1) {
            b: unsigned byte[]! = new unsigned byte[4u];
            b[0u] = 223; b[1u] = 31; b[2u] = 1; b[3u] = 5;
            return b;
        }
        c: unsigned byte[]! = new unsigned byte[7u];
        c[0u] = 223; c[1u] = 129; c[2u] = 128; c[3u] = 128; c[4u] = 0; c[5u] = 1; c[6u] = 5;
        return c;
    }
    // 1 valid high-tag-number qualifier values round-trip byte for byte through builder, parser and accessors,
    // 2 the builder refuses non-minimal, truncated and over-long tag forms and stays unchanged
    highTagTest() : int {
        result: int = 0;
        try {
            builder: X509CertificatePoliciesBuilder;
            builder.addPolicy(String("1.3.6.1.4.1.99999.1"));
            builder.addQualifier(String("1.3.6.1.4.1.99999.9"), highTagValue(0));
            builder.addQualifier(String("1.3.6.1.4.1.99999.9"), highTagValue(1));
            builder.addQualifier(String("1.3.6.1.4.1.99999.9"), highTagValue(2));
            info: X509CertificatePolicies! = builder.build();
            reparsed: X509CertificatePolicies! = X509CertificatePolicies::parse(info.der());
            if (info.qualifierCount(0u) == 3u && same(info.qualifierValueDer(0u, 0u), highTagValue(0)) &&
                same(info.qualifierValueDer(0u, 1u), highTagValue(1)) && same(info.qualifierValueDer(0u, 2u), highTagValue(2)) &&
                reparsed.sameEncodingAs(info) && same(reparsed.qualifierValueDer(0u, 2u), highTagValue(2))) result = result | 1;

            refused: int = 0;
            bad: unsigned byte[]! = new unsigned byte[4u];
            bad[0u] = 31; bad[1u] = 1; bad[2u] = 1; bad[3u] = 5;
            try { builder.addQualifier(String("1.2.3"), bad); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            padded: unsigned byte[]! = new unsigned byte[5u];
            padded[0u] = 31; padded[1u] = 128; padded[2u] = 31; padded[3u] = 1; padded[4u] = 5;
            try { builder.addQualifier(String("1.2.3"), padded); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            cut: unsigned byte[]! = new unsigned byte[2u];
            cut[0u] = 223; cut[1u] = 129;
            try { builder.addQualifier(String("1.2.3"), cut); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            overlong: unsigned byte[]! = new unsigned byte[8u];
            overlong[0u] = 223; overlong[1u] = 129; overlong[2u] = 129; overlong[3u] = 129; overlong[4u] = 129; overlong[5u] = 1; overlong[6u] = 1; overlong[7u] = 5;
            try { builder.addQualifier(String("1.2.3"), overlong); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            after: X509CertificatePolicies! = builder.build();
            if (refused == 4 && after.sameEncodingAs(info)) result = result | 2;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
    // Same content as the OpenSSL value: CPS and unknown qualifier on a policy, then anyPolicy.
    matchingPolicies() : X509CertificatePolicies! throws(CryptoException) {
        builder: X509CertificatePoliciesBuilder;
        builder.addPolicy(String("1.3.6.1.4.1.99999.1"));
        builder.addCpsQualifier(String("http://cps.example.org"));
        builder.addQualifier(String("1.3.6.1.4.1.99999.9"), unknownValue());
        builder.addPolicy(String("2.5.29.32.0"));
        return builder.build();
    }
    richPolicies() : X509CertificatePolicies! throws(CryptoException) {
        builder: X509CertificatePoliciesBuilder;
        builder.addPolicy(String("1.3.6.1.4.1.99999.1"));
        builder.addCpsQualifier(String("http://cps.example.org"));
        builder.addUserNoticeText(String("Notice"));
        builder.addQualifier(String("1.3.6.1.4.1.99999.9"), unknownValue());
        builder.addPolicy(String("2.5.29.32.0"));
        builder.addPolicy(String("1.3.6.1.4.1.99999.2"));
        return builder.build();
    }
    mappings() : X509PolicyMappings! throws(CryptoException) {
        builder: X509PolicyMappingsBuilder;
        builder.add(String("1.3.6.1.4.1.99999.1"), String("1.3.6.1.4.1.99999.3"));
        builder.add(String("1.3.6.1.4.1.99999.2"), String("1.3.6.1.4.1.99999.4"));
        return builder.build();
    }
    constraints() : X509PolicyConstraints! throws(CryptoException) {
        builder: X509PolicyConstraintsBuilder;
        builder.requireExplicitPolicy(2L);
        builder.inhibitPolicyMapping(0L);
        return builder.build();
    }
    policyCertificate() : X509Certificate! throws(CryptoException) {
        key: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
        builder: X509CertificateBuilder! = leafBuilder();
        policies: X509CertificatePolicies! = richPolicies();
        maps: X509PolicyMappings! = mappings();
        pc: X509PolicyConstraints! = constraints();
        inhibit: X509InhibitAnyPolicy! = X509InhibitAnyPolicy::of(3L);
        X509PolicyExtensions::addCertificatePolicies(builder, policies, false);
        X509PolicyExtensions::addPolicyMappings(builder, maps, true);
        X509PolicyExtensions::addPolicyConstraints(builder, pc, true);
        X509PolicyExtensions::addInhibitAnyPolicy(builder, inhibit, true);
        return builder.selfSignEdDsa(key);
    }
    interopByte(index: unsigned int) : int {
        try {
            cert: X509Certificate! = policyCertificate();
            der: unsigned byte[]! = cert.der();
            if (index == 4294967295u) return (int) der.size;
            if (index >= der.size) return -2;
            return (int) der[index];
        } catch (e: CryptoException&) {
            return -1;
        }
    }

    // 1 policies and qualifiers are exposed unchanged (unknown OIDs and exact value DER), 2 lookups,
    // 4 reparse is identical, 8 builder refusals leave it unchanged, 16 builder limits
    policiesTest() : int {
        result: int = 0;
        try {
            info: X509CertificatePolicies! = richPolicies();
            if (info.size() == 3u && info.policyOid(0u) == String("1.3.6.1.4.1.99999.1") &&
                info.policyOid(1u) == String("2.5.29.32.0") && info.qualifierCount(0u) == 3u &&
                info.qualifierCount(1u) == 0u && info.qualifierOid(0u, 0u) == String("1.3.6.1.5.5.7.2.1") &&
                info.cpsUri(0u, 0u) == String("http://cps.example.org") &&
                info.qualifierOid(0u, 1u) == String("1.3.6.1.5.5.7.2.2") &&
                info.qualifierOid(0u, 2u) == String("1.3.6.1.4.1.99999.9") &&
                same(info.qualifierValueDer(0u, 2u), unknownValue()) &&
                info.qualifierDer(0u, 2u).size == 16u && info.policyOidDer(0u).size == 11u) result = result | 1;
            if (info.hasPolicy(String("1.3.6.1.4.1.99999.2")) && info.hasAnyPolicy() &&
                !info.hasPolicy(String("1.2.3.4")) && info.indexOfPolicy(String("2.5.29.32.0"), 2u) == -1) result = result | 2;
            reparsed: X509CertificatePolicies! = X509CertificatePolicies::parse(info.der());
            if (reparsed.sameEncodingAs(info) && same(reparsed.qualifierDer(0u, 1u), info.qualifierDer(0u, 1u))) result = result | 4;

            builder: X509CertificatePoliciesBuilder;
            refused: int = 0;
            try { builder.addQualifier(String("1.2.3"), unknownValue()); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { builder.addPolicy(String("not an oid")); } catch (e: CryptoException&) { refused = refused + 1; }
            try { builder.build(); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            builder.addPolicy(String("1.2.3"));
            try { builder.addQualifier(String("1.2.3"), oneByte(5u)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { builder.addQualifier(String("1.2.3"), new unsigned byte[0u]); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { builder.addCpsQualifier(String("")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            built: X509CertificatePolicies! = builder.build();
            if (refused == 6 && builder.size() == 1u && built.size() == 1u && built.qualifierCount(0u) == 0u) result = result | 8;

            filled: X509CertificatePoliciesBuilder;
            i: unsigned int = 0u;
            while (i < 1024u) { filled.addPolicy(String("1.2.3")); i = i + 1u; }
            limited: bool = false;
            try { filled.addPolicy(String("1.2.3")); } catch (e: CryptoLimitException&) { limited = true; }
            quals: X509CertificatePoliciesBuilder;
            quals.addPolicy(String("1.2.3"));
            j: unsigned int = 0u;
            while (j < 64u) { quals.addQualifier(String("1.2.4"), unknownValue()); j = j + 1u; }
            qualifierLimited: bool = false;
            try { quals.addQualifier(String("1.2.4"), unknownValue()); } catch (e: CryptoLimitException&) { qualifierLimited = true; }
            qualsBuilt: X509CertificatePolicies! = quals.build();
            if (filled.size() == 1024u && limited && qualifierLimited && qualsBuilt.qualifierCount(0u) == 64u) result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 mappings are exposed, 2 anyPolicy and empty builders are refused by the builder but preserved by
    // the parser, 4 constraints, 8 inhibitAnyPolicy, 16 skip counts at the limits
    metadataTest() : int {
        result: int = 0;
        try {
            maps: X509PolicyMappings! = mappings();
            if (maps.size() == 2u && maps.issuerDomainPolicy(1u) == String("1.3.6.1.4.1.99999.2") &&
                maps.subjectDomainPolicy(1u) == String("1.3.6.1.4.1.99999.4") &&
                maps.hasMapping(String("1.3.6.1.4.1.99999.1"), String("1.3.6.1.4.1.99999.3")) &&
                !maps.hasMapping(String("1.3.6.1.4.1.99999.1"), String("1.3.6.1.4.1.99999.4")) &&
                maps.mappingDer(0u).size == 24u) result = result | 1;

            builder: X509PolicyMappingsBuilder;
            refused: int = 0;
            try { builder.add(String("2.5.29.32.0"), String("1.2.3")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { builder.add(String("1.2.3"), String("2.5.29.32.0")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { builder.build(); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            emptyConstraints: X509PolicyConstraintsBuilder;
            try { emptyConstraints.build(); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            preserved: X509PolicyMappings! = X509PolicyMappings::parse(anyMapping());
            if (refused == 4 && builder.size() == 0u && preserved.issuerDomainPolicy(0u) == String("2.5.29.32.0")) result = result | 2;

            pc: X509PolicyConstraints! = constraints();
            onlyInhibit: X509PolicyConstraintsBuilder;
            onlyInhibit.inhibitPolicyMapping(7L);
            partial: X509PolicyConstraints! = onlyInhibit.build();
            again: X509PolicyConstraints! = onlyInhibit.build();
            if (pc.hasRequireExplicitPolicy() && pc.requireExplicitPolicy() == 2L && pc.hasInhibitPolicyMapping() &&
                pc.inhibitPolicyMapping() == 0L && !partial.hasRequireExplicitPolicy() && partial.inhibitPolicyMapping() == 7L &&
                same(partial.der(), again.der())) result = result | 4;
            missing: bool = false;
            try { partial.requireExplicitPolicy(); } catch (e: CryptoInvalidInputException&) { missing = true; }

            inhibit: X509InhibitAnyPolicy! = X509InhibitAnyPolicy::of(3L);
            if (missing && inhibit.skipCerts() == 3L && inhibit.der().size == 3u) result = result | 8;

            top: X509InhibitAnyPolicy! = X509InhibitAnyPolicy::of(2147483647L);
            wide: X509InhibitAnyPolicy! = X509InhibitAnyPolicy::of(128L);
            bad: int = 0;
            try { X509InhibitAnyPolicy::of(-1L); } catch (e: CryptoInvalidInputException&) { bad = bad + 1; }
            try { X509InhibitAnyPolicy::of(2147483648L); } catch (e: CryptoInvalidInputException&) { bad = bad + 1; }
            try { onlyInhibit.requireExplicitPolicy(-1L); } catch (e: CryptoInvalidInputException&) { bad = bad + 1; }
            reparsed: X509InhibitAnyPolicy! = X509InhibitAnyPolicy::parse(top.der());
            if (bad == 3 && top.skipCerts() == 2147483647L && wide.skipCerts() == 128L && wide.der().size == 4u &&
                reparsed.sameEncodingAs(top)) result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
    anyMapping() : unsigned byte[]! {
        raw: unsigned byte[]! = new unsigned byte[14u];
        raw[0u] = 48; raw[1u] = 12; raw[2u] = 48; raw[3u] = 10;
        raw[4u] = 6; raw[5u] = 4; raw[6u] = 85; raw[7u] = 29; raw[8u] = 32; raw[9u] = 0;
        raw[10u] = 6; raw[11u] = 2; raw[12u] = 42; raw[13u] = 3;
        return raw;
    }

    // 1 certificate carries the raw extensions and typed values, 2 raw bytes equal the encoded values
    // and criticality is the one requested, 4 absent extensions, 8 a second installation is refused
    // 16 opaque addExtension still works for the same OIDs
    certificateTest() : int {
        result: int = 0;
        try {
            cert: X509Certificate! = policyCertificate();
            policies: X509CertificatePolicies! = richPolicies();
            loaded: X509CertificatePolicies! = X509PolicyExtensions::certificatePolicies(cert);
            loadedMaps: X509PolicyMappings! = X509PolicyExtensions::policyMappings(cert);
            loadedConstraints: X509PolicyConstraints! = X509PolicyExtensions::policyConstraints(cert);
            loadedInhibit: X509InhibitAnyPolicy! = X509PolicyExtensions::inhibitAnyPolicy(cert);
            if (loaded.sameEncodingAs(policies) && loadedMaps.sameEncodingAs(mappings()) &&
                loadedConstraints.sameEncodingAs(constraints()) && loadedInhibit.skipCerts() == 3L &&
                X509PolicyExtensions::hasCertificatePolicies(cert) && X509PolicyExtensions::hasInhibitAnyPolicy(cert)) result = result | 1;

            index: int = cert.indexOfExtension(X509PolicyExtensions::certificatePoliciesOid());
            if (index >= 0 && same(cert.extensionValue((unsigned int) index), policies.der()) &&
                !X509PolicyExtensions::isCertificatePoliciesCritical(cert) && X509PolicyExtensions::isPolicyMappingsCritical(cert) &&
                X509PolicyExtensions::isPolicyConstraintsCritical(cert) && X509PolicyExtensions::isInhibitAnyPolicyCritical(cert)) result = result | 2;

            key: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
            plainBuilder: X509CertificateBuilder! = leafBuilder();
            plain: X509Certificate! = plainBuilder.selfSignEdDsa(key);
            missing: int = 0;
            try { X509PolicyExtensions::certificatePolicies(plain); } catch (e: CryptoInvalidInputException&) { missing = missing + 1; }
            try { X509PolicyExtensions::isInhibitAnyPolicyCritical(plain); } catch (e: CryptoInvalidInputException&) { missing = missing + 1; }
            if (!X509PolicyExtensions::hasPolicyMappings(plain) && !X509PolicyExtensions::hasPolicyConstraints(plain) && missing == 2) result = result | 4;

            twice: X509CertificateBuilder! = leafBuilder();
            one: X509InhibitAnyPolicy! = X509InhibitAnyPolicy::of(1L);
            two: X509InhibitAnyPolicy! = X509InhibitAnyPolicy::of(2L);
            X509PolicyExtensions::addInhibitAnyPolicy(twice, one, true);
            duplicate: bool = false;
            try { X509PolicyExtensions::addInhibitAnyPolicy(twice, two, true); } catch (e: CryptoInvalidInputException&) { duplicate = true; }
            issued: X509Certificate! = twice.selfSignEdDsa(key);
            if (duplicate && X509PolicyExtensions::inhibitAnyPolicy(issued).skipCerts() == 1L) result = result | 8;

            raw: X509CertificateBuilder! = leafBuilder();
            raw.addExtension(String("2.5.29.32"), false, policies.der());
            rawCert: X509Certificate! = raw.selfSignEdDsa(key);
            if (X509PolicyExtensions::certificatePolicies(rawCert).sameEncodingAs(policies)) result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 OpenSSL-written certificatePolicies is decoded with exact DER, 2 and equals the K builder output,
    // 4 mappings, 8 constraints, 16 inhibitAnyPolicy: parsed and byte-identical to the K encoding
    opensslTest() : int {
        result: int = 0;
        try {
            data: unsigned byte[]! = opensslPolicies();
            info: X509CertificatePolicies! = X509CertificatePolicies::parse(data);
            if (info.size() == 2u && info.qualifierCount(0u) == 2u && info.cpsUri(0u, 0u) == String("http://cps.example.org") &&
                info.qualifierOid(0u, 1u) == String("1.3.6.1.4.1.99999.9") && same(info.der(), data)) result = result | 1;
            if (same(matchingPolicies().der(), data)) result = result | 2;
            maps: X509PolicyMappings! = X509PolicyMappings::parse(opensslMappings());
            if (maps.size() == 2u && same(maps.der(), mappings().der())) result = result | 4;
            pc: X509PolicyConstraints! = X509PolicyConstraints::parse(opensslConstraints());
            if (pc.requireExplicitPolicy() == 2L && pc.inhibitPolicyMapping() == 0L && same(pc.der(), constraints().der())) result = result | 8;
            inhibit: X509InhibitAnyPolicy! = X509InhibitAnyPolicy::parse(opensslInhibit());
            if (inhibit.skipCerts() == 3L && same(inhibit.der(), X509InhibitAnyPolicy::of(3L).der())) result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Number of vectors refused with the expected exception class.
    negativeTest() : int {
        rejected: int = 0;
        i: int = 0;
        try {
            while (i < negativeCount()) {
                data: unsigned byte[]! = negative(i);
                kind: int = negativeKind(i);
                type: int = negativeType(i);
                try {
                    if (type == 0) X509CertificatePolicies::parse(data);
                    else if (type == 1) X509PolicyMappings::parse(data);
                    else if (type == 2) X509PolicyConstraints::parse(data);
                    else X509InhibitAnyPolicy::parse(data);
                } catch (e: CryptoMalformedInputException&) {
                    if (kind == 1) rejected = rejected + 1;
                } catch (e: CryptoLimitException&) {
                    if (kind == 2) rejected = rejected + 1;
                }
                i = i + 1;
            }
        } catch (x: CryptoException&) {
            return -1;
        }
        return rejected;
    }
)K";

    return "    module __x509_certificate_policies_test__;\n    import k::crypto;\n" + source + body;
}

struct Harness {
    KeyPtr key = generateEd25519();
    std::unique_ptr<k::model::gen::jit> jit;
    Harness() {
        static const std::string source = testSource(key);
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

std::string objectText(const ASN1_OBJECT* o) {
    char text[64];
    REQUIRE(OBJ_obj2txt(text, sizeof text, o, 1) > 0);
    return text;
}

}  // namespace

TEST_CASE("X.509 certificate policies keep unknown OIDs and exact qualifier DER",
          "[crypto][x509][policies]") {
    CHECK(run("policiesTest") == 31);
}

TEST_CASE("X.509 certificate policies preserve high-tag-number qualifier values",
          "[crypto][x509][policies]") {
    CHECK(run("highTagTest") == 3);
}

TEST_CASE("X.509 policy mappings, constraints and inhibitAnyPolicy are typed metadata",
          "[crypto][x509][policies]") {
    CHECK(run("metadataTest") == 31);
}

TEST_CASE("X.509 policy extensions are installed and read through raw extensions",
          "[crypto][x509][policies]") {
    CHECK(run("certificateTest") == 31);
}

TEST_CASE("X.509 policy extensions match values written by OpenSSL",
          "[crypto][x509][policies][interop]") {
    CHECK(run("opensslTest") == 31);
}

TEST_CASE("X.509 policy extensions refuse malformed and oversized values",
          "[crypto][x509][policies][rejection]") {
    CHECK(run("negativeTest") == static_cast<int>(negativeVectors().size()));
}

TEST_CASE("X.509 certificates built with policy extensions are read back by OpenSSL",
          "[crypto][x509][policies][interop]") {
    CertPtr cert = interopCertificate();

    int critical = -2;
    auto* policies = static_cast<CERTIFICATEPOLICIES*>(
        X509_get_ext_d2i(cert.get(), NID_certificate_policies, &critical, nullptr));
    REQUIRE(policies != nullptr);
    CHECK(critical == 0);
    REQUIRE(sk_POLICYINFO_num(policies) == 3);
    POLICYINFO* first = sk_POLICYINFO_value(policies, 0);
    CHECK(objectText(first->policyid) == "1.3.6.1.4.1.99999.1");
    REQUIRE(first->qualifiers != nullptr);
    REQUIRE(sk_POLICYQUALINFO_num(first->qualifiers) == 3);
    POLICYQUALINFO* cps = sk_POLICYQUALINFO_value(first->qualifiers, 0);
    CHECK(OBJ_obj2nid(cps->pqualid) == NID_id_qt_cps);
    CHECK(std::string(reinterpret_cast<const char*>(ASN1_STRING_get0_data(cps->d.cpsuri)),
                      static_cast<size_t>(ASN1_STRING_length(cps->d.cpsuri))) == "http://cps.example.org");
    POLICYQUALINFO* notice = sk_POLICYQUALINFO_value(first->qualifiers, 1);
    CHECK(OBJ_obj2nid(notice->pqualid) == NID_id_qt_unotice);
    REQUIRE(notice->d.usernotice != nullptr);
    REQUIRE(notice->d.usernotice->exptext != nullptr);
    CHECK(std::string(reinterpret_cast<const char*>(ASN1_STRING_get0_data(notice->d.usernotice->exptext)),
                      static_cast<size_t>(ASN1_STRING_length(notice->d.usernotice->exptext))) == "Notice");
    POLICYQUALINFO* unknown = sk_POLICYQUALINFO_value(first->qualifiers, 2);
    CHECK(objectText(unknown->pqualid) == "1.3.6.1.4.1.99999.9");
    REQUIRE(unknown->d.other != nullptr);
    CHECK(unknown->d.other->type == V_ASN1_OCTET_STRING);
    CHECK(objectText(sk_POLICYINFO_value(policies, 1)->policyid) == "2.5.29.32.0");
    CHECK(objectText(sk_POLICYINFO_value(policies, 2)->policyid) == "1.3.6.1.4.1.99999.2");
    CERTIFICATEPOLICIES_free(policies);

    critical = -2;
    auto* maps = static_cast<POLICY_MAPPINGS*>(X509_get_ext_d2i(cert.get(), NID_policy_mappings, &critical, nullptr));
    REQUIRE(maps != nullptr);
    CHECK(critical == 1);
    REQUIRE(sk_POLICY_MAPPING_num(maps) == 2);
    CHECK(objectText(sk_POLICY_MAPPING_value(maps, 1)->issuerDomainPolicy) == "1.3.6.1.4.1.99999.2");
    CHECK(objectText(sk_POLICY_MAPPING_value(maps, 1)->subjectDomainPolicy) == "1.3.6.1.4.1.99999.4");
    sk_POLICY_MAPPING_pop_free(maps, POLICY_MAPPING_free);

    critical = -2;
    auto* constraints = static_cast<POLICY_CONSTRAINTS*>(
        X509_get_ext_d2i(cert.get(), NID_policy_constraints, &critical, nullptr));
    REQUIRE(constraints != nullptr);
    CHECK(critical == 1);
    REQUIRE(constraints->requireExplicitPolicy != nullptr);
    REQUIRE(constraints->inhibitPolicyMapping != nullptr);
    CHECK(ASN1_INTEGER_get(constraints->requireExplicitPolicy) == 2);
    CHECK(ASN1_INTEGER_get(constraints->inhibitPolicyMapping) == 0);
    POLICY_CONSTRAINTS_free(constraints);

    critical = -2;
    auto* inhibit = static_cast<ASN1_INTEGER*>(
        X509_get_ext_d2i(cert.get(), NID_inhibit_any_policy, &critical, nullptr));
    REQUIRE(inhibit != nullptr);
    CHECK(critical == 1);
    CHECK(ASN1_INTEGER_get(inhibit) == 3);
    ASN1_INTEGER_free(inhibit);
}
