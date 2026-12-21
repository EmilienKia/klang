/*
 * K Language crypto X.509 certificate parsing and inspection integration tests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */

#include <catch2/catch_all.hpp>

#include <sstream>

#include <openssl/bio.h>
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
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
using NamePtr = std::unique_ptr<X509_NAME, Deleter<X509_NAME, X509_NAME_free>>;

void addEntry(X509_NAME* name, const char* oid, int type, const std::string& value, int set) {
    ASN1_OBJECT* obj = OBJ_txt2obj(oid, 1);
    REQUIRE(obj != nullptr);
    REQUIRE(X509_NAME_add_entry_by_OBJ(name, obj, type,
                reinterpret_cast<const unsigned char*>(value.data()),
                static_cast<int>(value.size()), -1, set) == 1);
    ASN1_OBJECT_free(obj);
}

void addExtension(X509* cert, int nid, const char* value) {
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, cert, cert, nullptr, nullptr, 0);
    X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value);
    REQUIRE(ext != nullptr);
    REQUIRE(X509_add_ext(cert, ext, -1) == 1);
    X509_EXTENSION_free(ext);
}

void setTimes(X509* cert, long notBefore, bool generalizedAfter, long notAfter) {
    ASN1_TIME* before = ASN1_TIME_adj(nullptr, static_cast<time_t>(notBefore), 0, 0);
    REQUIRE(before != nullptr);
    REQUIRE(X509_set1_notBefore(cert, before) == 1);
    ASN1_TIME_free(before);
    ASN1_TIME* after = generalizedAfter
        ? ASN1_GENERALIZEDTIME_set(nullptr, static_cast<time_t>(notAfter))
        : ASN1_TIME_adj(nullptr, static_cast<time_t>(notAfter), 0, 0);
    REQUIRE(after != nullptr);
    REQUIRE(X509_set1_notAfter(cert, after) == 1);
    ASN1_TIME_free(after);
}

KeyPtr generateKey(const char* type, const char* group) {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, type, nullptr);
    REQUIRE(ctx != nullptr);
    REQUIRE(EVP_PKEY_keygen_init(ctx) == 1);
    if (group) {
        OSSL_PARAM params[2] = {
            OSSL_PARAM_construct_utf8_string("group", const_cast<char*>(group), 0),
            OSSL_PARAM_construct_end()};
        REQUIRE(EVP_PKEY_CTX_set_params(ctx, params) == 1);
    }
    EVP_PKEY* key = nullptr;
    REQUIRE(EVP_PKEY_keygen(ctx, &key) == 1);
    EVP_PKEY_CTX_free(ctx);
    return KeyPtr(key);
}

Bytes der(X509* cert) {
    unsigned char* out = nullptr;
    int n = i2d_X509(cert, &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    return result;
}

Bytes derName(X509_NAME* name) {
    unsigned char* out = nullptr;
    int n = i2d_X509_NAME(name, &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    return result;
}

std::string pem(X509* cert) {
    BIO* bio = BIO_new(BIO_s_mem());
    REQUIRE(PEM_write_bio_X509(bio, cert) == 1);
    char* data = nullptr;
    long n = BIO_get_mem_data(bio, &data);
    std::string text(data, static_cast<size_t>(n));
    BIO_free(bio);
    return text;
}

std::string rfc4514(X509_NAME* name) {
    BIO* bio = BIO_new(BIO_s_mem());
    X509_NAME_print_ex(bio, name, 0, XN_FLAG_RFC2253 & ~ASN1_STRFLGS_ESC_MSB);
    char* data = nullptr;
    long n = BIO_get_mem_data(bio, &data);
    std::string text(data, static_cast<size_t>(n));
    BIO_free(bio);
    return text;
}

Bytes tbs(X509* cert) {
    unsigned char* out = nullptr;
    int n = i2d_re_X509_tbs(cert, &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    return result;
}

Bytes signature(X509* cert) {
    const ASN1_BIT_STRING* sig = nullptr;
    X509_get0_signature(&sig, nullptr, cert);
    return Bytes(sig->data, sig->data + sig->length);
}

Bytes spki(X509* cert) {
    unsigned char* out = nullptr;
    int n = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), &out);
    REQUIRE(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    return result;
}

// A v3 EC P-256 certificate with a multi-valued RDN, a BMPString and an unknown attribute
// type in the subject, and with a broad set of known and unknown extensions.
CertPtr buildRichCertificate() {
    KeyPtr key = generateKey("EC", "P-256");
    CertPtr cert(X509_new());
    REQUIRE(X509_set_version(cert.get(), 2) == 1);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 0x80FF);
    setTimes(cert.get(), 1700000000L, false, 2000000000L);

    NamePtr issuer(X509_NAME_new());
    addEntry(issuer.get(), "2.5.4.6", MBSTRING_ASC, "FR", 0);
    addEntry(issuer.get(), "2.5.4.10", MBSTRING_UTF8, "Example", 0);
    addEntry(issuer.get(), "2.5.4.3", MBSTRING_UTF8, "Test CA", 0);
    REQUIRE(X509_set_issuer_name(cert.get(), issuer.get()) == 1);

    NamePtr subject(X509_NAME_new());
    addEntry(subject.get(), "2.5.4.6", MBSTRING_ASC, "FR", 0);
    addEntry(subject.get(), "2.5.4.10", MBSTRING_UTF8, "Example", 0);
    addEntry(subject.get(), "2.5.4.8", MBSTRING_UTF8, "Paris", 0);
    addEntry(subject.get(), "2.5.4.11", MBSTRING_UTF8, "Unit", 0);
    addEntry(subject.get(), "2.5.4.3", V_ASN1_BMPSTRING, std::string("\0x\0y", 4), -1);
    addEntry(subject.get(), "1.3.6.1.4.1.99999.7", V_ASN1_UTF8STRING, "opaque", 0);
    REQUIRE(X509_set_subject_name(cert.get(), subject.get()) == 1);
    REQUIRE(X509_set_pubkey(cert.get(), key.get()) == 1);

    addExtension(cert.get(), NID_basic_constraints, "critical,CA:TRUE,pathlen:3");
    addExtension(cert.get(), NID_key_usage, "critical,digitalSignature,keyCertSign");
    addExtension(cert.get(), NID_ext_key_usage, "serverAuth,1.2.3.4.5");
    addExtension(cert.get(), NID_subject_key_identifier, "hash");
    addExtension(cert.get(), NID_authority_key_identifier, "keyid:always,issuer:always");
    addExtension(cert.get(), NID_subject_alt_name,
        "DNS:example.org,email:a@example.org,IP:192.0.2.1,IP:2001:db8::1,"
        "URI:http://example.org/x,RID:1.2.3.4");

    const unsigned char opaque[] = {0x05, 0x00, 0xAA};
    ASN1_OBJECT* obj = OBJ_txt2obj("1.3.6.1.4.1.99999.1", 1);
    ASN1_OCTET_STRING* value = ASN1_OCTET_STRING_new();
    ASN1_OCTET_STRING_set(value, opaque, sizeof(opaque));
    X509_EXTENSION* ext = X509_EXTENSION_create_by_OBJ(nullptr, obj, 1, value);
    REQUIRE(ext != nullptr);
    REQUIRE(X509_add_ext(cert.get(), ext, -1) == 1);
    X509_EXTENSION_free(ext);
    ASN1_OCTET_STRING_free(value);
    ASN1_OBJECT_free(obj);

    REQUIRE(X509_sign(cert.get(), key.get(), EVP_sha256()) > 0);
    return cert;
}

// An Ed25519 v3 certificate without extensions and with a GeneralizedTime notAfter.
CertPtr buildEdCertificate() {
    KeyPtr key = generateKey("ED25519", nullptr);
    CertPtr cert(X509_new());
    REQUIRE(X509_set_version(cert.get(), 2) == 1);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 0x0102030405L);
    setTimes(cert.get(), 1700000000L, true, 4102444800L);
    NamePtr name(X509_NAME_new());
    addEntry(name.get(), "2.5.4.3", MBSTRING_UTF8, "ed.example", 0);
    REQUIRE(X509_set_issuer_name(cert.get(), name.get()) == 1);
    REQUIRE(X509_set_subject_name(cert.get(), name.get()) == 1);
    REQUIRE(X509_set_pubkey(cert.get(), key.get()) == 1);
    REQUIRE(X509_sign(cert.get(), key.get(), nullptr) > 0);
    return cert;
}

// A version 1 EC certificate.
CertPtr buildV1Certificate() {
    KeyPtr key = generateKey("EC", "P-256");
    CertPtr cert(X509_new());
    REQUIRE(X509_set_version(cert.get(), 0) == 1);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 7);
    setTimes(cert.get(), 1700000000L, false, 2000000000L);
    NamePtr name(X509_NAME_new());
    addEntry(name.get(), "2.5.4.3", MBSTRING_UTF8, "v1.example", 0);
    REQUIRE(X509_set_issuer_name(cert.get(), name.get()) == 1);
    REQUIRE(X509_set_subject_name(cert.get(), name.get()) == 1);
    REQUIRE(X509_set_pubkey(cert.get(), key.get()) == 1);
    REQUIRE(X509_sign(cert.get(), key.get(), EVP_sha256()) > 0);
    return cert;
}

std::string kBytes(const std::string& name, const Bytes& data) {
    std::string out = "    " + name + "() : unsigned byte[]! {\n        a: unsigned byte[]! = new unsigned byte["
        + std::to_string(data.size()) + "];\n";
    for (size_t i = 0; i < data.size(); ++i) {
        out += "        a[" + std::to_string(i) + "u] = " + std::to_string(data[i]) + ";\n";
    }
    return out + "        return a;\n    }\n";
}

std::string kBytes(const std::string& name, const std::string& data) {
    return kBytes(name, Bytes(data.begin(), data.end()));
}

std::string kText(const std::string& name, const std::string& text) {
    std::string literal;
    for (char c : text) {
        if (c == '"' || c == '\\') literal += '\\';
        literal += c;
    }
    return "    " + name + "() : String { return String(\"" + literal + "\"); }\n";
}

std::string replaceFirst(std::string text, const std::string& from, const std::string& to) {
    size_t at = text.find(from);
    REQUIRE(at != std::string::npos);
    text.replace(at, from.size(), to);
    return text;
}

std::string testSource() {
    CertPtr rich = buildRichCertificate();
    CertPtr ed = buildEdCertificate();
    CertPtr v1 = buildV1Certificate();
    std::string richPem = pem(rich.get());
    std::string wrongLabel = replaceFirst(replaceFirst(richPem, "BEGIN CERTIFICATE", "BEGIN X509 CRL"),
                                          "END CERTIFICATE", "END X509 CRL");

    std::string fixtures;
    fixtures += kBytes("richDer", der(rich.get()));
    fixtures += kBytes("richPem", richPem);
    fixtures += kBytes("richTbs", tbs(rich.get()));
    fixtures += kBytes("richSignature", signature(rich.get()));
    fixtures += kBytes("richSubjectDer", derName(X509_get_subject_name(rich.get())));
    fixtures += kBytes("richIssuerDer", derName(X509_get_issuer_name(rich.get())));
    fixtures += kBytes("richSpki", spki(rich.get()));
    fixtures += kBytes("richDoublePem", richPem + richPem);
    fixtures += kBytes("wrongLabelPem", wrongLabel);
    fixtures += kText("richSubjectText", rfc4514(X509_get_subject_name(rich.get())));
    fixtures += kText("richIssuerText", rfc4514(X509_get_issuer_name(rich.get())));
    fixtures += kBytes("edDer", der(ed.get()));
    fixtures += kBytes("edPem", pem(ed.get()));
    fixtures += kBytes("edSpki", spki(ed.get()));
    fixtures += kBytes("v1Der", der(v1.get()));
    std::string edPem = pem(ed.get());
    std::string bundle = richPem + edPem + richPem;
    std::string crlfBundle = "\r\n  ";
    for (char c : bundle) {
        if (c == '\n') crlfBundle += '\r';
        crlfBundle += c;
    }
    crlfBundle += "\r\n\r\n";
    std::string keyBlock = "-----BEGIN PRIVATE KEY-----\nAAAA\n-----END PRIVATE KEY-----\n";
    std::string badBase64 = replaceFirst(edPem, edPem.substr(28, 4), "!!!!");
    fixtures += kBytes("bundlePem", bundle);
    fixtures += kBytes("bundleCrlfPem", crlfBundle);
    fixtures += kBytes("bundleMixedPem", richPem + keyBlock + edPem);
    fixtures += kBytes("bundleGarbagePem", richPem + "garbage\n" + edPem);
    fixtures += kBytes("bundleUnterminatedPem", richPem + edPem.substr(0, edPem.size() - 30));
    fixtures += kBytes("bundleNestedPem", "-----BEGIN CERTIFICATE-----\n" + richPem);
    fixtures += kBytes("bundleBadBase64Pem", richPem + badBase64);
    // 76-column bodies (the longest line the strict PEM decoder accepts), so the canonical
    // 64-column text is larger than the input.
    std::string unwrapped;
    for (const std::string& block : {richPem, edPem}) {
        std::string body;
        std::istringstream lines(block);
        for (std::string line; std::getline(lines, line);) {
            if (line.rfind("-----", 0) == 0) {
                for (size_t at = 0; at < body.size(); at += 76) unwrapped += body.substr(at, 76) + "\n";
                body.clear();
                unwrapped += line + "\n";
            } else {
                body += line;
            }
        }
    }
    fixtures += kBytes("bundleLongLinesPem", unwrapped);
    fixtures += kBytes("bundleSpaces", std::string(" \r\n\t\n"));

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
    copyOf(a: const unsigned byte[], n: unsigned int) : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[n];
        i: unsigned int = 0u;
        while (i < n && i < a.size) { out[i] = a[i]; i = i + 1u; }
        return out;
    }
    withTrailing(a: const unsigned byte[]) : unsigned byte[]! {
        out: unsigned byte[]! = copyOf(a, a.size + 1u);
        out[a.size] = 0;
        return out;
    }
    oneByte(v: unsigned int) : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[1u];
        out[0u] = (unsigned byte) v;
        return out;
    }

    bundleExportByte(index: unsigned int) : int {
        try {
            b: X509CertificateBundle! = X509CertificateBundle::load(bundlePem());
            text: unsigned byte[]! = b.pem();
            if (index == 4294967295u) return (int) text.size;
            if (index >= text.size) return -2;
            return (int) text[index];
        } catch (e: CryptoException&) {
            return -1;
        }
    }

    // 1 PEM and DER load the same bytes, 2 exact DER/PEM/TBS/signature, 4 version/serial/algorithm,
    // 8 validity, 16 names, 32 public key, 64 independent loads compare, 128 explicit encodings
    basicTest() : int {
        result: int = 0;
        try {
            fromDer: X509Certificate! = X509Certificate::load(richDer());
            fromPem: X509Certificate! = X509Certificate::load(richPem());
            if (fromDer.sameEncodingAs(fromPem) && same(fromPem.der(), richDer())) result = result | 1;
            if (same(fromDer.pem(), richPem()) && same(fromDer.tbsDer(), richTbs()) &&
                same(fromDer.signature(), richSignature())) result = result | 2;
            s: unsigned byte[]! = fromDer.serialNumber();
            if (fromDer.version() == 3 && s.size == 3u && s[0u] == 0 && s[1u] == 128 && s[2u] == 255 &&
                !fromDer.serialNumberIsNegative() && fromDer.signatureAlgorithmOid() == String("1.2.840.10045.4.3.2") &&
                fromDer.signatureAlgorithmsMatch() && fromDer.signatureAlgorithmName() == String("ecdsa-with-SHA256"))
                result = result | 4;
            if (fromDer.notBefore() == instant(1700000000L) && fromDer.notAfter() == instant(2000000000L) &&
                fromDer.notBeforeText() == String("231114221320Z") && fromDer.notAfterText() == String("330518033320Z") &&
                fromDer.coversTime(instant(1800000000L)) && !fromDer.coversTime(instant(1600000000L)) && !fromDer.coversTime(instant(2100000000L)))
                result = result | 8;
            if (same(fromDer.subjectDer(), richSubjectDer()) && same(fromDer.issuerDer(), richIssuerDer()) &&
                fromDer.subject().toRfc4514() == richSubjectText() && fromDer.issuer().toRfc4514() == richIssuerText() &&
                fromDer.issuer().toRfc4514() == String("CN=Test CA,O=Example,C=FR"))
                result = result | 16;
            if (same(fromDer.subjectPublicKeyInfoDer(), richSpki()) && fromDer.publicKeyAlgorithmOid() == String("1.2.840.10045.2.1") &&
                fromDer.publicKey().keyType() == AsymmetricKeyType::Ec) result = result | 32;
            other: X509Certificate! = X509Certificate::load(edDer());
            if (!fromDer.sameEncodingAs(other)) result = result | 64;
            explicitDer: X509Certificate! = X509Certificate::load(richDer(), CryptoEncoding::Der, CryptoLoadPolicy::defaults());
            explicitPem: X509Certificate! = X509Certificate::load(richPem(), CryptoEncoding::Pem, CryptoLoadPolicy::defaults());
            if (explicitDer.sameEncodingAs(explicitPem)) result = result | 128;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 name structure with multi-valued RDN, 2 string types and raw values, 4 unknown attribute,
    // 8 lookup by OID, 16 standalone Name parse and equality
    nameTest() : int {
        result: int = 0;
        try {
            cert: X509Certificate! = X509Certificate::load(richDer());
            name: X509Name! = cert.subject();
            if (name.rdnCount() == 5u && name.attributeCount(0u) == 1u && name.attributeCount(3u) == 2u &&
                name.attributeCount(4u) == 1u) result = result | 1;
            if (name.attributeOid(0u, 0u) == String("2.5.4.6") && name.attributeTag(0u, 0u) == 19 &&
                name.attributeText(0u, 0u) == String("FR") && name.attributeTag(1u, 0u) == 12 &&
                name.attributeText(1u, 0u) == String("Example")) result = result | 2;
            tags: int = name.attributeTag(3u, 0u) + name.attributeTag(3u, 1u);
            bmpIndex: unsigned int = 0u;
            if (name.attributeTag(3u, 1u) == 30) bmpIndex = 1u;
            raw: unsigned byte[]! = name.attributeValue(3u, bmpIndex);
            if (tags == 42 && name.attributeOid(3u, bmpIndex) == String("2.5.4.3") && raw.size == 4u &&
                raw[0u] == 0 && raw[1u] == 120 && raw[2u] == 0 && raw[3u] == 121 &&
                name.attributeText(3u, bmpIndex) == String("xy")) result = result | 4;
            if (name.attributeOid(4u, 0u) == String("1.3.6.1.4.1.99999.7") && name.attributeText(4u, 0u) == String("opaque"))
                result = result | 8;
            if (name.hasAttribute(String("2.5.4.10")) && !name.hasAttribute(String("2.5.4.5")) &&
                name.firstAttributeText(String("2.5.4.10")) == String("Example")) result = result | 16;
            standalone: X509Name! = X509Name::parse(cert.subjectDer());
            if (standalone.sameEncodingAs(name) && same(standalone.der(), richSubjectDer()) &&
                !standalone.sameEncodingAs(cert.issuer())) result = result | 32;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 extension list and raw access, 2 unknown critical extension preserved, 4 basicConstraints,
    // 8 keyUsage, 16 extendedKeyUsage, 32 key identifiers, 64 subjectAltName
    extensionTest() : int {
        result: int = 0;
        try {
            cert: X509Certificate! = X509Certificate::load(richDer());
            if (cert.extensionCount() == 7u && cert.extensionOid(0u) == String("2.5.29.19") &&
                cert.extensionIsCritical(0u) && !cert.extensionIsCritical(2u) &&
                cert.indexOfExtension(String("2.5.29.17")) == 5 && cert.indexOfExtension(String("9.9.9")) == -1)
                result = result | 1;
            v: unsigned byte[]! = cert.extensionValue(6u);
            whole: unsigned byte[]! = cert.extensionDer(6u);
            if (cert.extensionOid(6u) == String("1.3.6.1.4.1.99999.1") && cert.extensionIsCritical(6u) &&
                v.size == 3u && v[0u] == 5 && v[1u] == 0 && v[2u] == 170 && whole.size > v.size) result = result | 2;
            bc: X509BasicConstraints = cert.basicConstraints();
            if (cert.hasBasicConstraints() && bc.isCa() && bc.hasPathLength() && bc.pathLength() == 3u) result = result | 4;
            ku: X509KeyUsage = cert.keyUsage();
            if (cert.hasKeyUsage() && ku.has(X509KeyUsageBit::DigitalSignature) && ku.has(X509KeyUsageBit::KeyCertSign) &&
                !ku.has(X509KeyUsageBit::CrlSign) && !ku.has(X509KeyUsageBit::DecipherOnly) && ku.mask() == 33u)
                result = result | 8;
            if (cert.hasExtendedKeyUsage() && cert.extendedKeyUsageCount() == 2u &&
                cert.extendedKeyUsageOid(0u) == String("1.3.6.1.5.5.7.3.1") &&
                cert.extendedKeyUsageOid(1u) == String("1.2.3.4.5")) result = result | 16;
            ski: unsigned byte[]! = cert.subjectKeyIdentifier();
            aki: X509AuthorityKeyIdentifier! = cert.authorityKeyIdentifier();
            akiSerial: unsigned byte[]! = aki.authoritySerialNumber();
            if (ski.size == 20u && aki.hasKeyIdentifier() && same(aki.keyIdentifier(), ski) &&
                aki.hasAuthoritySerialNumber() && akiSerial.size == 3u && akiSerial[1u] == 128 &&
                aki.hasAuthorityIssuer() && aki.authorityIssuer().size() == 1u &&
                aki.authorityIssuer().type(0u) == X509GeneralNameType::DirectoryName &&
                aki.authorityIssuer().directoryName(0u).toRfc4514() == String("CN=Test CA,O=Example,C=FR"))
                result = result | 32;
            san: X509GeneralNames! = cert.subjectAltNames();
            ip4: unsigned byte[]! = san.value(2u);
            if (cert.hasSubjectAltNames() && san.size() == 6u && san.type(0u) == X509GeneralNameType::DnsName &&
                san.text(0u) == String("example.org") && san.type(1u) == X509GeneralNameType::Rfc822Name &&
                san.text(1u) == String("a@example.org") && san.type(2u) == X509GeneralNameType::IpAddress &&
                san.text(2u) == String("192.0.2.1") && ip4.size == 4u && san.value(3u).size == 16u &&
                san.text(3u) == String("2001:db8::1") && san.type(4u) == X509GeneralNameType::Uri &&
                san.text(4u) == String("http://example.org/x") && san.type(5u) == X509GeneralNameType::RegisteredId &&
                san.text(5u) == String("1.2.3.4") && !cert.hasIssuerAltNames())
                result = result | 64;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 Ed25519 key and signature without parameters, 2 serial and GeneralizedTime, 4 no extensions,
    // 8 absent optional parts refuse access, 16 version 1 certificate
    otherCertificatesTest() : int {
        result: int = 0;
        try {
            ed: X509Certificate! = X509Certificate::load(edPem());
            if (ed.publicKey().keyType() == AsymmetricKeyType::Ed25519 && same(ed.subjectPublicKeyInfoDer(), edSpki()) &&
                ed.signatureAlgorithmOid() == String("1.3.101.112") && ed.signature().size == 64u) result = result | 1;
            s: unsigned byte[]! = ed.serialNumber();
            if (s.size == 5u && s[0u] == 1 && s[4u] == 5 && ed.notBefore() == instant(1700000000L) && ed.notAfter() == instant(4102444800L) &&
                ed.notAfterText() == String("21000101000000Z")) result = result | 2;
            if (ed.extensionCount() == 0u && !ed.hasBasicConstraints() && !ed.hasSubjectAltNames() &&
                !ed.hasIssuerUniqueId() && !ed.hasSubjectUniqueId()) result = result | 4;
            refused: int = 0;
            try { ed.basicConstraints(); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { ed.subjectAltNames(); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            try { ed.extensionOid(0u); } catch (e: CryptoException&) { refused = refused + 1; }
            try { ed.issuerUniqueId(); } catch (e: CryptoInvalidInputException&) { refused = refused + 1; }
            if (refused == 4) result = result | 8;
            v1: X509Certificate! = X509Certificate::load(richDer());
            old: X509Certificate! = X509Certificate::load(v1Der());
            if (old.version() == 1 && old.extensionCount() == 0u && old.subject().toRfc4514() == String("CN=v1.example") &&
                v1.version() == 3) result = result | 16;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 truncated, 2 trailing byte, 4 BER length, 8 wrong PEM label, 16 two PEM blocks, 32 oversized,
    // 64 non-zero signature unused bits, 128 wrong explicit encoding, 256 empty input
    rejectionTest() : int {
        result: int = 0;
        der: unsigned byte[]! = richDer();
        try {
            try { X509Certificate::load(copyOf(der, der.size - 1u)); } catch (e: CryptoMalformedInputException&) { result = result | 1; }
            try { X509Certificate::load(withTrailing(der)); } catch (e: CryptoMalformedInputException&) { result = result | 2; }
            ber: unsigned byte[]! = copyOf(der, der.size);
            ber[1u] = 128;
            try { X509Certificate::load(ber); } catch (e: CryptoMalformedInputException&) { result = result | 4; }
            try { X509Certificate::load(wrongLabelPem()); } catch (e: CryptoUnsupportedException&) { result = result | 8; }
            try { X509Certificate::load(richDoublePem()); } catch (e: CryptoMalformedInputException&) { result = result | 16; }
            try {
                X509Certificate::load(der, CryptoEncoding::Auto, CryptoLoadPolicy::defaults().withMaxInput(100uL));
            } catch (e: CryptoLimitException&) { result = result | 32; }
            bad: unsigned byte[]! = copyOf(der, der.size);
            bad[der.size - richSignature().size - 1u] = 1;
            try { X509Certificate::load(bad); } catch (e: CryptoMalformedInputException&) { result = result | 64; }
            wrong: int = 0;
            try { X509Certificate::load(der, CryptoEncoding::Pem, CryptoLoadPolicy::defaults()); } catch (e: CryptoException&) { wrong = wrong + 1; }
            try { X509Certificate::load(richPem(), CryptoEncoding::Der, CryptoLoadPolicy::defaults()); } catch (e: CryptoException&) { wrong = wrong + 1; }
            if (wrong == 2) result = result | 128;
            try { X509Certificate::load(new unsigned byte[0u]); } catch (e: CryptoException&) { result = result | 256; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 order and exact DER, 2 canonical PEM equals OpenSSL's, 4 CRLF and surrounding space,
    // 8 one-certificate bundle while the single-certificate load stays strict, 16 built export,
    // 32 index and empty-export refusals
    bundleTest() : int {
        result: int = 0;
        try {
            b: X509CertificateBundle! = X509CertificateBundle::load(bundlePem());
            if (b.size() == 3u && same(b.at(0u).der(), richDer()) && same(b.at(1u).der(), edDer()) &&
                same(b.at(2u).der(), richDer())) result = result | 1;
            if (same(b.pem(), bundlePem())) result = result | 2;
            c: X509CertificateBundle! = X509CertificateBundle::load(bundleCrlfPem());
            if (c.size() == 3u && same(c.at(1u).der(), edDer()) && same(c.pem(), bundlePem())) result = result | 4;
            one: X509CertificateBundle! = X509CertificateBundle::load(richPem());
            strict: int = 0;
            try { X509Certificate::load(bundlePem()); } catch (e: CryptoMalformedInputException&) { strict = 1; }
            if (one.size() == 1u && same(one.at(0u).der(), richDer()) && strict == 1) result = result | 8;
            built: X509CertificateBundle! = X509CertificateBundle::create();
            r: X509Certificate! = X509Certificate::load(richDer());
            e: X509Certificate! = X509Certificate::load(edDer());
            built.add(r);
            built.add(e);
            built.add(r);
            if (built.size() == 3u && same(built.pem(), bundlePem())) result = result | 16;
            refused: int = 0;
            try { missing: X509Certificate! = b.at(3u); } catch (x: CryptoInvalidInputException&) { refused = refused + 1; }
            empty: X509CertificateBundle! = X509CertificateBundle::create();
            try { empty.pem(); } catch (x: CryptoInvalidInputException&) { refused = refused + 1; }
            if (refused == 2) result = result | 32;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 input exactly at maxInput loads although its canonical re-encoding is larger, 2 reads back,
    // 4 stays bounded: one byte less is still refused, 8 export limit applies to canonical size.
    // A caught CryptoException returns -(10 + stage) to locate the failing step.
    bundleLongLineTest() : int {
        result: int = 0;
        stage: int = 0;
        try {
            data: unsigned byte[]! = bundleLongLinesPem();
            exact: CryptoLoadPolicy = CryptoLoadPolicy::defaults().withMaxInput((unsigned long) data.size);
            stage = 1;
            b: X509CertificateBundle! = X509CertificateBundle::load(data, exact);
            stage = 2;
            if (b.size() == 2u && b.pem().size > data.size) result = result | 1;
            if (same(b.at(0u).der(), richDer()) && same(b.at(1u).der(), edDer())) result = result | 2;
            stage = 3;
            try {
                X509CertificateBundle::load(data, CryptoLoadPolicy::defaults().withMaxInput((unsigned long) data.size - 1uL));
            } catch (x: CryptoLimitException&) { result = result | 4; }
            stage = 4;
            built: X509CertificateBundle! = X509CertificateBundle::create(exact);
            r: X509Certificate! = X509Certificate::load(richDer());
            built.add(r);
            try { built.add(r); } catch (x: CryptoLimitException&) {
                if (built.size() == 1u) result = result | 8;
            }
        } catch (x: CryptoException&) {
            return -(10 + stage);
        }
        return result;
    }

    // 1 empty, 2 whitespace only, 4 text between blocks, 8 other label, 16 unterminated,
    // 32 entry limit, 64 input limit, 128 corrupt block rejects the whole bundle, 256 DER input,
    // 512 nested BEGIN, 1024 export limits leave the bundle unchanged
    bundleRejectionTest() : int {
        result: int = 0;
        try {
            try { X509CertificateBundle::load(new unsigned byte[0u]); } catch (x: CryptoMalformedInputException&) { result = result | 1; }
            try { X509CertificateBundle::load(bundleSpaces()); } catch (x: CryptoMalformedInputException&) { result = result | 2; }
            try { X509CertificateBundle::load(bundleGarbagePem()); } catch (x: CryptoMalformedInputException&) { result = result | 4; }
            try { X509CertificateBundle::load(bundleMixedPem()); } catch (x: CryptoUnsupportedException&) { result = result | 8; }
            try { X509CertificateBundle::load(bundleUnterminatedPem()); } catch (x: CryptoMalformedInputException&) { result = result | 16; }
            try {
                X509CertificateBundle::load(bundlePem(), CryptoLoadPolicy::defaults().withMaxEntries(2uL));
            } catch (x: CryptoLimitException&) { result = result | 32; }
            try {
                X509CertificateBundle::load(bundlePem(), CryptoLoadPolicy::defaults().withMaxInput(100uL));
            } catch (x: CryptoLimitException&) { result = result | 64; }
            try { X509CertificateBundle::load(bundleBadBase64Pem()); } catch (x: CryptoMalformedInputException&) { result = result | 128; }
            try { X509CertificateBundle::load(richDer()); } catch (x: CryptoMalformedInputException&) { result = result | 256; }
            try { X509CertificateBundle::load(bundleNestedPem()); } catch (x: CryptoMalformedInputException&) { result = result | 512; }
            limited: X509CertificateBundle! = X509CertificateBundle::create(CryptoLoadPolicy::defaults().withMaxEntries(1uL));
            cert: X509Certificate! = X509Certificate::load(richDer());
            limited.add(cert);
            try { limited.add(cert); } catch (x: CryptoLimitException&) {
                if (limited.size() == 1u && same(limited.pem(), richPem())) result = result | 1024;
            }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
)K";

    return "    module __x509_test__;\n    import k::crypto;\n" + fixtures + body;
}

const std::string& cachedSource() {
    static const std::string source = testSource();
    return source;
}

int run(const char* name) {
    auto jit = gen_jit_with_crypto(cachedSource());
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>(name);
    REQUIRE(fn);
    return fn();
}

}  // namespace

TEST_CASE("X.509 certificates load from PEM and DER and expose their fields losslessly",
          "[crypto][x509]") {
    CHECK(run("basicTest") == 255);
}

TEST_CASE("X.509 names expose multi-valued RDNs, string types and unknown attributes",
          "[crypto][x509]") {
    CHECK(run("nameTest") == 63);
}

TEST_CASE("X.509 extensions are preserved raw and decoded for the known types",
          "[crypto][x509]") {
    CHECK(run("extensionTest") == 127);
}

TEST_CASE("X.509 handles Ed25519, GeneralizedTime, absent parts and version 1 certificates",
          "[crypto][x509]") {
    CHECK(run("otherCertificatesTest") == 31);
}

TEST_CASE("X.509 malformed, mislabeled, oversized and mismatched input is rejected",
          "[crypto][x509][rejection]") {
    CHECK(run("rejectionTest") == 511);
}

TEST_CASE("X.509 PEM bundles preserve order, canonical PEM and the strict single-certificate load",
          "[crypto][x509][bundle]") {
    CHECK(run("bundleTest") == 63);
}

TEST_CASE("X.509 PEM bundle empty, malformed, oversized and mixed-block input is rejected",
          "[crypto][x509][bundle][rejection]") {
    CHECK(run("bundleRejectionTest") == 2047);
}

TEST_CASE("X.509 PEM bundle load honors maxInput on the input, not on the canonical re-encoding",
          "[crypto][x509][bundle][limit]") {
    CHECK(run("bundleLongLineTest") == 15);
}

TEST_CASE("X.509 PEM bundle export is read back in order by OpenSSL",
          "[crypto][x509][bundle][interop]") {
    auto jit = gen_jit_with_crypto(cachedSource());
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)(unsigned int)>("bundleExportByte");
    REQUIRE(fn);
    int size = fn(0xFFFFFFFFu);
    REQUIRE(size > 0);
    std::string text;
    for (int i = 0; i < size; ++i) {
        int value = fn(static_cast<unsigned int>(i));
        REQUIRE(value >= 0);
        text.push_back(static_cast<char>(value));
    }
    BIO* bio = BIO_new_mem_buf(text.data(), static_cast<int>(text.size()));
    REQUIRE(bio != nullptr);
    std::vector<CertPtr> certs;
    while (X509* c = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr)) certs.emplace_back(c);
    BIO_free(bio);
    ERR_clear_error();
    REQUIRE(certs.size() == 3);
    CHECK(der(certs[0].get()) == der(certs[2].get()));
    CHECK(der(certs[0].get()) != der(certs[1].get()));
    CHECK(ASN1_INTEGER_get(X509_get0_serialNumber(certs[0].get())) == 0x80FF);
    CHECK(ASN1_INTEGER_get(X509_get0_serialNumber(certs[1].get())) == 0x0102030405L);
}
