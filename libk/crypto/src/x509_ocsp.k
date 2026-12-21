/*
 * K Language standard library -- basic offline X.509 OCSP (RFC 6960)
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

@ffi::Extern("C") private __k_x509_ocsp(op: int, data: const unsigned byte*, length: unsigned long,
    data2: const unsigned byte*, length2: unsigned long, data3: const unsigned byte*, length3: unsigned long,
    limits: const unsigned long*, a: unsigned long, num: long*, num2: long*, status: int*) : NativeSerBuffer*;

// Operation numbers of x509_ocsp_ffi.c (KO_OP_*). Certificates cross as DER.
// Requests: 0 load (returns the DER), 1 build (data = certificate, data2 = issuer, data3 = nonce,
// a = digest), 2 CertID DER, 3 digest id, 4 issuer name hash, 5 issuer key hash, 6 serial magnitude,
// 7 nonce (num = present), 8 signed (num), 9 semantics code, 10 CertID names data2 under issuer
// data3 (num), 11 hashes match issuer data2 (num).
// Responses: 20 load, 21 status, 22 semantics code, 23 producedAt, 24 thisUpdate, 25 nextUpdate
// (num2 = present), 26 certificate status (0 good, 1 revoked, 2 unknown), 27 revocation time,
// 28 reason (num2 = present), 29 nonce (num = present), 30 responder (num: 0 name DER, 1 key hash),
// 31 CertID DER, 32 signature algorithm DER, 33 signature, 34 embedded certificate count,
// 35 verify (data2 = issuer certificate, num = 1 when valid), 36 CertID names data2 under issuer
// data3 (num), 37 responder identifies issuer data2 (num).

private xoRaw(op: int, data: const unsigned byte[], data2: const unsigned byte[],
        data3: const unsigned byte[], policy: CryptoLoadPolicy, a: unsigned long, num: long*, num2: long*)
        : NativeSerBuffer* throws(CryptoException) {
    limits: unsigned long[]! = policy.toArray();
    try {
        status: int = 0;
        buffer: NativeSerBuffer* = __k_x509_ocsp(op, pwkdfData(data), (unsigned long) data.size,
            pwkdfData(data2), (unsigned long) data2.size, pwkdfData(data3), (unsigned long) data3.size,
            &limits[0u], a, num, num2, &status);
        serCheck(status);
        return buffer;
    } finally {
        delete limits;
    }
}

// Scalar query; the second scalar goes to num2.
private xoQuery(op: int, der: const unsigned byte[], data2: const unsigned byte[], data3: const unsigned byte[],
        policy: CryptoLoadPolicy, a: unsigned long, num2: long*) : long throws(CryptoException) {
    num: long = 0L;
    buffer: NativeSerBuffer* = xoRaw(op, der, data2, data3, policy, a, &num, num2);
    if (buffer != null) __k_ser_buf_release(buffer);
    return num;
}

private xoNumber(op: int, der: const unsigned byte[], policy: CryptoLoadPolicy) : long throws(CryptoException) {
    num2: long = 0L;
    return xoQuery(op, der, xbEmpty(), xbEmpty(), policy, 0uL, &num2);
}

private xoBytes(op: int, der: const unsigned byte[], policy: CryptoLoadPolicy) : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    num2: long = 0L;
    return x509Bytes(xoRaw(op, der, xbEmpty(), xbEmpty(), policy, 0uL, &num, &num2));
}

// The issuer of an OCSP answer is a CA certificate with a non-empty subject. This checks
// nothing about its validity period, key usage or trust.
private xoCheckIssuer(issuer: const X509Certificate&) throws(CryptoException) {
    if (!issuer.hasBasicConstraints()) throw CryptoInvalidInputException();
    constraints: X509BasicConstraints = issuer.basicConstraints();
    if (!constraints.isCa()) throw CryptoInvalidInputException();
    if (issuer.subject().rdnCount() == 0u) throw CryptoInvalidInputException();
}

// The certificate must name the issuer by an issuer DN matching the issuer subject (X509Name::compare; undecidable is
// CryptoUnsupportedException), carry a usable serial and
// bear a signature that verifies under the explicit issuer key. That signature check is the only
// proof of issuance: no validity period, chain, revocation or trust is evaluated. An invalid
// signature is CryptoAuthenticationException, an unsupported algorithm or key is
// CryptoUnsupportedException.
private xoCheckIdentity(certificate: const X509Certificate&, issuer: const X509Certificate&)
        throws(CryptoException) {
    xoCheckIssuer(issuer);
    if (certificate.serialNumberIsNegative()) throw CryptoInvalidInputException();
    if (!x509NameDerMatches(certificate.issuerDer(), issuer.subjectDer(), CryptoLoadPolicy::defaults())) {
        throw CryptoInvalidInputException();
    }
    status: X509SignatureStatus = certificate.verifySignatureBy(issuer);
    if (status == X509SignatureStatus::Unsupported) throw CryptoUnsupportedException();
    if (status != X509SignatureStatus::Valid) throw CryptoAuthenticationException();
}

/** Hash algorithm of the CertID (RFC 6960 section 4.1.1). SHA-1 is only an identifier hash here. */
public enum X509OcspDigest {
    Sha1;
    Sha256;
    Sha384;
    Sha512;
}

private xoDigestCode(digest: X509OcspDigest) : unsigned long {
    if (digest == X509OcspDigest::Sha1) return 0uL;
    if (digest == X509OcspDigest::Sha256) return 1uL;
    if (digest == X509OcspDigest::Sha384) return 2uL;
    return 3uL;
}

private xoDigestOf(code: long) : X509OcspDigest {
    if (code == 0L) return X509OcspDigest::Sha1;
    if (code == 1L) return X509OcspDigest::Sha256;
    if (code == 2L) return X509OcspDigest::Sha384;
    return X509OcspDigest::Sha512;
}

/** The status carried by an OCSP answer for the certificate. It is not a trust decision. */
public enum X509OcspCertificateStatus {
    Good;
    Revoked;
    Unknown;
}

/** OCSPResponseStatus (RFC 6960 section 4.2.1); only Successful responses carry certificate data. */
public enum X509OcspResponseStatus {
    Successful;
    MalformedRequest;
    InternalError;
    TryLater;
    SigRequired;
    Unauthorized;
}

/**
 * CRLReason values usable in a revoked OCSP status. removeFromCRL (8) is not representable:
 * reading such a reason throws CryptoUnsupportedException.
 */
public enum X509OcspRevocationReason {
    Unspecified;
    KeyCompromise;
    CaCompromise;
    AffiliationChanged;
    Superseded;
    CessationOfOperation;
    CertificateHold;
    PrivilegeWithdrawn;
    AaCompromise;
}

/**
 * Semantics of a request this library does not implement. A request that is not Supported
 * is reported as such by X509OcspRequest::semantics().
 */
public enum X509OcspRequestSemantics {
    Supported;
    CriticalExtension;
    CriticalSingleExtension;
}

/** As X509OcspRequestSemantics, for responses; anything but Supported is refused by verify (fail closed). */
public enum X509OcspResponseSemantics {
    Supported;
    CriticalExtension;
    CriticalSingleExtension;
    MultipleResponses;
}

/** How a nonce is checked by X509OcspVerifyPolicy. */
public enum X509OcspNoncePolicy {
    Ignore;
    Optional;
    Required;
}

private xoReasonCode(reason: X509OcspRevocationReason) : int {
    if (reason == X509OcspRevocationReason::Unspecified) return 0;
    if (reason == X509OcspRevocationReason::KeyCompromise) return 1;
    if (reason == X509OcspRevocationReason::CaCompromise) return 2;
    if (reason == X509OcspRevocationReason::AffiliationChanged) return 3;
    if (reason == X509OcspRevocationReason::Superseded) return 4;
    if (reason == X509OcspRevocationReason::CessationOfOperation) return 5;
    if (reason == X509OcspRevocationReason::CertificateHold) return 6;
    if (reason == X509OcspRevocationReason::PrivilegeWithdrawn) return 9;
    return 10;
}

private xoReasonOf(code: long) : X509OcspRevocationReason throws(CryptoException) {
    if (code == 0L) return X509OcspRevocationReason::Unspecified;
    if (code == 1L) return X509OcspRevocationReason::KeyCompromise;
    if (code == 2L) return X509OcspRevocationReason::CaCompromise;
    if (code == 3L) return X509OcspRevocationReason::AffiliationChanged;
    if (code == 4L) return X509OcspRevocationReason::Superseded;
    if (code == 5L) return X509OcspRevocationReason::CessationOfOperation;
    if (code == 6L) return X509OcspRevocationReason::CertificateHold;
    if (code == 9L) return X509OcspRevocationReason::PrivilegeWithdrawn;
    if (code == 10L) return X509OcspRevocationReason::AaCompromise;
    throw CryptoUnsupportedException();
}

private xoNonceCheck(nonce: const unsigned byte[]) throws(CryptoException) {
    if (nonce.size == 0u || nonce.size > 32u) throw CryptoInvalidInputException();
}

/**
 * An immutable, parsed OCSP request (RFC 6960 section 4.1) for one certificate. Loading
 * accepts one request as strict DER that re-encodes to the same octets; the exact DER is
 * retained and every accessor is a view of it. No network request is ever made.
 *
 * Rejected as malformed: trailing data, BER or non-minimal lengths, an explicit default
 * version, no request, a hash length that does not match the CertID algorithm, a negative
 * serial number, duplicated extensions, a nonce that is not an OCTET STRING of 1 to 32 octets.
 * Several requests or an unsupported CertID hash throw CryptoUnsupportedException; serial
 * numbers over 20 octets and over-large inputs throw CryptoLimitException.
 * A signed request loads (see isSigned) but its signature is never checked or required.
 */
public final class X509OcspRequest {
private:
    _der: unsigned byte[]!;
    _policy: CryptoLoadPolicy;

    X509OcspRequest(der: const unsigned byte[], policy: CryptoLoadPolicy) : _policy(policy) {
        _der = x509Copy(der);
    }
    X509OcspRequest(other: const X509OcspRequest&) -> delete;
    operator =(other: const X509OcspRequest&) -> delete;

    static _build(certificate: const X509Certificate&, issuer: const X509Certificate&, digest: X509OcspDigest,
            nonce: const unsigned byte[]) : X509OcspRequest! throws(CryptoException) {
        xoCheckIdentity(certificate, issuer);
        policy: CryptoLoadPolicy = CryptoLoadPolicy::defaults();
        num: long = 0L;
        num2: long = 0L;
        der: unsigned byte[]! = x509Bytes(xoRaw(1, certificate.der(), issuer.der(), nonce, policy,
            xoDigestCode(digest), &num, &num2));
        return new X509OcspRequest(der, policy);
    }
public:
    ~X509OcspRequest() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Loads one request as DER with the default limits. */
    static load(data: const unsigned byte[]) : X509OcspRequest! throws(CryptoException) {
        return load(data, CryptoLoadPolicy::defaults());
    }

    /** Loads one request as DER. Errors are listed in the class description. */
    static load(data: const unsigned byte[], policy: CryptoLoadPolicy) : X509OcspRequest! throws(CryptoException) {
        num: long = 0L;
        num2: long = 0L;
        der: unsigned byte[]! = x509Bytes(xoRaw(0, data, xbEmpty(), xbEmpty(), policy, 0uL, &num, &num2));
        return new X509OcspRequest(der, policy);
    }

    /**
     * Builds an unsigned request without a nonce, with a SHA-256 CertID. The certificate must
     * name the issuer by a matching issuer DN (X509Name::compare) and have a non-negative serial number, and
     * the issuer must be a CA with a non-empty subject (CryptoInvalidInputException). The
     * certificate signature must also verify under the issuer key (CryptoAuthenticationException;
     * CryptoUnsupportedException for an unsupported algorithm or key). Nothing else about the
     * certificate or the issuer is checked.
     */
    static build(certificate: const X509Certificate&, issuer: const X509Certificate&)
            : X509OcspRequest! throws(CryptoException) {
        return _build(certificate, issuer, X509OcspDigest::Sha256, xbEmpty());
    }

    /** As build(certificate, issuer) with an explicit CertID hash. */
    static build(certificate: const X509Certificate&, issuer: const X509Certificate&, digest: X509OcspDigest)
            : X509OcspRequest! throws(CryptoException) {
        return _build(certificate, issuer, digest, xbEmpty());
    }

    /**
     * As build(certificate, issuer, digest) with a caller-supplied nonce extension (RFC 8954):
     * 1 to 32 octets, otherwise CryptoInvalidInputException. The library draws no randomness
     * here: use a fresh value from SecureRandom for each request.
     */
    static build(certificate: const X509Certificate&, issuer: const X509Certificate&, digest: X509OcspDigest,
            nonce: const unsigned byte[]) : X509OcspRequest! throws(CryptoException) {
        xoNonceCheck(nonce);
        return _build(certificate, issuer, digest, nonce);
    }

    /** The exact DER encoding. */
    const der() : unsigned byte[]! { return x509Copy(_der); }
    /** Byte-for-byte DER equality. */
    const sameEncodingAs(other: const X509OcspRequest&) : bool { return x509Same(_der, other._der); }

    /** Classification of the request; anything but Supported cannot be answered by this library. */
    const semantics() : X509OcspRequestSemantics throws(CryptoException) {
        code: long = xoNumber(9, _der, _policy);
        if (code == 1L) return X509OcspRequestSemantics::CriticalExtension;
        if (code == 2L) return X509OcspRequestSemantics::CriticalSingleExtension;
        return X509OcspRequestSemantics::Supported;
    }
    const isSupported() : bool throws(CryptoException) { return xoNumber(9, _der, _policy) == 0L; }

    /** The exact DER of the CertID. */
    const certIdDer() : unsigned byte[]! throws(CryptoException) { return xoBytes(2, _der, _policy); }
    const digest() : X509OcspDigest throws(CryptoException) { return xoDigestOf(xoNumber(3, _der, _policy)); }
    const issuerNameHash() : unsigned byte[]! throws(CryptoException) { return xoBytes(4, _der, _policy); }
    const issuerKeyHash() : unsigned byte[]! throws(CryptoException) { return xoBytes(5, _der, _policy); }
    /** Serial number as a big-endian magnitude (zero is one zero octet). */
    const serialNumber() : unsigned byte[]! throws(CryptoException) { return xoBytes(6, _der, _policy); }

    const hasNonce() : bool throws(CryptoException) { return xoNumber(7, _der, _policy) != 0L; }
    /** The nonce octets; CryptoInvalidInputException when absent (see hasNonce). */
    const nonce() : unsigned byte[]! throws(CryptoException) {
        if (!hasNonce()) throw CryptoInvalidInputException();
        return xoBytes(7, _der, _policy);
    }
    /** True when the request carries an optionalSignature; it is neither checked nor required. */
    const isSigned() : bool throws(CryptoException) { return xoNumber(8, _der, _policy) != 0L; }

    /**
     * True when the CertID identifies this certificate under this issuer: same hash algorithm,
     * issuer name hash, issuer key hash and serial number. Nothing else is checked.
     */
    const matches(certificate: const X509Certificate&, issuer: const X509Certificate&) : bool throws(CryptoException) {
        num2: long = 0L;
        return xoQuery(10, _der, certificate.der(), issuer.der(), _policy, 0uL, &num2) != 0L;
    }

    /** True when the issuer name and key hashes of the CertID are those of this issuer certificate. */
    const isIssuedBy(issuer: const X509Certificate&) : bool throws(CryptoException) {
        num2: long = 0L;
        return xoQuery(11, _der, issuer.der(), xbEmpty(), _policy, 0uL, &num2) != 0L;
    }
}

/**
 * An immutable, parsed OCSP response (RFC 6960 section 4.2). Loading accepts one response as
 * strict DER that re-encodes to the same octets, with a BasicOCSPResponse when successful;
 * the exact DER is retained and every accessor is a view of it.
 *
 * Loading and inspecting a response is not trusting it: nothing has been checked against any
 * issuer, certificate, request or time. Use X509OcspVerifiedResponse::verify.
 *
 * Rejected as malformed: trailing data, BER or non-minimal lengths, a successful response
 * without responseBytes, responseBytes on an error status, no SingleResponse, times that are
 * not GeneralizedTime in Zulu without fractions, nextUpdate before thisUpdate, undefined
 * reason codes, duplicated extensions, a malformed nonce. A responseType other than
 * id-pkix-ocsp-basic throws CryptoUnsupportedException. Several SingleResponses and critical
 * extensions load and are classified by semantics(). Accessors on a response that is not
 * Successful throw CryptoInvalidInputException.
 */
public final class X509OcspResponse {
private:
    _der: unsigned byte[]!;
    _policy: CryptoLoadPolicy;

    X509OcspResponse(der: const unsigned byte[], policy: CryptoLoadPolicy) : _policy(policy) {
        _der = x509Copy(der);
    }
    X509OcspResponse(other: const X509OcspResponse&) -> delete;
    operator =(other: const X509OcspResponse&) -> delete;
public:
    ~X509OcspResponse() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Loads one response as DER with the default limits. */
    static load(data: const unsigned byte[]) : X509OcspResponse! throws(CryptoException) {
        return load(data, CryptoLoadPolicy::defaults());
    }

    static load(data: const unsigned byte[], policy: CryptoLoadPolicy) : X509OcspResponse! throws(CryptoException) {
        num: long = 0L;
        num2: long = 0L;
        der: unsigned byte[]! = x509Bytes(xoRaw(20, data, xbEmpty(), xbEmpty(), policy, 0uL, &num, &num2));
        return new X509OcspResponse(der, policy);
    }

    /** The exact DER encoding. */
    const der() : unsigned byte[]! { return x509Copy(_der); }
    /** The load policy this response was loaded with. */
    const loadPolicy() : CryptoLoadPolicy { return _policy; }
    const sameEncodingAs(other: const X509OcspResponse&) : bool { return x509Same(_der, other._der); }

    const status() : X509OcspResponseStatus throws(CryptoException) {
        code: long = xoNumber(21, _der, _policy);
        if (code == 1L) return X509OcspResponseStatus::MalformedRequest;
        if (code == 2L) return X509OcspResponseStatus::InternalError;
        if (code == 3L) return X509OcspResponseStatus::TryLater;
        if (code == 5L) return X509OcspResponseStatus::SigRequired;
        if (code == 6L) return X509OcspResponseStatus::Unauthorized;
        return X509OcspResponseStatus::Successful;
    }
    const isSuccessful() : bool throws(CryptoException) { return xoNumber(21, _der, _policy) == 0L; }

    /** Classification of a successful response; anything but Supported is refused by verify. */
    const semantics() : X509OcspResponseSemantics throws(CryptoException) {
        code: long = xoNumber(22, _der, _policy);
        if (code == 1L) return X509OcspResponseSemantics::CriticalExtension;
        if (code == 2L) return X509OcspResponseSemantics::CriticalSingleExtension;
        if (code == 3L) return X509OcspResponseSemantics::MultipleResponses;
        return X509OcspResponseSemantics::Supported;
    }

    /**
     * producedAt, thisUpdate and nextUpdate. The encoded GeneralizedTime has whole seconds, so
     * these instants have no sub-second part.
     */
    const producedAt() : time::Instant throws(CryptoException) { return x509InstantFromPosix(xoNumber(23, _der, _policy)); }
    const thisUpdate() : time::Instant throws(CryptoException) { return x509InstantFromPosix(xoNumber(24, _der, _policy)); }
    const hasNextUpdate() : bool throws(CryptoException) {
        num2: long = 0L;
        xoQuery(25, _der, xbEmpty(), xbEmpty(), _policy, 0uL, &num2);
        return num2 != 0L;
    }
    /** nextUpdate; CryptoInvalidInputException when absent (see hasNextUpdate). */
    const nextUpdate() : time::Instant throws(CryptoException) {
        num2: long = 0L;
        value: long = xoQuery(25, _der, xbEmpty(), xbEmpty(), _policy, 0uL, &num2);
        if (num2 == 0L) throw CryptoInvalidInputException();
        return x509InstantFromPosix(value);
    }

    /** The status reported for the single certificate of the response. */
    const certificateStatus() : X509OcspCertificateStatus throws(CryptoException) {
        code: long = xoNumber(26, _der, _policy);
        if (code == 0L) return X509OcspCertificateStatus::Good;
        if (code == 1L) return X509OcspCertificateStatus::Revoked;
        return X509OcspCertificateStatus::Unknown;
    }
    /** Revocation time; CryptoInvalidInputException unless the status is Revoked. */
    const revocationTime() : time::Instant throws(CryptoException) { return x509InstantFromPosix(xoNumber(27, _der, _policy)); }
    const hasRevocationReason() : bool throws(CryptoException) {
        num2: long = 0L;
        xoQuery(28, _der, xbEmpty(), xbEmpty(), _policy, 0uL, &num2);
        return num2 != 0L;
    }
    /** The reason; CryptoInvalidInputException when absent, CryptoUnsupportedException for removeFromCRL. */
    const revocationReason() : X509OcspRevocationReason throws(CryptoException) {
        num2: long = 0L;
        code: long = xoQuery(28, _der, xbEmpty(), xbEmpty(), _policy, 0uL, &num2);
        if (num2 == 0L) throw CryptoInvalidInputException();
        return xoReasonOf(code);
    }

    const hasNonce() : bool throws(CryptoException) { return xoNumber(29, _der, _policy) != 0L; }
    const nonce() : unsigned byte[]! throws(CryptoException) {
        if (!hasNonce()) throw CryptoInvalidInputException();
        return xoBytes(29, _der, _policy);
    }

    /** True when the responderID is a key hash, false when it is a name. */
    const responderIsKeyHash() : bool throws(CryptoException) { return xoNumber(30, _der, _policy) != 0L; }
    /** The responderID: a Name DER, or the SHA-1 key hash (see responderIsKeyHash). */
    const responderId() : unsigned byte[]! throws(CryptoException) { return xoBytes(30, _der, _policy); }

    /** The exact DER of the CertID of the single response. */
    const certIdDer() : unsigned byte[]! throws(CryptoException) { return xoBytes(31, _der, _policy); }
    const signatureAlgorithmDer() : unsigned byte[]! throws(CryptoException) { return xoBytes(32, _der, _policy); }
    /** BIT STRING octets (the zero unused-bits octet is omitted). */
    const signature() : unsigned byte[]! throws(CryptoException) { return xoBytes(33, _der, _policy); }
    /** Number of certificates embedded in the response. They are never used or trusted. */
    const embeddedCertificateCount() : unsigned int throws(CryptoException) {
        return (unsigned int) xoNumber(34, _der, _policy);
    }

    /**
     * True when the CertID of the response identifies this certificate under this issuer.
     * An unsupported CertID hash throws CryptoUnsupportedException.
     */
    const matches(certificate: const X509Certificate&, issuer: const X509Certificate&) : bool throws(CryptoException) {
        num2: long = 0L;
        return xoQuery(36, _der, certificate.der(), issuer.der(), _policy, 0uL, &num2) != 0L;
    }

    /** True when the responderID names this issuer (its subject DN, or the SHA-1 of its key bits). */
    const isRespondedBy(issuer: const X509Certificate&) : bool throws(CryptoException) {
        num2: long = 0L;
        return xoQuery(37, _der, issuer.der(), xbEmpty(), _policy, 0uL, &num2) != 0L;
    }

    /**
     * True when the signature verifies under the issuer certificate's public key. This is the
     * signature alone: no responder, identity, nonce or freshness check. Signature algorithms
     * other than EdDSA, ECDSA or RSA (PKCS#1 or PSS) with SHA-2 throw CryptoUnsupportedException,
     * as does an unsupported key; a key outside the load policy throws a CryptoException.
     */
    const verifySignature(issuer: const X509Certificate&) : bool throws(CryptoException) {
        num2: long = 0L;
        return xoQuery(35, _der, issuer.der(), xbEmpty(), _policy, 0uL, &num2) != 0L;
    }
}

/**
 * Explicit evaluation rules of X509OcspVerifiedResponse::verify: the instant, an optional
 * clock skew, an optional maximum age and the nonce policy. Nothing is implicit: there is no
 * default clock and the default nonce policy is Ignore.
 */
public final class X509OcspVerifyPolicy {
private:
    _time: time::Instant;
    _skew: time::Duration;
    _maxAge: time::Duration;
    _hasMaxAge: bool;
    _nonceMode: int;
    _nonce: unsigned byte[]!;

    X509OcspVerifyPolicy(time: const time::Instant&)
        : _time(time), _skew(time::Duration::zero()), _maxAge(time::Duration::zero()), _hasMaxAge(false), _nonceMode(0) {
        _nonce = xbEmpty();
    }
    X509OcspVerifyPolicy(other: const X509OcspVerifyPolicy&) -> delete;
    operator =(other: const X509OcspVerifyPolicy&) -> delete;
public:
    ~X509OcspVerifyPolicy() {
        if (_nonce != null) {
            delete _nonce;
            _nonce = null;
        }
    }

    /** A policy evaluating freshness at this explicit instant. */
    static atTime(instant: const time::Instant&) : X509OcspVerifyPolicy! {
        return new X509OcspVerifyPolicy(instant);
    }

    /** Tolerated clock difference (non-negative), applied to thisUpdate, nextUpdate and producedAt. */
    skew(duration: const time::Duration&) : X509OcspVerifyPolicy& throws(CryptoException) {
        if (duration.isNegative()) throw CryptoInvalidInputException();
        _skew = duration;
        return this;
    }

    /** Maximum age (non-negative) of thisUpdate at the evaluation instant. */
    maxAge(duration: const time::Duration&) : X509OcspVerifyPolicy& throws(CryptoException) {
        if (duration.isNegative()) throw CryptoInvalidInputException();
        _maxAge = duration;
        _hasMaxAge = true;
        return this;
    }

    /** The response must echo exactly this request nonce (1 to 32 octets). */
    requireNonce(nonce: const unsigned byte[]) : X509OcspVerifyPolicy& throws(CryptoException) {
        xoNonceCheck(nonce);
        delete _nonce;
        _nonce = x509Copy(nonce);
        _nonceMode = 2;
        return this;
    }

    /** A nonce in the response must equal this request nonce; a response without nonce is accepted. */
    acceptNonce(nonce: const unsigned byte[]) : X509OcspVerifyPolicy& throws(CryptoException) {
        xoNonceCheck(nonce);
        delete _nonce;
        _nonce = x509Copy(nonce);
        _nonceMode = 1;
        return this;
    }

    const evaluationTime() : time::Instant { return _time; }
    const clockSkew() : time::Duration { return _skew; }
    /** The maximum age, or -1 when unlimited. */
    const hasMaximumAge() : bool { return _hasMaxAge; }
    const maximumAge() : time::Duration { return _maxAge; }
    const noncePolicy() : X509OcspNoncePolicy {
        if (_nonceMode == 2) return X509OcspNoncePolicy::Required;
        if (_nonceMode == 1) return X509OcspNoncePolicy::Optional;
        return X509OcspNoncePolicy::Ignore;
    }
    const expectedNonce() : unsigned byte[]! { return x509Copy(_nonce); }
}

/**
 * A basic OCSP response whose signature, issuer, certificate identity, nonce and freshness were
 * checked against one certificate, one issuer certificate and an explicit policy. verify()
 * checks, in order, and throws on the first failure:
 *  1. the response is Successful (CryptoStateException otherwise);
 *  2. its semantics are Supported: exactly one SingleResponse and no critical extension
 *     (CryptoUnsupportedException);
 *  3. the issuer is a CA with a non-empty subject, the certificate names it by a matching
 *     issuer DN (X509Name::compare) and has a non-negative serial number (CryptoInvalidInputException), and its
 *     own signature verifies under the issuer key (CryptoAuthenticationException; an
 *     unsupported algorithm or key throws CryptoUnsupportedException). That signature is the
 *     only proof of issuance: no validity period, chain, revocation or trust is evaluated;
 *  4. the responderID names the issuer itself, by subject DN or SHA-1 key hash; any other
 *     responder is a delegated responder and is unsupported (CryptoUnsupportedException).
 *     Certificates embedded in the response are never used;
 *  5. the signature verifies under the issuer key (CryptoAuthenticationException; an
 *     unsupported algorithm or key throws CryptoUnsupportedException);
 *  6. the CertID identifies the certificate under the issuer (CryptoInvalidInputException);
 *  7. the nonce policy holds: Required needs a response nonce equal to the expected one,
 *     Optional only rejects a different nonce (CryptoAuthenticationException);
 *  8. freshness, with nanosecond precision: thisUpdate <= at + skew, at - skew <= nextUpdate,
 *     producedAt <= at + skew, and at <= thisUpdate + maxAge + skew when set; an arithmetic
 *     overflow while forming a bound, or a missing nextUpdate, fails closed
 *     (CryptoStateException).
 *
 * The status Good only repeats what the issuer signed about this serial at that time: it is
 * not a claim that the certificate is valid, chained or trusted, and nothing here validates the
 * issuer certificate (validity period, chain, trust anchor), fetches anything or reads a clock.
 */
public final class X509OcspVerifiedResponse {
private:
    _der: unsigned byte[]!;
    _policy: CryptoLoadPolicy;
    _status: int;
    _revokedAt: time::Instant;
    _hasReason: bool;
    _reason: long;
    _producedAt: time::Instant;
    _thisUpdate: time::Instant;
    _nextUpdate: time::Instant;
    _hasNonce: bool;

    X509OcspVerifiedResponse(der: const unsigned byte[], policy: CryptoLoadPolicy, status: int,
            revokedAt: const time::Instant&, hasReason: bool, reason: long, producedAt: const time::Instant&,
            thisUpdate: const time::Instant&, nextUpdate: const time::Instant&, hasNonce: bool)
        : _policy(policy), _status(status), _revokedAt(revokedAt), _hasReason(hasReason), _reason(reason),
          _producedAt(producedAt), _thisUpdate(thisUpdate), _nextUpdate(nextUpdate), _hasNonce(hasNonce) {
        _der = x509Copy(der);
    }
    X509OcspVerifiedResponse(other: const X509OcspVerifiedResponse&) -> delete;
    operator =(other: const X509OcspVerifiedResponse&) -> delete;
public:
    ~X509OcspVerifiedResponse() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Verifies the response; see the class description. */
    static verify(response: const X509OcspResponse&, certificate: const X509Certificate&,
            issuer: const X509Certificate&, policy: const X509OcspVerifyPolicy&)
            : X509OcspVerifiedResponse! throws(CryptoException) {
        if (!response.isSuccessful()) throw CryptoStateException();
        if (response.semantics() != X509OcspResponseSemantics::Supported) throw CryptoUnsupportedException();
        xoCheckIdentity(certificate, issuer);
        if (!response.isRespondedBy(issuer)) throw CryptoUnsupportedException();
        if (!response.verifySignature(issuer)) throw CryptoAuthenticationException();
        if (!response.matches(certificate, issuer)) throw CryptoInvalidInputException();

        nonceMode: int = 0;
        if (policy.noncePolicy() == X509OcspNoncePolicy::Required) nonceMode = 2;
        else if (policy.noncePolicy() == X509OcspNoncePolicy::Optional) nonceMode = 1;
        hasNonce: bool = response.hasNonce();
        if (nonceMode == 2 && !hasNonce) throw CryptoAuthenticationException();
        if (nonceMode != 0 && hasNonce && !x509Same(response.nonce(), policy.expectedNonce())) {
            throw CryptoAuthenticationException();
        }

        at: time::Instant = policy.evaluationTime();
        skew: time::Duration = policy.clockSkew();
        thisUpdate: time::Instant = response.thisUpdate();
        producedAt: time::Instant = response.producedAt();
        if (!response.hasNextUpdate()) throw CryptoStateException();
        nextUpdate: time::Instant = response.nextUpdate();
        // Any overflow while forming a bound fails closed.
        try {
            earliest: time::Instant = at.plus(skew);
            latest: time::Instant = at.minus(skew);
            if (earliest < thisUpdate || latest > nextUpdate || earliest < producedAt) throw CryptoStateException();
            if (policy.hasMaximumAge()) {
                oldest: time::Instant = thisUpdate.plus(policy.maximumAge()).plus(skew);
                if (at > oldest) throw CryptoStateException();
            }
        } catch (e: time::TemporalArithmeticException&) {
            throw CryptoStateException();
        }

        status: X509OcspCertificateStatus = response.certificateStatus();
        statusCode: int = 2;
        revokedAt: time::Instant = time::Instant::epoch();
        hasReason: bool = false;
        reason: long = 0L;
        if (status == X509OcspCertificateStatus::Good) {
            statusCode = 0;
        } else if (status == X509OcspCertificateStatus::Revoked) {
            statusCode = 1;
            revokedAt = response.revocationTime();
            hasReason = response.hasRevocationReason();
            if (hasReason) reason = (long) xoReasonCode(response.revocationReason());
        }
        return new X509OcspVerifiedResponse(response.der(), response.loadPolicy(), statusCode, revokedAt,
            hasReason, reason, response.producedAt(), thisUpdate, nextUpdate, hasNonce);
    }

    const certificateStatus() : X509OcspCertificateStatus {
        if (_status == 0) return X509OcspCertificateStatus::Good;
        if (_status == 1) return X509OcspCertificateStatus::Revoked;
        return X509OcspCertificateStatus::Unknown;
    }
    const isGood() : bool { return _status == 0; }
    const isRevoked() : bool { return _status == 1; }
    const isUnknown() : bool { return _status == 2; }

    /** Revocation time; CryptoInvalidInputException unless Revoked. */
    const revocationTime() : time::Instant throws(CryptoException) {
        if (_status != 1) throw CryptoInvalidInputException();
        return _revokedAt;
    }
    const hasRevocationReason() : bool { return _hasReason; }
    const revocationReason() : X509OcspRevocationReason throws(CryptoException) {
        if (!_hasReason) throw CryptoInvalidInputException();
        return xoReasonOf(_reason);
    }

    const producedAt() : time::Instant { return _producedAt; }
    const thisUpdate() : time::Instant { return _thisUpdate; }
    const nextUpdate() : time::Instant { return _nextUpdate; }
    /** True when the response carried a nonce (it matched the policy). */
    const hasNonce() : bool { return _hasNonce; }
    /** A new independent copy of the verified response for inspection. */
    const response() : X509OcspResponse! throws(CryptoException) {
        return X509OcspResponse::load(_der, _policy);
    }
}
