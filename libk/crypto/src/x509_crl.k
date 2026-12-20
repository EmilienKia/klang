/*
 * K Language standard library -- X.509 certificate revocation lists (direct, complete)
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

@ffi::Extern("C") private __k_x509_crl(op: int, data: const unsigned byte*, length: unsigned long,
    data2: const unsigned byte*, length2: unsigned long, encoding: int, limits: const unsigned long*,
    a: unsigned long, num: long*, num2: long*, status: int*) : NativeSerBuffer*;

// Operation numbers of x509_crl_ffi.c (KC_OP_*).
// 0 load (returns the DER), 1 TBS, 2 signature algorithm DER, 3 signature, 4 issuer,
// 5 version (1 or 2), 6 thisUpdate, 7 nextUpdate (num2 = present), 8 entry count,
// 9 entry serial magnitude, 10 entry revocation time, 11 entry reason (num2 = present),
// 12 entry invalidity date (num2 = present), 13 extension count, 14 OID, 15 critical,
// 16 value, 17 PEM, 18 cRLNumber magnitude (num = present), 19 AKI key id (num = AKI present,
// num2 = key id present), 20 semantics code, 21 signature algorithms match, 22 verify
// (data2 = issuer SPKI, num = 1 when valid), 23 lookup (data2 = serial, num = index + 1),
// 24 signature algorithm OID, 25 TBS signature algorithm DER.

private xcRaw(op: int, data: const unsigned byte[], data2: const unsigned byte[], encoding: int,
        policy: CryptoLoadPolicy, a: unsigned long, num: long*, num2: long*)
        : NativeSerBuffer* throws(CryptoException) {
    limits: unsigned long[]! = policy.toArray();
    try {
        status: int = 0;
        buffer: NativeSerBuffer* = __k_x509_crl(op, pwkdfData(data), (unsigned long) data.size,
            pwkdfData(data2), (unsigned long) data2.size, encoding, &limits[0u], a, num, num2, &status);
        serCheck(status);
        return buffer;
    } finally {
        delete limits;
    }
}

// Scalar query; the second scalar goes to num2.
private xcQuery(op: int, der: const unsigned byte[], data2: const unsigned byte[],
        policy: CryptoLoadPolicy, a: unsigned long, num2: long*) : long throws(CryptoException) {
    num: long = 0L;
    buffer: NativeSerBuffer* = xcRaw(op, der, data2, 0, policy, a, &num, num2);
    if (buffer != null) __k_ser_buf_release(buffer);
    return num;
}

private xcNumber(op: int, der: const unsigned byte[], policy: CryptoLoadPolicy, a: unsigned long)
        : long throws(CryptoException) {
    num2: long = 0L;
    return xcQuery(op, der, xbEmpty(), policy, a, &num2);
}

private xcBytes(op: int, der: const unsigned byte[], policy: CryptoLoadPolicy, a: unsigned long)
        : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    num2: long = 0L;
    return x509Bytes(xcRaw(op, der, xbEmpty(), 0, policy, a, &num, &num2));
}

private xcString(op: int, der: const unsigned byte[], policy: CryptoLoadPolicy, a: unsigned long)
        : String throws(CryptoException) {
    num: long = 0L;
    num2: long = 0L;
    return x509String(xcRaw(op, der, xbEmpty(), 0, policy, a, &num, &num2));
}

/**
 * CRLReason values (RFC 5280 section 5.3.1). removeFromCRL (8) is only meaningful in a delta
 * CRL and is therefore not representable: a complete CRL carrying it is classified as
 * X509CrlSemantics::RemovedFromCrl.
 */
public enum X509CrlReason {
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
 * Why a loaded CRL is, or is not, a direct complete CRL this library can consult. Anything
 * but DirectComplete is refused by X509VerifiedCrl::verify (fail closed).
 */
public enum X509CrlSemantics {
    DirectComplete;
    DeltaCrl;
    IssuingDistributionPoint;
    UnknownCriticalExtension;
    IndirectEntry;
    UnknownCriticalEntryExtension;
    RemovedFromCrl;
}

private xcReasonCode(reason: X509CrlReason) : int {
    if (reason == X509CrlReason::Unspecified) return 0;
    if (reason == X509CrlReason::KeyCompromise) return 1;
    if (reason == X509CrlReason::CaCompromise) return 2;
    if (reason == X509CrlReason::AffiliationChanged) return 3;
    if (reason == X509CrlReason::Superseded) return 4;
    if (reason == X509CrlReason::CessationOfOperation) return 5;
    if (reason == X509CrlReason::CertificateHold) return 6;
    if (reason == X509CrlReason::PrivilegeWithdrawn) return 9;
    return 10;
}

private xcReasonOf(code: long) : X509CrlReason throws(CryptoException) {
    if (code == 0L) return X509CrlReason::Unspecified;
    if (code == 1L) return X509CrlReason::KeyCompromise;
    if (code == 2L) return X509CrlReason::CaCompromise;
    if (code == 3L) return X509CrlReason::AffiliationChanged;
    if (code == 4L) return X509CrlReason::Superseded;
    if (code == 5L) return X509CrlReason::CessationOfOperation;
    if (code == 6L) return X509CrlReason::CertificateHold;
    if (code == 9L) return X509CrlReason::PrivilegeWithdrawn;
    if (code == 10L) return X509CrlReason::AaCompromise;
    throw CryptoUnsupportedException();
}

private xcSemanticsOf(code: long) : X509CrlSemantics {
    if (code == 1L) return X509CrlSemantics::DeltaCrl;
    if (code == 2L) return X509CrlSemantics::IssuingDistributionPoint;
    if (code == 3L) return X509CrlSemantics::UnknownCriticalExtension;
    if (code == 4L) return X509CrlSemantics::IndirectEntry;
    if (code == 5L) return X509CrlSemantics::UnknownCriticalEntryExtension;
    if (code == 6L) return X509CrlSemantics::RemovedFromCrl;
    return X509CrlSemantics::DirectComplete;
}

// Big-endian magnitude without leading zero octets: 1 to 20 octets, never zero.
private xcMagnitude(value: const unsigned byte[]) : unsigned byte[]! throws(CryptoException) {
    skip: unsigned int = 0u;
    while (skip < value.size && (unsigned int) value[skip] == 0u) ++skip;
    size: unsigned int = value.size - skip;
    if (size == 0u || size > 20u) throw CryptoInvalidInputException();
    result: unsigned byte[]! = new unsigned byte[size];
    i: unsigned int = 0u;
    while (i < size) {
        result[i] = value[skip + i];
        ++i;
    }
    return result;
}

// The key identifier an issuing certificate is known by: its SKI, else SHA-1 of its key bits.
private xcIssuerKeyId(issuer: const X509Certificate&) : unsigned byte[]! throws(CryptoException) {
    if (issuer.hasSubjectKeyIdentifier()) return issuer.subjectKeyIdentifier();
    num: long = 0L;
    return xbCall(10, issuer.subjectPublicKeyInfoDer(), xbEmpty(), 0L, &num);
}

// A CRL issuer certificate must be a CA with a non-empty subject, and its keyUsage, when present,
// must assert cRLSign. This checks nothing about its validity period or trust.
private xcCheckIssuerCertificate(issuer: const X509Certificate&) throws(CryptoException) {
    if (!issuer.hasBasicConstraints()) throw CryptoInvalidInputException();
    constraints: X509BasicConstraints = issuer.basicConstraints();
    if (!constraints.isCa()) throw CryptoInvalidInputException();
    if (issuer.hasKeyUsage() && !issuer.keyUsage().has(X509KeyUsageBit::CrlSign)) {
        throw CryptoInvalidInputException();
    }
    if (issuer.subject().rdnCount() == 0u) throw CryptoInvalidInputException();
}

/**
 * An immutable, parsed X.509 CRL (RFC 5280 section 5). Loading accepts one list as strict DER
 * or as a single PEM "X509 CRL" block and validates the whole structure, every revoked entry
 * and every extension; the exact DER is retained and every accessor is a view of it.
 *
 * Loading and inspecting a CRL is not trusting it. A loaded CRL has not been checked against
 * any issuer, any time, or any certificate: use X509VerifiedCrl::verify for that.
 *
 * Rejected as malformed: trailing data, BER or non-minimal lengths, an empty issuer, an empty
 * revokedCertificates list, a version other than v2 (or an explicit v1), extensions or entry
 * extensions in a v1 list, negative or non-minimal serial numbers, duplicated extensions,
 * critical cRLNumber or authorityKeyIdentifier, malformed reason codes or times.
 * Serial numbers and CRL numbers over 20 octets and lists over 65536 entries throw
 * CryptoLimitException.
 */
public final class X509Crl {
private:
    _der: unsigned byte[]!;
    _policy: CryptoLoadPolicy;

    X509Crl(der: const unsigned byte[], policy: CryptoLoadPolicy) : _policy(policy) {
        _der = x509Copy(der);
    }
    X509Crl(other: const X509Crl&) -> delete;
    operator =(other: const X509Crl&) -> delete;
public:
    ~X509Crl() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Loads one CRL, detecting DER or PEM, with the default limits. */
    static load(data: const unsigned byte[]) : X509Crl! throws(CryptoException) {
        return load(data, CryptoEncoding::Auto, CryptoLoadPolicy::defaults());
    }

    /**
     * Loads one CRL. The encoding is Auto, Der or Pem; any other value throws
     * CryptoInvalidInputException. Structural errors throw CryptoMalformedInputException,
     * exceeded limits CryptoLimitException, a PEM block with another label
     * CryptoUnsupportedException. The signature is not checked here.
     */
    static load(data: const unsigned byte[], encoding: CryptoEncoding, policy: CryptoLoadPolicy)
            : X509Crl! throws(CryptoException) {
        id: int = 0;
        if (encoding == CryptoEncoding::Der) id = 1;
        else if (encoding == CryptoEncoding::Pem) id = 2;
        else if (encoding != CryptoEncoding::Auto) throw CryptoInvalidInputException();
        num: long = 0L;
        num2: long = 0L;
        der: unsigned byte[]! = x509Bytes(xcRaw(0, data, xbEmpty(), id, policy, 0uL, &num, &num2));
        return new X509Crl(der, policy);
    }

    /** The load policy this CRL was loaded with; it governs every later inspection of it. */
    const loadPolicy() : CryptoLoadPolicy { return _policy; }
    /** The exact DER encoding. */
    const der() : unsigned byte[]! { return x509Copy(_der); }
    /** PEM text ("X509 CRL" label, 64-column lines) of the exact DER. */
    const pem() : unsigned byte[]! throws(CryptoException) { return xcBytes(17, _der, _policy, 0uL); }
    /** The exact DER of the signed TBSCertList. */
    const tbsDer() : unsigned byte[]! throws(CryptoException) { return xcBytes(1, _der, _policy, 0uL); }
    /** Byte-for-byte DER equality. */
    const sameEncodingAs(other: const X509Crl&) : bool { return x509Same(_der, other._der); }

    /** 1 (no version field) or 2 (v2). */
    const version() : int throws(CryptoException) { return (int) xcNumber(5, _der, _policy, 0uL); }

    /** DER of the outer signatureAlgorithm AlgorithmIdentifier. */
    const signatureAlgorithmDer() : unsigned byte[]! throws(CryptoException) { return xcBytes(2, _der, _policy, 0uL); }
    const signatureAlgorithmOid() : String throws(CryptoException) { return xcString(24, _der, _policy, 0uL); }
    /** True when the TBS and outer signature algorithm identifiers are byte-identical. */
    const signatureAlgorithmsMatch() : bool throws(CryptoException) { return xcNumber(21, _der, _policy, 0uL) != 0L; }
    /** BIT STRING octets (the zero unused-bits octet is omitted). */
    const signature() : unsigned byte[]! throws(CryptoException) { return xcBytes(3, _der, _policy, 0uL); }

    const issuerDer() : unsigned byte[]! throws(CryptoException) { return xcBytes(4, _der, _policy, 0uL); }
    const issuer() : X509Name! throws(CryptoException) {
        bytes: unsigned byte[]! = issuerDer();
        try {
            return X509Name::parse(bytes, _policy);
        } finally {
            delete bytes;
        }
    }

    /** thisUpdate, as a whole-second instant on the k::time timeline. */
    const thisUpdate() : k::time::Instant throws(CryptoException) {
        return x509InstantFromPosix(xcNumber(6, _der, _policy, 0uL));
    }
    const hasNextUpdate() : bool throws(CryptoException) {
        num2: long = 0L;
        xcQuery(7, _der, xbEmpty(), _policy, 0uL, &num2);
        return num2 != 0L;
    }
    /** nextUpdate; throws CryptoInvalidInputException when absent (see hasNextUpdate). */
    const nextUpdate() : k::time::Instant throws(CryptoException) {
        num2: long = 0L;
        value: long = xcQuery(7, _der, xbEmpty(), _policy, 0uL, &num2);
        if (num2 == 0L) throw CryptoInvalidInputException();
        return x509InstantFromPosix(value);
    }

    const hasCrlNumber() : bool throws(CryptoException) { return xcNumber(18, _der, _policy, 0uL) != 0L; }
    /** The cRLNumber as a big-endian magnitude (zero is one zero octet); CryptoInvalidInputException when absent. */
    const crlNumber() : unsigned byte[]! throws(CryptoException) {
        if (!hasCrlNumber()) throw CryptoInvalidInputException();
        return xcBytes(18, _der, _policy, 0uL);
    }

    const hasAuthorityKeyIdentifier() : bool throws(CryptoException) { return xcNumber(19, _der, _policy, 0uL) != 0L; }
    /** True when the authorityKeyIdentifier carries a keyIdentifier. */
    const hasAuthorityKeyId() : bool throws(CryptoException) {
        num2: long = 0L;
        xcQuery(19, _der, xbEmpty(), _policy, 0uL, &num2);
        return num2 != 0L;
    }
    const authorityKeyId() : unsigned byte[]! throws(CryptoException) {
        if (!hasAuthorityKeyId()) throw CryptoInvalidInputException();
        return xcBytes(19, _der, _policy, 0uL);
    }

    const extensionCount() : unsigned int throws(CryptoException) { return (unsigned int) xcNumber(13, _der, _policy, 0uL); }
    const extensionOid(index: unsigned int) : String throws(CryptoException) { return xcString(14, _der, _policy, (unsigned long) index); }
    const extensionIsCritical(index: unsigned int) : bool throws(CryptoException) {
        return xcNumber(15, _der, _policy, (unsigned long) index) != 0L;
    }
    const extensionValue(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        return xcBytes(16, _der, _policy, (unsigned long) index);
    }

    /**
     * Number of revoked entries. Entry accessors take an entry index in encoding order and
     * cost a pass over the list each; use X509VerifiedCrl::lookup to search by certificate.
     */
    const entryCount() : unsigned int throws(CryptoException) { return (unsigned int) xcNumber(8, _der, _policy, 0uL); }
    /** Serial number as a big-endian magnitude (zero is one zero octet). */
    const entrySerial(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        return xcBytes(9, _der, _policy, (unsigned long) index);
    }
    const entryRevocationTime(index: unsigned int) : k::time::Instant throws(CryptoException) {
        return x509InstantFromPosix(xcNumber(10, _der, _policy, (unsigned long) index));
    }
    const entryHasReason(index: unsigned int) : bool throws(CryptoException) {
        num2: long = 0L;
        xcQuery(11, _der, xbEmpty(), _policy, (unsigned long) index, &num2);
        return num2 != 0L;
    }
    /** The entry reason; CryptoInvalidInputException when absent, CryptoUnsupportedException for removeFromCRL. */
    const entryReason(index: unsigned int) : X509CrlReason throws(CryptoException) {
        num2: long = 0L;
        code: long = xcQuery(11, _der, xbEmpty(), _policy, (unsigned long) index, &num2);
        if (num2 == 0L) throw CryptoInvalidInputException();
        return xcReasonOf(code);
    }
    const entryHasInvalidityDate(index: unsigned int) : bool throws(CryptoException) {
        num2: long = 0L;
        xcQuery(12, _der, xbEmpty(), _policy, (unsigned long) index, &num2);
        return num2 != 0L;
    }
    const entryInvalidityDate(index: unsigned int) : k::time::Instant throws(CryptoException) {
        num2: long = 0L;
        value: long = xcQuery(12, _der, xbEmpty(), _policy, (unsigned long) index, &num2);
        if (num2 == 0L) throw CryptoInvalidInputException();
        return x509InstantFromPosix(value);
    }

    /** Classification of the list; anything but DirectComplete cannot be verified or consulted. */
    const semantics() : X509CrlSemantics throws(CryptoException) { return xcSemanticsOf(xcNumber(20, _der, _policy, 0uL)); }
    const isDirectComplete() : bool throws(CryptoException) { return xcNumber(20, _der, _policy, 0uL) == 0L; }

    /**
     * True when the signature verifies under the issuer certificate's public key. This is the
     * signature alone: it does not check the issuer name, the issuer's CA status or cRLSign,
     * freshness, or semantics. A mismatching signature algorithm pair, an unsupported key or a
     * key outside the load policy gives false or throws; use X509VerifiedCrl::verify.
     */
    const verifySignature(issuer: const X509Certificate&) : bool throws(CryptoException) {
        spki: unsigned byte[]! = issuer.subjectPublicKeyInfoDer();
        num2: long = 0L;
        return xcQuery(22, _der, spki, _policy, 0uL, &num2) != 0L;
    }
}

/** Result of consulting a verified CRL for one certificate. */
public final struct X509CrlLookup {
private:
    _revoked: bool;
    _time: k::time::Instant;
    _hasReason: bool;
    _reason: X509CrlReason;
public:
    X509CrlLookup(revoked: bool, revokedAt: k::time::Instant, hasReason: bool, reason: X509CrlReason)
        : _revoked(revoked), _time(revokedAt), _hasReason(hasReason), _reason(reason) {}
    /** True when the certificate serial is listed, whatever the revocation time or reason (certificateHold included). */
    const isRevoked() : bool { return _revoked; }
    /** The revocation date of the entry; CryptoInvalidInputException unless isRevoked(). */
    const revocationTime() : k::time::Instant throws(CryptoException) {
        if (!_revoked) throw CryptoInvalidInputException();
        return _time;
    }
    const hasReason() : bool { return _hasReason; }
    const reason() : X509CrlReason { return _reason; }
}

/**
 * A direct complete CRL whose signature, issuer, semantics and freshness were checked against
 * one issuing certificate; the only way to look a certificate up. verify() checks, in order,
 * and throws on the first failure:
 *  1. the CRL is a direct complete CRL (CryptoUnsupportedException otherwise: delta,
 *     issuingDistributionPoint, indirect or removeFromCRL entries, unknown critical extension);
 *  2. its issuer name matches the issuer certificate subject per X509Name::compare
 *     (CryptoInvalidInputException; CryptoUnsupportedException when undecidable);
 *  3. the issuer certificate is a CA with a non-empty subject and, when it has a keyUsage,
 *     cRLSign (CryptoInvalidInputException);
 *  4. the TBS and outer signature algorithms are identical (CryptoMalformedInputException);
 *  5. an authorityKeyIdentifier keyIdentifier, when present, equals the issuer key identifier
 *     (CryptoKeyMismatchException);
 *  6. the signature verifies under the issuer key (CryptoAuthenticationException);
 *  7. thisUpdate <= at <= nextUpdate; a CRL without nextUpdate is never fresh
 *     (CryptoStateException).
 *
 * The caller supplies the instant. Nothing here validates the issuer certificate itself
 * (validity period, chain, trust anchor), fetches anything or claims a certificate is good:
 * "not revoked" only means "not listed in this CRL".
 */
public final class X509VerifiedCrl {
private:
    _der: unsigned byte[]!;
    _issuerDer: unsigned byte[]!;
    _keyId: unsigned byte[]!;
    _policy: CryptoLoadPolicy;
    _thisUpdate: k::time::Instant;
    _nextUpdate: k::time::Instant;

    X509VerifiedCrl(der: const unsigned byte[], issuerDer: const unsigned byte[], keyId: const unsigned byte[],
            policy: CryptoLoadPolicy, thisUpdate: k::time::Instant, nextUpdate: k::time::Instant)
        : _policy(policy), _thisUpdate(thisUpdate), _nextUpdate(nextUpdate) {
        _der = x509Copy(der);
        _issuerDer = x509Copy(issuerDer);
        _keyId = x509Copy(keyId);
    }
    X509VerifiedCrl(other: const X509VerifiedCrl&) -> delete;
    operator =(other: const X509VerifiedCrl&) -> delete;

    static _fresh(thisUpdate: const k::time::Instant&, nextUpdate: const k::time::Instant&, at: const k::time::Instant&)
            throws(CryptoException) {
        if (at < thisUpdate || at > nextUpdate) throw CryptoStateException();
    }
public:
    ~X509VerifiedCrl() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Verifies the CRL against its issuer certificate at the given instant; see the class description. */
    static verify(crl: const X509Crl&, issuer: const X509Certificate&, at: const k::time::Instant&)
            : X509VerifiedCrl! throws(CryptoException) {
        if (!crl.isDirectComplete()) throw CryptoUnsupportedException();
        issuerName: unsigned byte[]! = crl.issuerDer();
        if (!x509NameDerMatches(issuerName, issuer.subjectDer(), crl.loadPolicy())) throw CryptoInvalidInputException();
        xcCheckIssuerCertificate(issuer);
        if (!crl.signatureAlgorithmsMatch()) throw CryptoMalformedInputException();
        keyId: unsigned byte[]! = xcIssuerKeyId(issuer);
        if (crl.hasAuthorityKeyId() && !x509Same(crl.authorityKeyId(), keyId)) throw CryptoKeyMismatchException();
        if (!crl.verifySignature(issuer)) throw CryptoAuthenticationException();
        if (!crl.hasNextUpdate()) throw CryptoStateException();
        thisUpdate: k::time::Instant = crl.thisUpdate();
        nextUpdate: k::time::Instant = crl.nextUpdate();
        _fresh(thisUpdate, nextUpdate, at);
        return new X509VerifiedCrl(crl.der(), issuerName, keyId, crl.loadPolicy(), thisUpdate, nextUpdate);
    }

    const thisUpdate() : k::time::Instant { return _thisUpdate; }
    const nextUpdate() : k::time::Instant { return _nextUpdate; }
    /** The load policy of the CRL this was verified from, reused by crl() and lookup. */
    const loadPolicy() : CryptoLoadPolicy { return _policy; }
    /** A new independent copy of the verified list for inspection. */
    const crl() : X509Crl! throws(CryptoException) {
        return X509Crl::load(_der, CryptoEncoding::Der, _policy);
    }

    /**
     * Looks a certificate up. Fails closed before any lookup: the CRL must still be fresh at
     * the given instant (CryptoStateException), the certificate issuer must match the CRL
     * issuer per X509Name::compare (CryptoInvalidInputException; CryptoUnsupportedException when undecidable), an authorityKeyIdentifier keyIdentifier
     * of the certificate must equal the verified issuer key identifier
     * (CryptoKeyMismatchException), and a negative, zero or over-20-octet serial throws
     * CryptoInvalidInputException. A listed serial is reported revoked whatever its date.
     */
    const lookup(certificate: const X509Certificate&, at: const k::time::Instant&) : X509CrlLookup throws(CryptoException) {
        _fresh(_thisUpdate, _nextUpdate, at);
        if (certificate.serialNumberIsNegative()) throw CryptoInvalidInputException();
        if (!x509NameDerMatches(certificate.issuerDer(), _issuerDer, _policy)) throw CryptoInvalidInputException();
        if (certificate.hasAuthorityKeyIdentifier()) {
            aki: X509AuthorityKeyIdentifier! = certificate.authorityKeyIdentifier();
            if (aki.hasKeyIdentifier() && !x509Same(aki.keyIdentifier(), _keyId)) throw CryptoKeyMismatchException();
        }
        num2: long = 0L;
        found: long = xcQuery(23, _der, certificate.serialNumber(), _policy, 0uL, &num2);
        if (found == 0L) return X509CrlLookup(false, k::time::Instant(), false, X509CrlReason::Unspecified);
        index: unsigned long = (unsigned long) (found - 1L);
        revokedAt: k::time::Instant = x509InstantFromPosix(xcNumber(10, _der, _policy, index));
        code: long = xcQuery(11, _der, xbEmpty(), _policy, index, &num2);
        if (num2 == 0L) return X509CrlLookup(true, revokedAt, false, X509CrlReason::Unspecified);
        return X509CrlLookup(true, revokedAt, true, xcReasonOf(code));
    }
}

/**
 * Builds and signs v2 direct complete CRLs. The issuer is an explicit X509Certificate and the
 * signature is made with an explicit private key; both are checked before signing:
 *  - the key must match the issuer certificate key (CryptoKeyMismatchException);
 *  - the issuer must be a CA (basicConstraints cA) with a non-empty subject, and its keyUsage,
 *    if present, must assert cRLSign (CryptoInvalidInputException).
 * thisUpdate, nextUpdate (> thisUpdate) and a cRLNumber (1 to 20 octets, non-zero) are
 * required. The CRL carries the cRLNumber and an authorityKeyIdentifier (issuer SKI, else
 * SHA-1 of its key bits) as non-critical extensions; entries carry a reasonCode extension only
 * when a reason is given. Signatures: EdDSA, ECDSA (SHA-224/256/384/512), RSA-PSS and RSA PKCS#1 v1.5 (SHA-224/256/384/512), as for
 * X509CertificateBuilder. A serial is listed at most once; at most 1024 entries.
 * It does not validate the issuer certificate period, chain or trust.
 */
public final class X509CrlBuilder {
private:
    _hasTimes: bool;
    _thisUpdate: long;
    _nextUpdate: long;
    _number: unsigned byte[]!;
    _entries: unsigned byte[]!;
    // Length-prefixed serial magnitudes, for duplicate detection.
    _serials: unsigned byte[]!;
    _count: unsigned int;

    X509CrlBuilder(other: const X509CrlBuilder&) -> delete;
    operator =(other: const X509CrlBuilder&) -> delete;

    _hasSerial(magnitude: const unsigned byte[]) : bool {
        at: unsigned int = 0u;
        while (at < _serials.size) {
            size: unsigned int = (unsigned int) _serials[at];
            if (size == magnitude.size) {
                same: bool = true;
                i: unsigned int = 0u;
                while (i < size) {
                    if (_serials[at + 1u + i] != magnitude[i]) same = false;
                    ++i;
                }
                if (same) return true;
            }
            at = at + 1u + size;
        }
        return false;
    }

    _add(serial: const unsigned byte[], revokedAt: const k::time::Instant&, hasReason: bool, reason: X509CrlReason)
            : X509CrlBuilder& throws(CryptoException) {
        if (_count >= 1024u) throw CryptoLimitException();
        seconds: long = x509InstantToPosix(revokedAt);
        encodedTime: unsigned byte[]! = xbTime(seconds);
        magnitude: unsigned byte[]! = xcMagnitude(serial);
        if (_hasSerial(magnitude)) throw CryptoInvalidInputException();
        num: long = 0L;
        body: unsigned byte[]! = xbCall(1, magnitude, xbEmpty(), 0L, &num);
        body = xbConcat(body, encodedTime);
        if (hasReason) {
            code: unsigned byte[]! = new unsigned byte[1u];
            code[0u] = (unsigned byte) xcReasonCode(reason);
            extension: unsigned byte[]! = xbExtension(String("2.5.29.21"), false, xbTlv(10, code));
            body = xbConcat(body, xbSeq(extension));
        }
        _entries = xbConcat(_entries, xbSeq(body));
        prefix: unsigned byte[]! = new unsigned byte[1u];
        prefix[0u] = (unsigned byte) magnitude.size;
        _serials = xbConcat(_serials, xbConcat(prefix, magnitude));
        ++_count;
        return this;
    }

    _tbs(issuer: const X509Certificate&, keySpki: const unsigned byte[], signatureAlgorithm: const unsigned byte[])
            : unsigned byte[]! throws(CryptoException) {
        if (!_hasTimes || _number == null) throw CryptoInvalidInputException();
        if (!x509Same(issuer.subjectPublicKeyInfoDer(), keySpki)) throw CryptoKeyMismatchException();
        xcCheckIssuerCertificate(issuer);
        keyId: unsigned byte[]! = xcIssuerKeyId(issuer);
        tbs: unsigned byte[]! = xbInt(1L);
        tbs = xbConcat(tbs, signatureAlgorithm);
        tbs = xbConcat(tbs, issuer.subjectDer());
        tbs = xbConcat(tbs, xbTime(_thisUpdate));
        tbs = xbConcat(tbs, xbTime(_nextUpdate));
        if (_count != 0u) tbs = xbConcat(tbs, xbSeq(_entries));
        num: long = 0L;
        extensions: unsigned byte[]! = xbExtension(String("2.5.29.35"), false, xbSeq(xbTlv(128, keyId)));
        numberDer: unsigned byte[]! = xbCall(1, _number, xbEmpty(), 0L, &num);
        extensions = xbConcat(extensions, xbExtension(String("2.5.29.20"), false, numberDer));
        tbs = xbConcat(tbs, xbTlv(0xA0, xbSeq(extensions)));
        return xbSeq(tbs);
    }

    static _finish(tbs: const unsigned byte[], signatureAlgorithm: const unsigned byte[],
            signature: const unsigned byte[]) : X509Crl! throws(CryptoException) {
        body: unsigned byte[]! = xbConcat(tbs, signatureAlgorithm);
        body = xbConcat(body, xbBitString(signature, 0));
        return X509Crl::load(xbSeq(body), CryptoEncoding::Der, CryptoLoadPolicy::defaults());
    }
public:
    X509CrlBuilder() : _hasTimes(false), _thisUpdate(0L), _nextUpdate(0L), _count(0u) {
        _entries = xbEmpty();
        _serials = xbEmpty();
    }

    /**
     * thisUpdate and nextUpdate; nextUpdate must be later. Both must be whole-second instants
     * (CryptoInvalidInputException otherwise) and not leap seconds; years 1 to 9999 are encodable.
     */
    updates(thisUpdate: const k::time::Instant&, nextUpdate: const k::time::Instant&) : X509CrlBuilder& throws(CryptoException) {
        first: long = x509InstantToPosix(thisUpdate);
        last: long = x509InstantToPosix(nextUpdate);
        if (last <= first) throw CryptoInvalidInputException();
        xbTime(first);
        xbTime(last);
        _thisUpdate = first;
        _nextUpdate = last;
        _hasTimes = true;
        return this;
    }

    /** cRLNumber: 1 to 20 octets of big-endian magnitude, non-zero (leading zero octets are dropped). */
    crlNumber(magnitude: const unsigned byte[]) : X509CrlBuilder& throws(CryptoException) {
        _number = xcMagnitude(magnitude);
        return this;
    }

    /** Lists a serial (big-endian magnitude, 1 to 20 octets, non-zero) revoked at the given time, without a reason. */
    revoke(serial: const unsigned byte[], revokedAt: const k::time::Instant&) : X509CrlBuilder& throws(CryptoException) {
        return _add(serial, revokedAt, false, X509CrlReason::Unspecified);
    }
    /** As revoke(serial, revokedAt) with a reasonCode entry extension. */
    revoke(serial: const unsigned byte[], revokedAt: const k::time::Instant&, reason: X509CrlReason)
            : X509CrlBuilder& throws(CryptoException) {
        return _add(serial, revokedAt, true, reason);
    }

    signEdDsa(issuer: const X509Certificate&, key: const EdPrivateKey&) : X509Crl! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEdSignatureAlgorithm(key.keyType());
        tbs: unsigned byte[]! = _tbs(issuer, keySpki, algorithm);
        return _finish(tbs, algorithm, EdDsa::sign(key, tbs));
    }
    signEcdsa(issuer: const X509Certificate&, key: const EcPrivateKey&, digest: const MessageDigestAlgorithm&)
            : X509Crl! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEcdsaSignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _tbs(issuer, keySpki, algorithm);
        return _finish(tbs, algorithm, Ecdsa::sign(key, digest, tbs));
    }
    signRsaPss(issuer: const X509Certificate&, key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&)
            : X509Crl! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPssSignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _tbs(issuer, keySpki, algorithm);
        return _finish(tbs, algorithm, RsaPss::sign(key, digest, tbs));
    }
    signRsaPkcs1(issuer: const X509Certificate&, key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&)
            : X509Crl! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPkcs1SignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _tbs(issuer, keySpki, algorithm);
        return _finish(tbs, algorithm, RsaPkcs1::sign(key, digest, tbs));
    }
}
