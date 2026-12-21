/*
 * K Language crypto X.509 basic offline OCSP integration tests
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
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ocsp.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <memory>
#include <string>
#include <vector>

#include "crypto_test_helpers.hpp"

namespace {

using Bytes = std::vector<unsigned char>;

// Drains the OpenSSL error queue into a readable string for fixture failures.
std::string opensslErrors() {
    std::string text;
    unsigned long code;
    while ((code = ERR_get_error()) != 0) {
        char buffer[256];
        ERR_error_string_n(code, buffer, sizeof buffer);
        text += std::string(text.empty() ? "" : "; ") + buffer;
    }
    return text.empty() ? "no OpenSSL error queued" : text;
}

#define REQUIRE_OSSL(expr)                                                       \
    do {                                                                         \
        if (!(expr)) {                                                           \
            FAIL("OpenSSL fixture step failed: " #expr " -- " << opensslErrors()); \
        }                                                                        \
    } while (0)

template <typename T, void (*F)(T*)>
struct Deleter {
    void operator()(T* p) const { F(p); }
};
using KeyPtr = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY, EVP_PKEY_free>>;
using CertPtr = std::unique_ptr<X509, Deleter<X509, X509_free>>;
using RequestPtr = std::unique_ptr<OCSP_REQUEST, Deleter<OCSP_REQUEST, OCSP_REQUEST_free>>;
using ResponsePtr = std::unique_ptr<OCSP_RESPONSE, Deleter<OCSP_RESPONSE, OCSP_RESPONSE_free>>;
using BasicPtr = std::unique_ptr<OCSP_BASICRESP, Deleter<OCSP_BASICRESP, OCSP_BASICRESP_free>>;
using IdPtr = std::unique_ptr<OCSP_CERTID, Deleter<OCSP_CERTID, OCSP_CERTID_free>>;

constexpr long kThisUpdate = 1700000000L;
constexpr long kNextUpdate = 1800000000L;
constexpr long kRevokedAt = 1700000100L;
constexpr long kProducedAt = 1700000000L;

KeyPtr generateEd25519() {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_from_name(nullptr, "ED25519", nullptr);
    REQUIRE_OSSL(ctx != nullptr);
    REQUIRE_OSSL(EVP_PKEY_keygen_init(ctx) == 1);
    EVP_PKEY* key = nullptr;
    REQUIRE_OSSL(EVP_PKEY_keygen(ctx, &key) == 1);
    EVP_PKEY_CTX_free(ctx);
    return KeyPtr(key);
}

Bytes certDer(X509* cert) {
    unsigned char* out = nullptr;
    int n = i2d_X509(cert, &out);
    REQUIRE_OSSL(n > 0);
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

// Certificate with an explicit issuer (self-signed when null), serial and CA flag.
CertPtr opensslCert(EVP_PKEY* subjectKey, const char* commonName, X509* issuer, EVP_PKEY* signKey, long serial,
                    bool isCa, const char* ekuOcsp = nullptr, const char* issuerCommonName = nullptr) {
    CertPtr cert(X509_new());
    REQUIRE_OSSL(X509_set_version(cert.get(), 2) == 1);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), serial);
    X509_gmtime_adj(X509_getm_notBefore(cert.get()), 0);
    X509_gmtime_adj(X509_getm_notAfter(cert.get()), 3600L * 24 * 365 * 30);
    X509_NAME* name = X509_NAME_new();
    REQUIRE_OSSL(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_UTF8,
                reinterpret_cast<const unsigned char*>(commonName), -1, -1, 0) == 1);
    REQUIRE_OSSL(X509_set_subject_name(cert.get(), name) == 1);
    if (issuerCommonName != nullptr) {
        // An issuer Name that differs in encoding from the issuer certificate's subject Name.
        X509_NAME* issuerName = X509_NAME_new();
        REQUIRE_OSSL(X509_NAME_add_entry_by_txt(issuerName, "CN", MBSTRING_UTF8,
                    reinterpret_cast<const unsigned char*>(issuerCommonName), -1, -1, 0) == 1);
        REQUIRE_OSSL(X509_set_issuer_name(cert.get(), issuerName) == 1);
        X509_NAME_free(issuerName);
    } else {
        REQUIRE_OSSL(X509_set_issuer_name(cert.get(), issuer ? X509_get_subject_name(issuer) : name) == 1);
    }
    X509_NAME_free(name);
    REQUIRE_OSSL(X509_set_pubkey(cert.get(), subjectKey) == 1);

    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, issuer ? issuer : cert.get(), cert.get(), nullptr, nullptr, 0);
    auto add = [&](int nid, const char* value) {
        X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value);
        REQUIRE_OSSL(ext != nullptr);
        REQUIRE_OSSL(X509_add_ext(cert.get(), ext, -1) == 1);
        X509_EXTENSION_free(ext);
    };
    add(NID_basic_constraints, isCa ? "critical,CA:TRUE" : "critical,CA:FALSE");
    if (isCa) add(NID_key_usage, "critical,keyCertSign,cRLSign");
    add(NID_subject_key_identifier, "hash");
    if (ekuOcsp) add(NID_ext_key_usage, ekuOcsp);
    REQUIRE_OSSL(X509_sign(cert.get(), signKey, nullptr) > 0);
    return cert;
}

Bytes nonceBytes(unsigned char first) {
    Bytes nonce(16);
    for (size_t i = 0; i < nonce.size(); ++i) nonce[i] = static_cast<unsigned char>(first + i);
    return nonce;
}

IdPtr certId(X509* cert, X509* issuer) {
    IdPtr id(OCSP_cert_to_id(EVP_sha1(), cert, issuer));
    REQUIRE_OSSL(id != nullptr);
    return id;
}

Bytes requestDer(OCSP_REQUEST* req) {
    unsigned char* out = nullptr;
    int n = i2d_OCSP_REQUEST(req, &out);
    REQUIRE_OSSL(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    return result;
}

X509_EXTENSION* criticalExtension() {
    X509_EXTENSION* ext = X509_EXTENSION_new();
    ASN1_OBJECT* oid = OBJ_txt2obj("1.2.3.4.5", 1);
    REQUIRE_OSSL(X509_EXTENSION_set_object(ext, oid) == 1);
    ASN1_OBJECT_free(oid);
    X509_EXTENSION_set_critical(ext, 1);
    static const unsigned char nullValue[] = {0x05, 0x00};
    ASN1_OCTET_STRING* value = ASN1_OCTET_STRING_new();
    ASN1_OCTET_STRING_set(value, nullValue, 2);
    X509_EXTENSION_set_data(ext, value);
    ASN1_OCTET_STRING_free(value);
    return ext;
}

enum class ReqVariant { Plain, NoNonce, Multiple, CriticalExtension };

Bytes opensslRequest(X509* cert, X509* issuer, X509* second, ReqVariant variant) {
    RequestPtr req(OCSP_REQUEST_new());
    REQUIRE_OSSL(OCSP_request_add0_id(req.get(), OCSP_cert_to_id(EVP_sha1(), cert, issuer)) != nullptr);
    if (variant == ReqVariant::Multiple) {
        REQUIRE_OSSL(OCSP_request_add0_id(req.get(), OCSP_cert_to_id(EVP_sha1(), second, issuer)) != nullptr);
    }
    if (variant != ReqVariant::NoNonce) {
        Bytes nonce = nonceBytes(0x10);
        REQUIRE_OSSL(OCSP_request_add1_nonce(req.get(), nonce.data(), static_cast<int>(nonce.size())) == 1);
    }
    if (variant == ReqVariant::CriticalExtension) {
        X509_EXTENSION* ext = criticalExtension();
        REQUIRE_OSSL(OCSP_REQUEST_add_ext(req.get(), ext, -1) == 1);
        X509_EXTENSION_free(ext);
    }
    return requestDer(req.get());
}

struct ResponseOptions {
    int status = V_OCSP_CERTSTATUS_GOOD;
    int reason = -1;
    bool nonce = true;
    unsigned char nonceFirst = 0x10;
    bool nextUpdate = true;
    bool byKey = false;
    bool critical = false;
    bool tamperSignature = false;
    bool singleCritical = false;
    bool multiple = false;
    long producedAt = kProducedAt;
    X509* second = nullptr;
    bool embed = false;
    X509* signer = nullptr;
    EVP_PKEY* signKey = nullptr;
};

Bytes opensslResponse(X509* cert, X509* issuer, const ResponseOptions& o) {
    BasicPtr bs(OCSP_BASICRESP_new());
    IdPtr id = certId(cert, issuer);
    ASN1_TIME* revoked = o.status == V_OCSP_CERTSTATUS_REVOKED ? ASN1_TIME_set(nullptr, kRevokedAt) : nullptr;
    ASN1_TIME* thisUpdate = ASN1_TIME_set(nullptr, kThisUpdate);
    ASN1_TIME* nextUpdate = o.nextUpdate ? ASN1_TIME_set(nullptr, kNextUpdate) : nullptr;
    OCSP_SINGLERESP* single = OCSP_basic_add1_status(bs.get(), id.get(), o.status, o.reason, revoked, thisUpdate, nextUpdate);
    REQUIRE_OSSL(single != nullptr);
    if (o.singleCritical) {
        X509_EXTENSION* ext = criticalExtension();
        REQUIRE_OSSL(OCSP_SINGLERESP_add_ext(single, ext, -1) == 1);
        X509_EXTENSION_free(ext);
    }
    if (o.multiple) {
        IdPtr secondId = certId(o.second, issuer);
        REQUIRE_OSSL(OCSP_basic_add1_status(bs.get(), secondId.get(), V_OCSP_CERTSTATUS_GOOD, -1, nullptr, thisUpdate, nextUpdate) != nullptr);
    }
    ASN1_TIME_free(revoked);
    ASN1_TIME_free(thisUpdate);
    ASN1_TIME_free(nextUpdate);
    if (o.nonce) {
        Bytes nonce = nonceBytes(o.nonceFirst);
        REQUIRE_OSSL(OCSP_basic_add1_nonce(bs.get(), nonce.data(), static_cast<int>(nonce.size())) == 1);
    }
    if (o.critical) {
        X509_EXTENSION* ext = criticalExtension();
        REQUIRE_OSSL(OCSP_BASICRESP_add_ext(bs.get(), ext, -1) == 1);
        X509_EXTENSION_free(ext);
    }
    // OCSP_NOTIME keeps this fixed instant instead of the signing time.
    REQUIRE_OSSL(ASN1_GENERALIZEDTIME_set(const_cast<ASN1_GENERALIZEDTIME*>(OCSP_resp_get0_produced_at(bs.get())), o.producedAt) != nullptr);
    unsigned long flags = OCSP_NOTIME | (o.embed ? 0UL : OCSP_NOCERTS) | (o.byKey ? OCSP_RESPID_KEY : 0UL);
    REQUIRE_OSSL(OCSP_basic_sign(bs.get(), o.signer ? o.signer : issuer, o.signKey, nullptr, nullptr, flags) == 1);
    ResponsePtr resp(OCSP_response_create(OCSP_RESPONSE_STATUS_SUCCESSFUL, bs.get()));
    REQUIRE_OSSL(resp != nullptr);
    unsigned char* out = nullptr;
    int n = i2d_OCSP_RESPONSE(resp.get(), &out);
    REQUIRE_OSSL(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    // With no embedded certificates the signature is the last element of the response.
    if (o.tamperSignature) result.back() ^= 0x01;
    return result;
}

Bytes errorResponse() {
    ResponsePtr resp(OCSP_response_create(OCSP_RESPONSE_STATUS_UNAUTHORIZED, nullptr));
    REQUIRE_OSSL(resp != nullptr);
    unsigned char* out = nullptr;
    int n = i2d_OCSP_RESPONSE(resp.get(), &out);
    REQUIRE_OSSL(n > 0);
    Bytes result(out, out + n);
    OPENSSL_free(out);
    return result;
}

struct Fixtures {
    KeyPtr caKey = generateEd25519();
    KeyPtr otherKey = generateEd25519();
    KeyPtr leafKey = generateEd25519();
    KeyPtr foreignKey = generateEd25519();
    KeyPtr responderKey = generateEd25519();
    CertPtr ca = opensslCert(caKey.get(), "OCSP Test CA", nullptr, caKey.get(), 1, true);
    CertPtr foreignCa = opensslCert(foreignKey.get(), "Other OCSP CA", nullptr, foreignKey.get(), 1, true);
    CertPtr notCa = opensslCert(caKey.get(), "OCSP Test CA", nullptr, caKey.get(), 1, false);
    CertPtr leaf = opensslCert(leafKey.get(), "leaf", ca.get(), caKey.get(), 7, false);
    CertPtr leaf2 = opensslCert(leafKey.get(), "leaf two", ca.get(), caKey.get(), 8, false);
    CertPtr foreignLeaf = opensslCert(leafKey.get(), "foreign leaf", foreignCa.get(), foreignKey.get(), 9, false);
    // Same subject, issuer DN, serial and key as `leaf`, but signed by a key that is not the CA's.
    CertPtr forgedLeaf = opensslCert(leafKey.get(), "leaf", ca.get(), otherKey.get(), 7, false);
    // Issued and signed by `ca`, with an issuer Name that differs from "OCSP Test CA" by case and
    // spacing, by value, or by an unassigned code point (U+0378).
    CertPtr caseLeaf = opensslCert(leafKey.get(), "leaf", ca.get(), caKey.get(), 7, false, nullptr, "  ocsp   TEST ca ");
    CertPtr otherNameLeaf = opensslCert(leafKey.get(), "leaf", ca.get(), caKey.get(), 7, false, nullptr, "Another CA");
    CertPtr unassignedLeaf = opensslCert(leafKey.get(), "leaf", ca.get(), caKey.get(), 7, false, nullptr, "OCSP Test CA\xCD\xB8");
    CertPtr responder = opensslCert(responderKey.get(), "Responder", ca.get(), caKey.get(), 2, false, "OCSPSigning");
};

std::string testSource(const Fixtures& f) {
    ResponseOptions good;
    good.signKey = f.caKey.get();
    ResponseOptions revoked = good;
    revoked.status = V_OCSP_CERTSTATUS_REVOKED;
    revoked.reason = OCSP_REVOKED_STATUS_KEYCOMPROMISE;
    ResponseOptions unknown = good;
    unknown.status = V_OCSP_CERTSTATUS_UNKNOWN;
    ResponseOptions wrongKey = good;
    wrongKey.signKey = f.caKey.get();
    wrongKey.tamperSignature = true;
    ResponseOptions delegated = good;
    delegated.signer = f.responder.get();
    delegated.signKey = f.responderKey.get();
    delegated.embed = true;
    ResponseOptions critical = good;
    critical.critical = true;
    ResponseOptions noNonce = good;
    noNonce.nonce = false;
    ResponseOptions otherNonce = good;
    otherNonce.nonceFirst = 0xA0;
    ResponseOptions noNext = good;
    noNext.nextUpdate = false;
    ResponseOptions byKey = good;
    byKey.byKey = true;
    ResponseOptions singleCritical = good;
    singleCritical.singleCritical = true;
    ResponseOptions multiple = good;
    multiple.multiple = true;
    multiple.second = f.leaf2.get();
    ResponseOptions foreignKeyId = good;
    foreignKeyId.byKey = true;
    foreignKeyId.signer = f.responder.get();
    foreignKeyId.signKey = f.responderKey.get();
    ResponseOptions future = good;
    future.producedAt = kProducedAt + 1000;

    X509* ca = f.ca.get();
    X509* leaf = f.leaf.get();
    std::string source;
    source += kBytes("caCertDer", certDer(ca));
    source += kBytes("foreignCaCertDer", certDer(f.foreignCa.get()));
    source += kBytes("notCaCertDer", certDer(f.notCa.get()));
    source += kBytes("leafCertDer", certDer(leaf));
    source += kBytes("leaf2CertDer", certDer(f.leaf2.get()));
    source += kBytes("foreignLeafCertDer", certDer(f.foreignLeaf.get()));
    source += kBytes("forgedLeafCertDer", certDer(f.forgedLeaf.get()));
    source += kBytes("caseLeafCertDer", certDer(f.caseLeaf.get()));
    source += kBytes("otherNameLeafCertDer", certDer(f.otherNameLeaf.get()));
    source += kBytes("unassignedLeafCertDer", certDer(f.unassignedLeaf.get()));
    source += kBytes("osslRequest", opensslRequest(leaf, ca, nullptr, ReqVariant::Plain));
    source += kBytes("osslRequestNoNonce", opensslRequest(leaf, ca, nullptr, ReqVariant::NoNonce));
    source += kBytes("osslRequestMultiple", opensslRequest(leaf, ca, f.leaf2.get(), ReqVariant::Multiple));
    source += kBytes("osslRequestCritical", opensslRequest(leaf, ca, nullptr, ReqVariant::CriticalExtension));
    source += kBytes("osslGood", opensslResponse(leaf, ca, good));
    source += kBytes("osslRevoked", opensslResponse(leaf, ca, revoked));
    source += kBytes("osslUnknown", opensslResponse(leaf, ca, unknown));
    source += kBytes("osslWrongKey", opensslResponse(leaf, ca, wrongKey));
    source += kBytes("osslDelegated", opensslResponse(leaf, ca, delegated));
    source += kBytes("osslCritical", opensslResponse(leaf, ca, critical));
    source += kBytes("osslNoNonce", opensslResponse(leaf, ca, noNonce));
    source += kBytes("osslOtherNonce", opensslResponse(leaf, ca, otherNonce));
    source += kBytes("osslNoNext", opensslResponse(leaf, ca, noNext));
    source += kBytes("osslByKey", opensslResponse(leaf, ca, byKey));
    source += kBytes("osslSingleCritical", opensslResponse(leaf, ca, singleCritical));
    source += kBytes("osslMultiple", opensslResponse(leaf, ca, multiple));
    source += kBytes("osslForeignKeyId", opensslResponse(leaf, ca, foreignKeyId));
    source += kBytes("osslFuture", opensslResponse(leaf, ca, future));
    source += kBytes("osslError", errorResponse());

    static const char* body = R"K(
    same(a: const unsigned byte[], b: const unsigned byte[]) : bool {
        if (a.size != b.size) return false;
        i: unsigned int = 0u;
        while (i < a.size) { if (a[i] != b[i]) return false; i = i + 1u; }
        return true;
    }
    nonceOf(first: unsigned int) : unsigned byte[]! {
        out: unsigned byte[]! = new unsigned byte[16u];
        i: unsigned int = 0u;
        while (i < 16u) { out[i] = (unsigned byte) (first + i); i = i + 1u; }
        return out;
    }
    ca() : X509Certificate! throws(CryptoException) { return X509Certificate::load(caCertDer()); }
    leaf() : X509Certificate! throws(CryptoException) { return X509Certificate::load(leafCertDer()); }
    leaf2() : X509Certificate! throws(CryptoException) { return X509Certificate::load(leaf2CertDer()); }
    foreignCa() : X509Certificate! throws(CryptoException) { return X509Certificate::load(foreignCaCertDer()); }
    foreignLeaf() : X509Certificate! throws(CryptoException) { return X509Certificate::load(foreignLeafCertDer()); }
    forgedLeaf() : X509Certificate! throws(CryptoException) { return X509Certificate::load(forgedLeafCertDer()); }
    ts(seconds: long) : time::Instant {
        return time::Instant::fromPosixTimestamp(time::PosixTimestamp::ofSeconds(seconds));
    }
    secs(seconds: long) : time::Duration { return time::Duration::ofSeconds(seconds); }
    at(seconds: long) : X509OcspVerifyPolicy! { return X509OcspVerifyPolicy::atTime(ts(seconds)); }
    atNs(seconds: long, nanos: long) : X509OcspVerifyPolicy! throws(time::TemporalArithmeticException) {
        return X509OcspVerifyPolicy::atTime(ts(seconds).plus(time::Duration::ofNanos(nanos)));
    }

    // Verification outcome of a DER response for the leaf at an instant: 0 verified, 1 any other refusal.
    refused(der: const unsigned byte[], seconds: long) : bool {
        try {
            response: X509OcspResponse! = X509OcspResponse::load(der);
            issuer: X509Certificate! = ca();
            subject: X509Certificate! = leaf();
            policy: X509OcspVerifyPolicy! = at(seconds);
            verified: X509OcspVerifiedResponse! = X509OcspVerifiedResponse::verify(response, subject, issuer, policy);
            return false;
        } catch (e: CryptoException&) {
            return true;
        }
    }

    builtRequest() : X509OcspRequest! throws(CryptoException) {
        subject: X509Certificate! = leaf();
        issuer: X509Certificate! = ca();
        return X509OcspRequest::build(subject, issuer, X509OcspDigest::Sha256, nonceOf(1u));
    }
    interopRequestByte(index: unsigned int) : int {
        try {
            der: unsigned byte[]! = builtRequest().der();
            if (index == 4294967295u) return (int) der.size;
            if (index >= der.size) return -2;
            return (int) der[index];
        } catch (e: CryptoException&) {
            return -1;
        }
    }

    // Outcome of building a request for a leaf: 0 built, 1 CryptoInvalidInputException,
    // 2 CryptoUnsupportedException, 3 anything else.
    buildOutcome(der: const unsigned byte[]) : int {
        try {
            subject: X509Certificate! = X509Certificate::load(der);
            issuer: X509Certificate! = ca();
            X509OcspRequest::build(subject, issuer);
            return 0;
        } catch (e: CryptoInvalidInputException&) {
            return 1;
        } catch (e: CryptoUnsupportedException&) {
            return 2;
        } catch (e: CryptoException&) {
            return 3;
        }
    }

    // The certificate issuer Name is linked to the issuer subject by X509Name::compare.
    // Without ICU every non-identical value is undecided and fails closed as Unsupported.
    // 1 a case/space-variant issuer Name builds (ICU) or is Unsupported, 2 a different issuer Name is
    // InvalidInput (ICU) or Unsupported, 4 an unassigned code point is Unsupported,
    // 8 a byte-identical issuer Name still builds
    nameLinkageTest() : int {
        result: int = 0;
        try {
            icu: bool = X509Name::isStringMatchingAvailable();
            if (buildOutcome(caseLeafCertDer()) == (icu ? 0 : 2)) result = result | 1;
            if (buildOutcome(otherNameLeafCertDer()) == (icu ? 1 : 2)) result = result | 2;
            if (buildOutcome(unassignedLeafCertDer()) == 2) result = result | 4;
            if (buildOutcome(leafCertDer()) == 0) result = result | 8;
        } catch (e: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Requests.
    // 1 an OpenSSL request is read field by field and matches its certificate and issuer only,
    // 2 K builds requests (SHA-256 with nonce, SHA-512 without) that read back, 4 refused builds,
    // 8 malformed, truncated and trailing-data requests are refused, 16 several requests are unsupported,
    // 32 a request with a critical extension loads and is classified
    requestTest() : int {
        result: int = 0;
        try {
            issuer: X509Certificate! = ca();
            subject: X509Certificate! = leaf();
            request: X509OcspRequest! = X509OcspRequest::load(osslRequest());
            serial: unsigned byte[]! = request.serialNumber();
            if (request.digest() == X509OcspDigest::Sha1 && serial.size == 1u && serial[0u] == 7 &&
                    request.hasNonce() && same(request.nonce(), nonceOf(16u)) && request.isSupported() &&
                    !request.isSigned() && request.matches(subject, issuer) && request.isIssuedBy(issuer) &&
                    !request.matches(leaf2(), issuer) && !request.isIssuedBy(foreignCa()) &&
                    same(request.der(), osslRequest()) &&
                    request.issuerNameHash().size == 20u && request.issuerKeyHash().size == 20u) {
                result = result | 1;
            }

            built: X509OcspRequest! = X509OcspRequest::build(subject, issuer, X509OcspDigest::Sha256, nonceOf(1u));
            reloaded: X509OcspRequest! = X509OcspRequest::load(built.der());
            plain: X509OcspRequest! = X509OcspRequest::build(subject, issuer, X509OcspDigest::Sha512);
            defaulted: X509OcspRequest! = X509OcspRequest::build(subject, issuer);
            if (built.digest() == X509OcspDigest::Sha256 && built.hasNonce() && same(built.nonce(), nonceOf(1u)) &&
                    built.sameEncodingAs(reloaded) && built.matches(subject, issuer) &&
                    plain.digest() == X509OcspDigest::Sha512 && !plain.hasNonce() && plain.issuerKeyHash().size == 64u &&
                    defaulted.digest() == X509OcspDigest::Sha256 && !defaulted.hasNonce()) {
                result = result | 2;
            }

            refusals: int = 0;
            empty: unsigned byte[]! = new unsigned byte[0u];
            long33: unsigned byte[]! = new unsigned byte[33u];
            try { X509OcspRequest::build(subject, issuer, X509OcspDigest::Sha1, empty); } catch (e: CryptoInvalidInputException&) { refusals = refusals + 1; }
            try { X509OcspRequest::build(subject, issuer, X509OcspDigest::Sha1, long33); } catch (e: CryptoInvalidInputException&) { refusals = refusals + 1; }
            try { X509OcspRequest::build(foreignLeaf(), issuer); } catch (e: CryptoInvalidInputException&) { refusals = refusals + 1; }
            try { X509OcspRequest::build(subject, subject); } catch (e: CryptoInvalidInputException&) { refusals = refusals + 1; }
            if (refusals == 4) result = result | 4;

            malformed: int = 0;
            truncated: unsigned byte[]! = new unsigned byte[osslRequest().size - 1u];
            original: unsigned byte[]! = osslRequest();
            i: unsigned int = 0u;
            while (i < truncated.size) { truncated[i] = original[i]; i = i + 1u; }
            trailing: unsigned byte[]! = new unsigned byte[original.size + 1u];
            i = 0u;
            while (i < original.size) { trailing[i] = original[i]; i = i + 1u; }
            try { X509OcspRequest::load(truncated); } catch (e: CryptoException&) { malformed = malformed + 1; }
            try { X509OcspRequest::load(trailing); } catch (e: CryptoException&) { malformed = malformed + 1; }
            try { X509OcspRequest::load(empty); } catch (e: CryptoException&) { malformed = malformed + 1; }
            if (malformed == 3) result = result | 8;

            try { X509OcspRequest::load(osslRequestMultiple()); } catch (e: CryptoUnsupportedException&) { result = result | 16; }

            flagged: X509OcspRequest! = X509OcspRequest::load(osslRequestCritical());
            if (flagged.semantics() == X509OcspRequestSemantics::CriticalExtension && !flagged.isSupported() &&
                    X509OcspRequest::load(osslRequestNoNonce()).semantics() == X509OcspRequestSemantics::Supported) {
                result = result | 32;
            }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Responses, at 1750000000 with the default Ignore nonce policy.
    // 1 an OpenSSL good response verifies and is read back, 2 revoked (time, reason) and unknown,
    // 4 a wrong signing key and a tampered signature are refused, 8 a delegated responder is
    // unsupported, 16 a critical extension is classified and refused, 32 another certificate or
    // issuer is refused, 64 an error response loads and cannot be verified, 128 a same-DN, same-serial
    // certificate not signed by the issuer is refused by verify and build with an authentication error
    responseTest() : int {
        result: int = 0;
        try {
            issuer: X509Certificate! = ca();
            subject: X509Certificate! = leaf();
            policy: X509OcspVerifyPolicy! = at(1750000000L);

            response: X509OcspResponse! = X509OcspResponse::load(osslGood());
            verified: X509OcspVerifiedResponse! = X509OcspVerifiedResponse::verify(response, subject, issuer, policy);
            if (verified.isGood() && !verified.isRevoked() && !verified.isUnknown() && verified.thisUpdate() == ts(1700000000L) &&
                    verified.nextUpdate() == ts(1800000000L) && verified.hasNonce() && verified.producedAt() == ts(1700000000L) &&
                    response.isSuccessful() && response.semantics() == X509OcspResponseSemantics::Supported &&
                    response.isRespondedBy(issuer) && !response.isRespondedBy(foreignCa()) &&
                    response.matches(subject, issuer) && !response.matches(leaf2(), issuer) &&
                    response.verifySignature(issuer) && !response.responderIsKeyHash() &&
                    response.embeddedCertificateCount() == 0u && same(response.nonce(), nonceOf(16u)) &&
                    same(response.der(), osslGood()) && verified.response().sameEncodingAs(response)) {
                result = result | 1;
            }

            revoked: X509OcspVerifiedResponse! = X509OcspVerifiedResponse::verify(X509OcspResponse::load(osslRevoked()), subject, issuer, policy);
            unknown: X509OcspVerifiedResponse! = X509OcspVerifiedResponse::verify(X509OcspResponse::load(osslUnknown()), subject, issuer, policy);
            if (revoked.isRevoked() && revoked.revocationTime() == ts(1700000100L) && revoked.hasRevocationReason() &&
                    revoked.revocationReason() == X509OcspRevocationReason::KeyCompromise && unknown.isUnknown() &&
                    !unknown.hasRevocationReason()) {
                result = result | 2;
            }

            tampered: unsigned byte[]! = osslGood();
            tampered[tampered.size - 1u] = (unsigned byte) ((unsigned int) tampered[tampered.size - 1u] ^ 1u);
            authRefused: bool = false;
            try { X509OcspVerifiedResponse::verify(X509OcspResponse::load(osslWrongKey()), subject, issuer, policy); } catch (e: CryptoAuthenticationException&) { authRefused = true; }
            if (authRefused && refused(tampered, 1750000000L) && !refused(osslGood(), 1750000000L)) result = result | 4;

            delegated: X509OcspResponse! = X509OcspResponse::load(osslDelegated());
            delegatedRefused: bool = false;
            try { X509OcspVerifiedResponse::verify(delegated, subject, issuer, policy); } catch (e: CryptoUnsupportedException&) { delegatedRefused = true; }
            if (delegatedRefused && delegated.embeddedCertificateCount() == 1u && !delegated.isRespondedBy(issuer)) result = result | 8;

            critical: X509OcspResponse! = X509OcspResponse::load(osslCritical());
            criticalRefused: bool = false;
            try { X509OcspVerifiedResponse::verify(critical, subject, issuer, policy); } catch (e: CryptoUnsupportedException&) { criticalRefused = true; }
            if (criticalRefused && critical.semantics() == X509OcspResponseSemantics::CriticalExtension) result = result | 16;

            identities: int = 0;
            try { X509OcspVerifiedResponse::verify(response, leaf2(), issuer, policy); } catch (e: CryptoInvalidInputException&) { identities = identities + 1; }
            try { X509OcspVerifiedResponse::verify(response, foreignLeaf(), issuer, policy); } catch (e: CryptoInvalidInputException&) { identities = identities + 1; }
            try { X509OcspVerifiedResponse::verify(response, subject, foreignCa(), policy); } catch (e: CryptoInvalidInputException&) { identities = identities + 1; }
            if (identities == 3) result = result | 32;

            forgedRefused: int = 0;
            try { X509OcspVerifiedResponse::verify(response, forgedLeaf(), issuer, policy); } catch (e: CryptoAuthenticationException&) { forgedRefused = forgedRefused + 1; }
            try { X509OcspRequest::build(forgedLeaf(), issuer); } catch (e: CryptoAuthenticationException&) { forgedRefused = forgedRefused + 1; }
            if (forgedRefused == 2 && response.matches(forgedLeaf(), issuer)) result = result | 128;

            failure: X509OcspResponse! = X509OcspResponse::load(osslError());
            stateRefused: bool = false;
            accessRefused: bool = false;
            try { X509OcspVerifiedResponse::verify(failure, subject, issuer, policy); } catch (e: CryptoStateException&) { stateRefused = true; }
            try { failure.producedAt(); } catch (e: CryptoInvalidInputException&) { accessRefused = true; }
            if (stateRefused && accessRefused && !failure.isSuccessful() && failure.status() == X509OcspResponseStatus::Unauthorized) result = result | 64;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Freshness and nonce policies.
    // 1 thisUpdate and nextUpdate are inclusive boundaries, 2 skew widens them, 4 maxAge, 8 nonce
    // policies (Required, Optional, Ignore), 16 a response without nextUpdate is never fresh,
    // 32 responder by key hash, 64 invalid policy
    // arguments are refused
    policyTest() : int {
        result: int = 0;
        try {
            if (!refused(osslGood(), 1700000000L) && !refused(osslGood(), 1800000000L) &&
                    refused(osslGood(), 1699999999L) && refused(osslGood(), 1800000001L)) {
                result = result | 1;
            }

            issuer: X509Certificate! = ca();
            subject: X509Certificate! = leaf();
            response: X509OcspResponse! = X509OcspResponse::load(osslGood());
            skewed: X509OcspVerifyPolicy! = at(1699999990L);
            skewed.skew(secs(10L));
            late: X509OcspVerifyPolicy! = at(1800000010L);
            late.skew(secs(10L));
            tooEarly: X509OcspVerifyPolicy! = at(1699999989L);
            tooEarly.skew(secs(10L));
            skewRefused: bool = false;
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, tooEarly); } catch (e: CryptoStateException&) { skewRefused = true; }
            X509OcspVerifiedResponse::verify(response, subject, issuer, skewed);
            X509OcspVerifiedResponse::verify(response, subject, issuer, late);
            if (skewRefused) result = result | 2;

            young: X509OcspVerifyPolicy! = at(1700000500L);
            young.maxAge(secs(1000L));
            old: X509OcspVerifyPolicy! = at(1700002000L);
            old.maxAge(secs(1000L));
            ageRefused: bool = false;
            X509OcspVerifiedResponse::verify(response, subject, issuer, young);
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, old); } catch (e: CryptoStateException&) { ageRefused = true; }
            if (ageRefused) result = result | 4;

            nonces: int = 0;
            required: X509OcspVerifyPolicy! = at(1750000000L);
            required.requireNonce(nonceOf(16u));
            optional: X509OcspVerifyPolicy! = at(1750000000L);
            optional.acceptNonce(nonceOf(16u));
            wrongRequired: X509OcspVerifyPolicy! = at(1750000000L);
            wrongRequired.requireNonce(nonceOf(1u));
            wrongOptional: X509OcspVerifyPolicy! = at(1750000000L);
            wrongOptional.acceptNonce(nonceOf(1u));
            ignoring: X509OcspVerifyPolicy! = at(1750000000L);
            noNonce: X509OcspResponse! = X509OcspResponse::load(osslNoNonce());
            otherNonce: X509OcspResponse! = X509OcspResponse::load(osslOtherNonce());
            X509OcspVerifiedResponse::verify(response, subject, issuer, required);
            X509OcspVerifiedResponse::verify(response, subject, issuer, optional);
            X509OcspVerifiedResponse::verify(noNonce, subject, issuer, optional);
            X509OcspVerifiedResponse::verify(otherNonce, subject, issuer, ignoring);
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, wrongRequired); } catch (e: CryptoAuthenticationException&) { nonces = nonces + 1; }
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, wrongOptional); } catch (e: CryptoAuthenticationException&) { nonces = nonces + 1; }
            try { X509OcspVerifiedResponse::verify(noNonce, subject, issuer, required); } catch (e: CryptoAuthenticationException&) { nonces = nonces + 1; }
            try { X509OcspVerifiedResponse::verify(otherNonce, subject, issuer, required); } catch (e: CryptoAuthenticationException&) { nonces = nonces + 1; }
            if (nonces == 4 && required.noncePolicy() == X509OcspNoncePolicy::Required &&
                    optional.noncePolicy() == X509OcspNoncePolicy::Optional && ignoring.noncePolicy() == X509OcspNoncePolicy::Ignore) {
                result = result | 8;
            }

            if (refused(osslNoNext(), 1750000000L)) result = result | 16;

            byKey: X509OcspResponse! = X509OcspResponse::load(osslByKey());
            X509OcspVerifiedResponse::verify(byKey, subject, issuer, required);
            if (byKey.responderIsKeyHash() && byKey.responderId().size == 20u && same(byKey.nonce(), nonceOf(16u)) &&
                    byKey.isRespondedBy(issuer) && !noNonce.hasNonce()) {
                result = result | 32;
            }

            invalid: int = 0;
            negative: X509OcspVerifyPolicy! = at(1750000000L);
            try { negative.skew(secs(-1L)); } catch (e: CryptoInvalidInputException&) { invalid = invalid + 1; }
            try { negative.maxAge(secs(-1L)); } catch (e: CryptoInvalidInputException&) { invalid = invalid + 1; }
            try { negative.requireNonce(new unsigned byte[0u]); } catch (e: CryptoInvalidInputException&) { invalid = invalid + 1; }
            try { negative.acceptNonce(new unsigned byte[33u]); } catch (e: CryptoInvalidInputException&) { invalid = invalid + 1; }
            if (invalid == 4) result = result | 64;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Distinct unsupported shapes, each refused with the precise error after earlier checks pass.
    // 1 a critical singleExtension, 2 several SingleResponses, 4 a responderID key hash of a key
    // that is not the issuer's, 8 a response produced after the evaluation instant plus skew,
    // 16 overflowing instants, skews and ages fail closed instead of wrapping, 32 a verified response
    // keeps its nondefault load policy (input and depth bounds)
    strictTest() : int {
        result: int = 0;
        try {
            issuer: X509Certificate! = ca();
            subject: X509Certificate! = leaf();
            policy: X509OcspVerifyPolicy! = at(1750000000L);

            singleCritical: X509OcspResponse! = X509OcspResponse::load(osslSingleCritical());
            singleRefused: bool = false;
            try { X509OcspVerifiedResponse::verify(singleCritical, subject, issuer, policy); } catch (e: CryptoUnsupportedException&) { singleRefused = true; }
            if (singleRefused && singleCritical.semantics() == X509OcspResponseSemantics::CriticalSingleExtension &&
                    singleCritical.isRespondedBy(issuer)) {
                result = result | 1;
            }

            multiple: X509OcspResponse! = X509OcspResponse::load(osslMultiple());
            multipleRefused: bool = false;
            try { X509OcspVerifiedResponse::verify(multiple, subject, issuer, policy); } catch (e: CryptoUnsupportedException&) { multipleRefused = true; }
            if (multipleRefused && multiple.semantics() == X509OcspResponseSemantics::MultipleResponses &&
                    multiple.isRespondedBy(issuer)) {
                result = result | 2;
            }

            foreignKey: X509OcspResponse! = X509OcspResponse::load(osslForeignKeyId());
            foreignRefused: bool = false;
            try { X509OcspVerifiedResponse::verify(foreignKey, subject, issuer, policy); } catch (e: CryptoUnsupportedException&) { foreignRefused = true; }
            if (foreignRefused && foreignKey.responderIsKeyHash() && !foreignKey.isRespondedBy(issuer) &&
                    foreignKey.semantics() == X509OcspResponseSemantics::Supported && !foreignKey.verifySignature(issuer)) {
                result = result | 4;
            }

            future: X509OcspResponse! = X509OcspResponse::load(osslFuture());
            early: X509OcspVerifyPolicy! = at(1700000500L);
            tolerant: X509OcspVerifyPolicy! = at(1700000500L);
            tolerant.skew(secs(500L));
            exact: X509OcspVerifyPolicy! = at(1700001000L);
            futureRefused: bool = false;
            try { X509OcspVerifiedResponse::verify(future, subject, issuer, early); } catch (e: CryptoStateException&) { futureRefused = true; }
            X509OcspVerifiedResponse::verify(future, subject, issuer, tolerant);
            X509OcspVerifiedResponse::verify(future, subject, issuer, exact);
            if (futureRefused && future.producedAt() == ts(1700001000L)) result = result | 8;

            response: X509OcspResponse! = X509OcspResponse::load(osslGood());
            extreme: int = 0;
            maxInstant: time::Instant = time::Instant::ofEpochSecond(9223372036854775807L);
            minInstant: time::Instant = time::Instant::ofEpochSecond(-9223372036854775807L);
            farFuture: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(maxInstant);
            nearFuture: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(maxInstant);
            nearFuture.skew(secs(1L));
            farPast: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(minInstant);
            farPast.skew(secs(1L));
            huge: X509OcspVerifyPolicy! = at(1750000000L);
            huge.skew(secs(9223372036854775807L));
            hugeAge: X509OcspVerifyPolicy! = at(1750000000L);
            hugeAge.maxAge(secs(9223372036854775807L));
            hugeBoth: X509OcspVerifyPolicy! = at(1750000000L);
            hugeBoth.maxAge(secs(9223372036854775807L));
            hugeBoth.skew(secs(1L));
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, farFuture); } catch (e: CryptoStateException&) { extreme = extreme + 1; }
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, nearFuture); } catch (e: CryptoStateException&) { extreme = extreme + 1; }
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, farPast); } catch (e: CryptoStateException&) { extreme = extreme + 1; }
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, huge); } catch (e: CryptoStateException&) { extreme = extreme + 1; }
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, hugeBoth); } catch (e: CryptoStateException&) { extreme = extreme + 1; }
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, hugeAge); } catch (e: CryptoStateException&) { extreme = extreme + 1; }
            if (extreme == 6) result = result | 16;

            limited: CryptoLoadPolicy = CryptoLoadPolicy::defaults().withMaxInput(2097152uL).withMaxDepth(24uL);
            loaded: X509OcspResponse! = X509OcspResponse::load(osslGood(), limited);
            checked: X509OcspVerifiedResponse! = X509OcspVerifiedResponse::verify(loaded, subject, issuer, policy);
            reloaded: X509OcspResponse! = checked.response();
            kept: CryptoLoadPolicy = reloaded.loadPolicy();
            if (reloaded.sameEncodingAs(loaded) && kept.maxInput() == 2097152uL && kept.maxDepth() == 24uL &&
                    loaded.loadPolicy().maxInput() == 2097152uL && X509OcspResponse::load(osslGood()).loadPolicy().maxInput() == 0uL) {
                result = result | 32;
            }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // Nanosecond-precise freshness: 1 thisUpdate and nextUpdate bounds, 2 skew in nanoseconds,
    // 4 maxAge in nanoseconds, 8 producedAt bound, 16 accessors keep whole-second instants
    nanosTest() : int {
        result: int = 0;
        try {
            issuer: X509Certificate! = ca();
            subject: X509Certificate! = leaf();
            response: X509OcspResponse! = X509OcspResponse::load(osslGood());
            one: time::Duration = time::Duration::ofNanos(1L);

            exactStart: X509OcspVerifyPolicy! = atNs(1700000000L, 0L);
            justBefore: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(ts(1700000000L).minus(one));
            exactEnd: X509OcspVerifyPolicy! = at(1800000000L);
            justAfter: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(ts(1800000000L).plus(one));
            refusals: int = 0;
            X509OcspVerifiedResponse::verify(response, subject, issuer, exactStart);
            X509OcspVerifiedResponse::verify(response, subject, issuer, exactEnd);
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, justBefore); } catch (e: CryptoStateException&) { refusals = refusals + 1; }
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, justAfter); } catch (e: CryptoStateException&) { refusals = refusals + 1; }
            if (refusals == 2) result = result | 1;

            earlySkewed: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(ts(1700000000L).minus(one));
            earlySkewed.skew(one);
            lateSkewed: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(ts(1800000000L).plus(one));
            lateSkewed.skew(one);
            tooEarly: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(ts(1700000000L).minus(one).minus(one));
            tooEarly.skew(one);
            tooLate: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(ts(1800000000L).plus(one).plus(one));
            tooLate.skew(one);
            skewRefusals: int = 0;
            X509OcspVerifiedResponse::verify(response, subject, issuer, earlySkewed);
            X509OcspVerifiedResponse::verify(response, subject, issuer, lateSkewed);
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, tooEarly); } catch (e: CryptoStateException&) { skewRefusals = skewRefusals + 1; }
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, tooLate); } catch (e: CryptoStateException&) { skewRefusals = skewRefusals + 1; }
            if (skewRefusals == 2) result = result | 2;

            ageOk: X509OcspVerifyPolicy! = at(1700001000L);
            ageOk.maxAge(secs(1000L));
            ageEdge: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(ts(1700001000L).plus(one));
            ageEdge.maxAge(secs(1000L));
            ageSkewed: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(ts(1700001000L).plus(one));
            ageSkewed.maxAge(secs(1000L));
            ageSkewed.skew(one);
            ageRefused: bool = false;
            X509OcspVerifiedResponse::verify(response, subject, issuer, ageOk);
            X509OcspVerifiedResponse::verify(response, subject, issuer, ageSkewed);
            try { X509OcspVerifiedResponse::verify(response, subject, issuer, ageEdge); } catch (e: CryptoStateException&) { ageRefused = true; }
            if (ageRefused) result = result | 4;

            future: X509OcspResponse! = X509OcspResponse::load(osslFuture());
            beforeProduced: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(ts(1700001000L).minus(one));
            skewProduced: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(ts(1700001000L).minus(one));
            skewProduced.skew(one);
            producedRefused: bool = false;
            try { X509OcspVerifiedResponse::verify(future, subject, issuer, beforeProduced); } catch (e: CryptoStateException&) { producedRefused = true; }
            X509OcspVerifiedResponse::verify(future, subject, issuer, skewProduced);
            if (producedRefused) result = result | 8;

            verified: X509OcspVerifiedResponse! = X509OcspVerifiedResponse::verify(response, subject, issuer, exactStart);
            if (verified.thisUpdate().nanoAdjustment() == 0 && verified.nextUpdate().nanoAdjustment() == 0 &&
                    verified.producedAt().nanoAdjustment() == 0) {
                result = result | 16;
            }
        } catch (x: CryptoException&) {
            return -1;
        } catch (x: time::TemporalArithmeticException&) {
            return -2;
        }
        return result;
    }
)K";

    return "    module __x509_ocsp_test__;\n    import k::crypto;\n" + source + body;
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

Bytes interopBytes(const char* name) {
    auto& h = harness();
    REQUIRE(h.jit);
    auto fn = h.jit->lookup_symbol<int(*)(unsigned int)>(name);
    REQUIRE(fn);
    int size = fn(0xFFFFFFFFu);
    REQUIRE(size > 0);
    Bytes der(static_cast<size_t>(size));
    for (int i = 0; i < size; ++i) {
        int value = fn(static_cast<unsigned int>(i));
        REQUIRE(value >= 0);
        der[static_cast<size_t>(i)] = static_cast<unsigned char>(value);
    }
    return der;
}

}  // namespace

TEST_CASE("X.509 OCSP requests are built, parsed and matched offline",
          "[crypto][x509][ocsp]") {
    CHECK(run("requestTest") == 63);
}

TEST_CASE("X.509 OCSP issuer linkage compares Names with RFC 4518 matching and fails closed",
          "[crypto][x509][ocsp][x509-name]") {
    CHECK(run("nameLinkageTest") == 15);
}

TEST_CASE("X.509 OCSP responses are parsed and verified against the issuer",
          "[crypto][x509][ocsp]") {
    CHECK(run("responseTest") == 255);
}

TEST_CASE("X.509 OCSP freshness, skew, age and nonce policies are explicit",
          "[crypto][x509][ocsp][policy]") {
    CHECK(run("policyTest") == 127);
}

TEST_CASE("X.509 OCSP freshness is nanosecond-precise",
          "[crypto][x509][ocsp][policy]") {
    CHECK(run("nanosTest") == 31);
}

TEST_CASE("X.509 OCSP refuses unsupported shapes precisely and keeps freshness overflow-safe",
          "[crypto][x509][ocsp][policy]") {
    CHECK(run("strictTest") == 63);
}

TEST_CASE("An OCSP request built by K is accepted by OpenSSL",
          "[crypto][x509][ocsp][interop]") {
    auto& h = harness();
    Bytes requestBytes = interopBytes("interopRequestByte");

    const unsigned char* p = requestBytes.data();
    RequestPtr request(d2i_OCSP_REQUEST(nullptr, &p, static_cast<long>(requestBytes.size())));
    REQUIRE(request != nullptr);
    REQUIRE(p == requestBytes.data() + requestBytes.size());
    REQUIRE(OCSP_request_onereq_count(request.get()) == 1);
    IdPtr expected(OCSP_cert_to_id(EVP_sha256(), h.fixtures.leaf.get(), h.fixtures.ca.get()));
    REQUIRE(expected != nullptr);
    CHECK(OCSP_id_cmp(OCSP_onereq_get0_id(OCSP_request_onereq_get0(request.get(), 0)), expected.get()) == 0);
    CHECK_FALSE(OCSP_request_is_signed(request.get()));
}
