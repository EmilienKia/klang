/*
 * K Language crypto X.509 authority/subject information access integration tests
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

void addDescription(AUTHORITY_INFO_ACCESS* aia, const char* methodOid, int type, const char* text) {
    ACCESS_DESCRIPTION* ad = ACCESS_DESCRIPTION_new();
    REQUIRE(ad != nullptr);
    ASN1_OBJECT_free(ad->method);
    ad->method = OBJ_txt2obj(methodOid, 1);
    REQUIRE(ad->method != nullptr);
    GENERAL_NAME_free(ad->location);
    ad->location = GENERAL_NAME_new();
    REQUIRE(ad->location != nullptr);
    ASN1_IA5STRING* value = ASN1_IA5STRING_new();
    REQUIRE(value != nullptr);
    REQUIRE(ASN1_STRING_set(value, text, -1) == 1);
    ad->location->type = type;
    ad->location->d.ia5 = value;
    REQUIRE(sk_ACCESS_DESCRIPTION_push(aia, ad) > 0);
}

// An AuthorityInfoAccessSyntax value written by OpenSSL, with an unknown access method.
Bytes opensslInfoAccess() {
    AUTHORITY_INFO_ACCESS* aia = sk_ACCESS_DESCRIPTION_new_null();
    REQUIRE(aia != nullptr);
    addDescription(aia, "1.3.6.1.5.5.7.48.1", GEN_URI, "http://ocsp.example.org");
    addDescription(aia, "1.3.6.1.5.5.7.48.2", GEN_URI, "http://ca.example.org/ca.der");
    addDescription(aia, "1.3.6.1.4.1.99999.7", GEN_DNS, "unknown.example.org");
    unsigned char* out = nullptr;
    int n = i2d_AUTHORITY_INFO_ACCESS(aia, &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    AUTHORITY_INFO_ACCESS_free(aia);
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

// One description: SEQUENCE { OID 1.3.6.1.5.5.7.48.1, [6] "a" }, wrapped in a SEQUENCE OF.
const Bytes kOid = {0x06, 0x08, 0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x30, 0x01};
Bytes description(const Bytes& oid, const Bytes& location) {
    Bytes content = oid;
    content.insert(content.end(), location.begin(), location.end());
    Bytes out = {0x30, static_cast<unsigned char>(content.size())};
    out.insert(out.end(), content.begin(), content.end());
    return out;
}
Bytes sequence(const Bytes& content) {
    REQUIRE(content.size() < 128);
    Bytes out = {0x30, static_cast<unsigned char>(content.size())};
    out.insert(out.end(), content.begin(), content.end());
    return out;
}
const Bytes kUri = {0x86, 0x01, 0x61};

// Vectors that must be refused; kind 1 is CryptoMalformedInputException, 2 CryptoLimitException.
std::vector<std::pair<Bytes, int>> negativeVectors() {
    std::vector<std::pair<Bytes, int>> v;
    v.push_back({{}, 1});                                          // empty input
    v.push_back({{0x30, 0x00}, 1});                                // empty SEQUENCE OF
    Bytes valid = sequence(description(kOid, kUri));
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
    v.push_back({sequence(description({0x04, 0x01, 0x00}, kUri)), 1});  // method is not an OID
    v.push_back({sequence(description({0x06, 0x00}, kUri)), 1});   // empty OID
    v.push_back({sequence(description({0x06, 0x02, 0x2B, 0x81}, kUri)), 1});  // unterminated OID arc
    v.push_back({sequence(description(kOid, {0x16, 0x01, 0x61})), 1});  // location is universal, not a GeneralName
    v.push_back({sequence(description(kOid, {0x89, 0x01, 0x61})), 1});  // GeneralName tag number 9
    v.push_back({sequence(description(kOid, {0xA6, 0x00})), 1});   // URI must be primitive
    v.push_back({sequence(description(kOid, {0x86, 0x01})), 1});   // location content truncated
    Bytes extra = description(kOid, kUri);
    extra.push_back(0x05);
    extra.push_back(0x00);
    extra[1] = static_cast<unsigned char>(extra[1] + 2);
    v.push_back({sequence(extra), 1});                             // extra element in the description
    v.push_back({sequence({0x30, 0x03, 0x06, 0x01, 0x2B}), 1});    // description without location
    return v;
}

std::string testSource(const KeyPtr& caKey, const Bytes& openssl) {
    std::string source;
    source += kBytesBody("caKeyDer", privateDer(caKey.get()));
    source += kBytesBody("opensslValue", openssl);

    auto vectors = negativeVectors();
    for (size_t i = 0; i < vectors.size(); ++i) source += kBytesBody("negative" + std::to_string(i), vectors[i].first);
    source += "    negativeCount() : int { return " + std::to_string(vectors.size()) + "; }\n";
    source += "    negative(index: int) : unsigned byte[]! {\n";
    for (size_t i = 0; i < vectors.size(); ++i) {
        source += "        if (index == " + std::to_string(i) + ") return negative" + std::to_string(i) + "();\n";
    }
    source += "        return new unsigned byte[0u];\n    }\n";
    source += "    negativeKind(index: int) : int {\n";
    for (size_t i = 0; i < vectors.size(); ++i) {
        source += "        if (index == " + std::to_string(i) + ") return " + std::to_string(vectors[i].second) + ";\n";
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
    nullDer() : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[2u];
        out[0u] = 5;
        out[1u] = 0;
        return out;
    }
    leafBuilder() : X509CertificateBuilder! throws(CryptoException) {
        builder: X509CertificateBuilder! = new X509CertificateBuilder();
        names: X509NameBuilder;
        names.commonName(String("info-access.example.org"));
        subject: X509Name! = names.build();
        builder.subject(subject);
        builder.validity(instant(1700000000L), instant(2000000000L));
        builder.endEntity();
        value: X509KeyUsage = X509KeyUsage::none();
        builder.keyUsage(value.with(X509KeyUsageBit::DigitalSignature));
        builder.serial(oneByte(7u));
        return builder;
    }
    sameAsBuilt(a: const X509InfoAccess&, builder: X509InfoAccessBuilder&) : bool throws(CryptoException) {
        b: X509InfoAccess! = builder.build();
        return a.sameEncodingAs(b);
    }
    sizeOfBuilt(builder: X509InfoAccessBuilder&) : unsigned int throws(CryptoException) {
        built: X509InfoAccess! = builder.build();
        return built.size();
    }
    directory() : X509Name! throws(CryptoException) {
        names: X509NameBuilder;
        names.organization(String("Example"));
        names.commonName(String("Repository"));
        return names.build();
    }
    directoryMatches(info: const X509InfoAccess&, expected: const X509Name&) : bool throws(CryptoException) {
        names: X509GeneralNames! = info.locationNames(6u);
        name: X509Name! = names.directoryName(0u);
        return name.sameEncodingAs(expected);
    }
    authorityInfo() : X509InfoAccess! throws(CryptoException) {
        builder: X509InfoAccessBuilder;
        builder.addOcsp(String("http://ocsp.example.org"));
        builder.addCaIssuers(String("http://ca.example.org/ca.der"));
        builder.addDns(String("1.3.6.1.4.1.99999.7"), String("unknown.example.org"));
        return builder.build();
    }
    subjectInfo() : X509InfoAccess! throws(CryptoException) {
        builder: X509InfoAccessBuilder;
        builder.addCaRepository(String("ldap://repo.example.org/o=Example"));
        builder.addTimeStamping(String("http://tsa.example.org"));
        return builder.build();
    }
    infoCertificate() : X509Certificate! throws(CryptoException) {
        key: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
        builder: X509CertificateBuilder! = leafBuilder();
        authority: X509InfoAccess! = authorityInfo();
        subjectInfoValue: X509InfoAccess! = subjectInfo();
        X509InfoAccessExtensions::addAuthorityInfoAccess(builder, authority);
        X509InfoAccessExtensions::addSubjectInfoAccess(builder, subjectInfoValue);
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

    // 1 every GeneralName kind and an unknown method round-trip and are exposed unchanged, 2 builder
    // refusals leave it unchanged and the 1024 limit applies, 4 builds are deterministic and reparse
    // identically, 8 method and URI lookups
    buildTest() : int {
        result: int = 0;
        try {
            builder: X509InfoAccessBuilder;
            dn: X509Name! = directory();
            builder.addOcsp(String("http://ocsp.example.org"));
            builder.addUri(String("1.3.6.1.4.1.99999.1"), String("ftp://unknown.example.org/x"));
            builder.addDns(String("1.3.6.1.4.1.99999.2"), String("host.example.org"));
            builder.addEmail(String("1.3.6.1.4.1.99999.3"), String("ca@example.org"));
            builder.addIp(String("1.3.6.1.4.1.99999.4"), String("192.0.2.9"));
            builder.addRegisteredId(String("1.3.6.1.4.1.99999.5"), String("1.2.3.4"));
            builder.addDirectoryName(String("1.3.6.1.4.1.99999.6"), dn);
            builder.addOtherName(String("1.3.6.1.4.1.99999.7"), String("1.3.6.1.4.1.99999.8"), nullDer());
            info: X509InfoAccess! = builder.build();
            if (info.size() == 8u && info.methodOid(0u) == String("1.3.6.1.5.5.7.48.1") &&
                info.locationType(0u) == X509GeneralNameType::Uri && info.locationText(0u) == String("http://ocsp.example.org") &&
                info.methodOid(1u) == String("1.3.6.1.4.1.99999.1") && info.locationText(1u) == String("ftp://unknown.example.org/x") &&
                info.locationType(2u) == X509GeneralNameType::DnsName && info.locationText(2u) == String("host.example.org") &&
                info.locationType(3u) == X509GeneralNameType::Rfc822Name && info.locationText(3u) == String("ca@example.org") &&
                info.locationType(4u) == X509GeneralNameType::IpAddress && info.locationText(4u) == String("192.0.2.9") &&
                info.locationType(5u) == X509GeneralNameType::RegisteredId && info.locationText(5u) == String("1.2.3.4") &&
                info.locationType(6u) == X509GeneralNameType::DirectoryName && directoryMatches(info, dn) &&
                info.locationType(7u) == X509GeneralNameType::OtherName && info.locationValue(7u).size == 15u &&
                info.methodDer(0u).size == 10u && info.descriptionDer(0u).size > 10u) result = result | 1;

            before: X509InfoAccess! = builder.build();
            refused: int = 0;
            try { builder.addUri(String("not an oid"), String("http://x")); } catch (e: CryptoException&) { refused = refused + 1; }
            try { builder.addUri(String("1.2.3"), String("")); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { builder.addIpOctets(String("1.2.3"), oneByte(1u)); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            bad: unsigned byte[]! = new unsigned byte[3u];
            bad[0u] = 22;
            bad[1u] = 1;
            bad[2u] = 97;
            try { builder.addGeneralName(String("1.2.3"), bad); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            empty: X509InfoAccessBuilder;
            try { empty.build(); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            filled: X509InfoAccessBuilder;
            i: unsigned int = 0u;
            while (i < 1024u) { filled.addUri(String("1.2.3"), String("a")); i = i + 1u; }
            limited: bool = false;
            try { filled.addUri(String("1.2.3"), String("a")); } catch (e: CryptoLimitException&) { limited = true; }
            if (refused == 5 && builder.size() == 8u && sameAsBuilt(before, builder) &&
                filled.size() == 1024u && limited && sizeOfBuilt(filled) == 1024u) result = result | 2;

            reparsed: X509InfoAccess! = X509InfoAccess::parse(info.der());
            if (reparsed.sameEncodingAs(info) && same(reparsed.der(), info.der()) &&
                same(reparsed.locationDer(7u), info.locationDer(7u))) result = result | 4;

            if (info.hasMethod(String("1.3.6.1.4.1.99999.5")) && !info.hasMethod(String("1.2.3.4.5")) &&
                info.indexOfMethod(String("1.3.6.1.4.1.99999.2"), 0u) == 2 && info.indexOfMethod(String("1.3.6.1.4.1.99999.2"), 3u) == -1 &&
                info.hasUri(String("1.3.6.1.5.5.7.48.1")) && !info.hasUri(String("1.3.6.1.4.1.99999.2")) &&
                info.firstUri(String("1.3.6.1.5.5.7.48.1")) == String("http://ocsp.example.org")) result = result | 8;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 a certificate built with both extensions exposes them as raw extensions and typed values,
    // 2 raw bytes equal the encoded value and both are non-critical, 4 absent extensions, 8 a second
    // installation is refused and the builder still signs, 16 opaque addExtension still works
    certificateTest() : int {
        result: int = 0;
        try {
            cert: X509Certificate! = infoCertificate();
            authority: X509InfoAccess! = authorityInfo();
            subjectValue: X509InfoAccess! = subjectInfo();
            loaded: X509InfoAccess! = X509InfoAccessExtensions::authorityInfoAccess(cert);
            loadedSubject: X509InfoAccess! = X509InfoAccessExtensions::subjectInfoAccess(cert);
            if (X509InfoAccessExtensions::hasAuthorityInfoAccess(cert) && X509InfoAccessExtensions::hasSubjectInfoAccess(cert) &&
                loaded.sameEncodingAs(authority) && loadedSubject.sameEncodingAs(subjectValue) &&
                loaded.firstUri(X509InfoAccessExtensions::ocspMethodOid()) == String("http://ocsp.example.org") &&
                loaded.firstUri(X509InfoAccessExtensions::caIssuersMethodOid()) == String("http://ca.example.org/ca.der") &&
                loadedSubject.firstUri(X509InfoAccessExtensions::caRepositoryMethodOid()) == String("ldap://repo.example.org/o=Example") &&
                loadedSubject.firstUri(X509InfoAccessExtensions::timeStampingMethodOid()) == String("http://tsa.example.org")) result = result | 1;

            aiaIndex: int = cert.indexOfExtension(X509InfoAccessExtensions::authorityInfoAccessOid());
            siaIndex: int = cert.indexOfExtension(X509InfoAccessExtensions::subjectInfoAccessOid());
            if (aiaIndex >= 0 && siaIndex >= 0 && same(cert.extensionValue((unsigned int) aiaIndex), authority.der()) &&
                same(cert.extensionValue((unsigned int) siaIndex), subjectValue.der()) &&
                !X509InfoAccessExtensions::isAuthorityInfoAccessCritical(cert) && !X509InfoAccessExtensions::isSubjectInfoAccessCritical(cert)) result = result | 2;

            key: EdPrivateKey! = AsymmetricKeySerialization::loadEdPrivate(caKeyDer(), KeyLoadOptions::detect());
            plainBuilder: X509CertificateBuilder! = leafBuilder();
            plain: X509Certificate! = plainBuilder.selfSignEdDsa(key);
            missing: int = 0;
            try { X509InfoAccessExtensions::authorityInfoAccess(plain); } catch (e: CryptoInvalidInputException&) { missing = missing + 1; }
            try { X509InfoAccessExtensions::isSubjectInfoAccessCritical(plain); } catch (e: CryptoInvalidInputException&) { missing = missing + 1; }
            if (!X509InfoAccessExtensions::hasAuthorityInfoAccess(plain) && !X509InfoAccessExtensions::hasSubjectInfoAccess(plain) && missing == 2) result = result | 4;

            twice: X509CertificateBuilder! = leafBuilder();
            X509InfoAccessExtensions::addAuthorityInfoAccess(twice, authority);
            duplicate: bool = false;
            try { X509InfoAccessExtensions::addAuthorityInfoAccess(twice, authority); } catch (e: CryptoInvalidInputException&) { duplicate = true; }
            issued: X509Certificate! = twice.selfSignEdDsa(key);
            if (duplicate && X509InfoAccessExtensions::hasAuthorityInfoAccess(issued) && !X509InfoAccessExtensions::hasSubjectInfoAccess(issued)) result = result | 8;

            raw: X509CertificateBuilder! = leafBuilder();
            raw.addExtension(String("1.3.6.1.5.5.7.1.11"), false, authority.der());
            rawCert: X509Certificate! = raw.selfSignEdDsa(key);
            rawLoaded: X509InfoAccess! = X509InfoAccessExtensions::subjectInfoAccess(rawCert);
            if (X509InfoAccessExtensions::hasSubjectInfoAccess(rawCert) && rawLoaded.sameEncodingAs(authority)) result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 OpenSSL-written value: three descriptions including an unknown method, locations decoded,
    // 2 der() and per-description raw bytes are unchanged, 4 the K builder output is byte-identical
    // to OpenSSL's encoding of the same descriptions
    opensslTest() : int {
        result: int = 0;
        try {
            data: unsigned byte[]! = opensslValue();
            info: X509InfoAccess! = X509InfoAccess::parse(data);
            if (info.size() == 3u && info.methodOid(0u) == String("1.3.6.1.5.5.7.48.1") &&
                info.locationText(0u) == String("http://ocsp.example.org") &&
                info.methodOid(1u) == String("1.3.6.1.5.5.7.48.2") && info.locationText(1u) == String("http://ca.example.org/ca.der") &&
                info.methodOid(2u) == String("1.3.6.1.4.1.99999.7") && info.locationType(2u) == X509GeneralNameType::DnsName &&
                info.locationText(2u) == String("unknown.example.org")) result = result | 1;
            if (same(info.der(), data) && info.descriptionDer(2u).size == 34u) result = result | 2;
            if (same(authorityInfo().der(), data)) result = result | 4;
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
                try {
                    X509InfoAccess::parse(data);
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

    // 1 1024 descriptions are accepted, 2 1025 are a CryptoLimitException.
    limitTest() : int {
        result: int = 0;
        try {
            a: unsigned byte[]! = repeated(1024u);
            info: X509InfoAccess! = X509InfoAccess::parse(a);
            if (info.size() == 1024u && info.methodOid(1023u) == String("1.3.6.1") && info.locationText(1023u) == String("a")) result = result | 1;
            b: unsigned byte[]! = repeated(1025u);
            try { X509InfoAccess::parse(b); } catch (e: CryptoLimitException&) { result = result | 2; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
    // SEQUENCE OF count identical 10-octet descriptions (OID 1.3.6.1, URI "a") (long-form length 0x82).
    repeated(count: unsigned int) : unsigned byte[]! {
        total: unsigned int = count * 10u;
        out: unsigned byte[]! = new unsigned byte[total + 4u];
        out[0u] = 48;
        out[1u] = 130;
        out[2u] = (unsigned byte) (total >> 8u);
        out[3u] = (unsigned byte) (total & 255u);
        pos: unsigned int = 4u;
        i: unsigned int = 0u;
        while (i < count) {
            out[pos] = 48; out[pos + 1u] = 8;
            out[pos + 2u] = 6; out[pos + 3u] = 3; out[pos + 4u] = 43; out[pos + 5u] = 6; out[pos + 6u] = 1;
            out[pos + 7u] = 134; out[pos + 8u] = 1; out[pos + 9u] = 97;
            pos = pos + 10u;
            i = i + 1u;
        }
        return out;
    }
)K";

    return "    module __x509_info_access_test__;\n    import k::crypto;\n" + source + body;
}

struct Harness {
    KeyPtr key = generateEd25519();
    Bytes openssl = opensslInfoAccess();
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

TEST_CASE("X.509 information access builder encodes every GeneralName kind and unknown methods",
          "[crypto][x509][info-access]") {
    CHECK(run("buildTest") == 15);
}

TEST_CASE("X.509 information access is installed and read through raw extensions",
          "[crypto][x509][info-access]") {
    CHECK(run("certificateTest") == 31);
}

TEST_CASE("X.509 information access decodes an OpenSSL value and keeps its exact DER",
          "[crypto][x509][info-access][interop]") {
    CHECK(run("opensslTest") == 7);
}

TEST_CASE("X.509 information access refuses malformed and oversized values",
          "[crypto][x509][info-access][rejection]") {
    CHECK(run("negativeTest") == static_cast<int>(negativeVectors().size()));
    CHECK(run("limitTest") == 3);
}

TEST_CASE("X.509 certificates built with information access are read back by OpenSSL",
          "[crypto][x509][info-access][interop]") {
    CertPtr cert = interopCertificate();

    int critical = -2;
    auto* aia = static_cast<AUTHORITY_INFO_ACCESS*>(X509_get_ext_d2i(cert.get(), NID_info_access, &critical, nullptr));
    REQUIRE(aia != nullptr);
    CHECK(critical == 0);
    REQUIRE(sk_ACCESS_DESCRIPTION_num(aia) == 3);
    ACCESS_DESCRIPTION* ocsp = sk_ACCESS_DESCRIPTION_value(aia, 0);
    CHECK(OBJ_obj2nid(ocsp->method) == NID_ad_OCSP);
    REQUIRE(ocsp->location->type == GEN_URI);
    CHECK(generalNameText(ocsp->location) == "http://ocsp.example.org");
    ACCESS_DESCRIPTION* issuers = sk_ACCESS_DESCRIPTION_value(aia, 1);
    CHECK(OBJ_obj2nid(issuers->method) == NID_ad_ca_issuers);
    CHECK(generalNameText(issuers->location) == "http://ca.example.org/ca.der");
    ACCESS_DESCRIPTION* unknown = sk_ACCESS_DESCRIPTION_value(aia, 2);
    char oid[64];
    REQUIRE(OBJ_obj2txt(oid, sizeof oid, unknown->method, 1) > 0);
    CHECK(std::string(oid) == "1.3.6.1.4.1.99999.7");
    REQUIRE(unknown->location->type == GEN_DNS);
    CHECK(generalNameText(unknown->location) == "unknown.example.org");

    // The value written by K is exactly what OpenSSL writes for the same data.
    unsigned char* out = nullptr;
    int n = i2d_AUTHORITY_INFO_ACCESS(aia, &out);
    REQUIRE(n > 0);
    CHECK(Bytes(out, out + n) == extensionOctets(cert.get(), NID_info_access));
    OPENSSL_free(out);
    AUTHORITY_INFO_ACCESS_free(aia);

    critical = -2;
    auto* sia = static_cast<AUTHORITY_INFO_ACCESS*>(X509_get_ext_d2i(cert.get(), NID_sinfo_access, &critical, nullptr));
    REQUIRE(sia != nullptr);
    CHECK(critical == 0);
    REQUIRE(sk_ACCESS_DESCRIPTION_num(sia) == 2);
    CHECK(OBJ_obj2nid(sk_ACCESS_DESCRIPTION_value(sia, 1)->method) == NID_ad_timeStamping);
    CHECK(generalNameText(sk_ACCESS_DESCRIPTION_value(sia, 0)->location) == "ldap://repo.example.org/o=Example");
    AUTHORITY_INFO_ACCESS_free(sia);
}
