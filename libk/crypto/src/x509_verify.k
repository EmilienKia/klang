/*
 * K Language standard library -- X.509 direct issuer checks
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

/** Signature algorithms a direct check may accept. SHA-1 and MD5 algorithms are not representable. */
public enum X509SignatureAlgorithm {
    Ed25519;
    Ed448;
    EcdsaSha224;
    EcdsaSha256;
    EcdsaSha384;
    EcdsaSha512;
    RsaPssSha224;
    RsaPssSha256;
    RsaPssSha384;
    RsaPssSha512;
    RsaSha224;
    RsaSha256;
    RsaSha384;
    RsaSha512;
}

/** Intended use of the subject certificate, checked against its extendedKeyUsage and keyUsage. */
public enum X509Purpose {
    TlsServer;
    TlsClient;
    CodeSigning;
    EmailProtection;
    TimeStamping;
    OcspSigning;
}

/** Individual checks of a direct issuer evaluation. */
public enum X509DirectCheck {
    SignatureAlgorithm;
    Signature;
    SubjectValidity;
    IssuerValidity;
    IssuerName;
    IssuerKeyIdentifier;
    IssuerCa;
    IssuerKeyUsage;
    IssuerPathLength;
    Extensions;
    Identity;
    Purpose;
}

/** State of one check. NotChecked is never a success. */
public enum X509CheckStatus {
    NotChecked;
    Passed;
    Failed;
}

private xvAlgorithmBit(algorithm: X509SignatureAlgorithm) : unsigned int {
    if (algorithm == X509SignatureAlgorithm::Ed25519) return 1u;
    if (algorithm == X509SignatureAlgorithm::Ed448) return 2u;
    if (algorithm == X509SignatureAlgorithm::EcdsaSha224) return 4u;
    if (algorithm == X509SignatureAlgorithm::EcdsaSha256) return 8u;
    if (algorithm == X509SignatureAlgorithm::EcdsaSha384) return 16u;
    if (algorithm == X509SignatureAlgorithm::EcdsaSha512) return 32u;
    if (algorithm == X509SignatureAlgorithm::RsaPssSha224) return 64u;
    if (algorithm == X509SignatureAlgorithm::RsaPssSha256) return 128u;
    if (algorithm == X509SignatureAlgorithm::RsaPssSha384) return 256u;
    if (algorithm == X509SignatureAlgorithm::RsaPssSha512) return 512u;
    if (algorithm == X509SignatureAlgorithm::RsaSha224) return 1024u;
    if (algorithm == X509SignatureAlgorithm::RsaSha256) return 2048u;
    if (algorithm == X509SignatureAlgorithm::RsaSha384) return 4096u;
    return 8192u;
}

private xvPurposeIndex(purpose: X509Purpose) : int {
    if (purpose == X509Purpose::TlsServer) return 0;
    if (purpose == X509Purpose::TlsClient) return 1;
    if (purpose == X509Purpose::CodeSigning) return 2;
    if (purpose == X509Purpose::EmailProtection) return 3;
    if (purpose == X509Purpose::TimeStamping) return 4;
    return 5;
}

private xvCheckBit(check: X509DirectCheck) : unsigned int {
    if (check == X509DirectCheck::SignatureAlgorithm) return 1u;
    if (check == X509DirectCheck::Signature) return 2u;
    if (check == X509DirectCheck::SubjectValidity) return 4u;
    if (check == X509DirectCheck::IssuerValidity) return 8u;
    if (check == X509DirectCheck::IssuerName) return 16u;
    if (check == X509DirectCheck::IssuerKeyIdentifier) return 32u;
    if (check == X509DirectCheck::IssuerCa) return 64u;
    if (check == X509DirectCheck::IssuerKeyUsage) return 128u;
    if (check == X509DirectCheck::IssuerPathLength) return 256u;
    if (check == X509DirectCheck::Extensions) return 512u;
    if (check == X509DirectCheck::Identity) return 1024u;
    return 2048u;
}

// Checks that every evaluation must pass; Identity (1024) and Purpose (2048) are added when requested.
private xvMandatoryChecks() : unsigned int { return 1023u; }

private xvLower(value: unsigned byte) : int {
    v: int = (int) value;
    if (v >= 65 && v <= 90) return v + 32;
    return v;
}

private xvDnsChar(v: int) : bool {
    return (v >= 97 && v <= 122) || (v >= 48 && v <= 57) || v == 45 || v == 95 || v == 46;
}

/** Lowercased reference host name: ASCII letters, digits, '-', '_' and non-empty labels; no wildcard. */
private xvDnsReference(name: const String&) : unsigned byte[]! throws(CryptoException) {
    raw: unsigned byte[]! = arcUtf8(name);
    try {
        n: unsigned int = raw.size;
        if (n == 0u || n > 253u) throw CryptoInvalidInputException();
        result: unsigned byte[]! = new unsigned byte[n];
        labelLength: unsigned int = 0u;
        i: unsigned int = 0u;
        while (i < n) {
            v: int = xvLower(raw[i]);
            if (!xvDnsChar(v)) throw CryptoInvalidInputException();
            if (v == 46) {
                if (labelLength == 0u) throw CryptoInvalidInputException();
                labelLength = 0u;
            } else {
                ++labelLength;
                if (labelLength > 63u) throw CryptoInvalidInputException();
            }
            result[i] = (unsigned byte) v;
            ++i;
        }
        if (labelLength == 0u) throw CryptoInvalidInputException();
        return result;
    } finally {
        delete raw;
    }
}

private xvSameLowered(presented: const unsigned byte[], from: unsigned int,
        reference: const unsigned byte[], referenceFrom: unsigned int) : bool {
    if (presented.size - from != reference.size - referenceFrom) return false;
    i: unsigned int = 0u;
    while (from + i < presented.size) {
        if (xvLower(presented[from + i]) != (int) reference[referenceFrom + i]) return false;
        ++i;
    }
    return true;
}

/**
 * Presented dNSName against a reference name, case-insensitively. A wildcard is honoured
 * only as the whole leftmost label ("*.example.org"), covers exactly one non-empty label
 * and needs at least two labels after it. Presented values with other characters, empty
 * labels or a trailing dot never match.
 */
private xvDnsMatches(presented: const unsigned byte[], reference: const unsigned byte[]) : bool {
    n: unsigned int = presented.size;
    if (n == 0u || n > 253u) return false;
    start: unsigned int = 0u;
    wildcard: bool = false;
    if ((int) presented[0u] == 42) {
        if (n < 4u || (int) presented[1u] != 46) return false;
        wildcard = true;
        start = 2u;
    }
    labelLength: unsigned int = 0u;
    dots: unsigned int = 0u;
    i: unsigned int = start;
    while (i < n) {
        v: int = xvLower(presented[i]);
        if (!xvDnsChar(v)) return false;
        if (v == 46) {
            if (labelLength == 0u) return false;
            labelLength = 0u;
            ++dots;
        } else {
            ++labelLength;
        }
        ++i;
    }
    if (labelLength == 0u) return false;
    if (!wildcard) return xvSameLowered(presented, 0u, reference, 0u);
    if (dots == 0u) return false;
    firstDot: unsigned int = 0u;
    while (firstDot < reference.size && (int) reference[firstDot] != 46) ++firstDot;
    if (firstDot == 0u || firstDot >= reference.size) return false;
    return xvSameLowered(presented, 1u, reference, firstDot);
}

private xvPurposeOid(purpose: int) : String {
    if (purpose == 0) return String("1.3.6.1.5.5.7.3.1");
    if (purpose == 1) return String("1.3.6.1.5.5.7.3.2");
    if (purpose == 2) return String("1.3.6.1.5.5.7.3.3");
    if (purpose == 3) return String("1.3.6.1.5.5.7.3.4");
    if (purpose == 4) return String("1.3.6.1.5.5.7.3.8");
    return String("1.3.6.1.5.5.7.3.9");
}

private xvUsageAllows(usage: X509KeyUsage, purpose: int) : bool {
    signature: bool = usage.has(X509KeyUsageBit::DigitalSignature);
    nonRepudiation: bool = usage.has(X509KeyUsageBit::NonRepudiation);
    encipherment: bool = usage.has(X509KeyUsageBit::KeyEncipherment);
    agreement: bool = usage.has(X509KeyUsageBit::KeyAgreement);
    if (purpose == 0) return signature || encipherment || agreement;
    if (purpose == 1) return signature || agreement;
    if (purpose == 2) return signature;
    if (purpose == 3) return signature || nonRepudiation || encipherment || agreement;
    return signature || nonRepudiation;
}

// Index of the algorithm the encoding names exactly (canonical encodings only), -1 otherwise.
private xvAlgorithmIndex(algorithm: const unsigned byte[]) : int {
    try {
        if (x509Same(algorithm, xbSignatureAlgorithm(String("1.3.101.112")))) return 0;
        if (x509Same(algorithm, xbSignatureAlgorithm(String("1.3.101.113")))) return 1;
        if (x509Same(algorithm, xbSignatureAlgorithm(String("1.2.840.10045.4.3.1")))) return 2;
        if (x509Same(algorithm, xbSignatureAlgorithm(String("1.2.840.10045.4.3.2")))) return 3;
        if (x509Same(algorithm, xbSignatureAlgorithm(String("1.2.840.10045.4.3.3")))) return 4;
        if (x509Same(algorithm, xbSignatureAlgorithm(String("1.2.840.10045.4.3.4")))) return 5;
        if (x509Same(algorithm, xbRsaPssSignatureAlgorithm(String("SHA-224")))) return 6;
        if (x509Same(algorithm, xbRsaPssSignatureAlgorithm(String("SHA-256")))) return 7;
        if (x509Same(algorithm, xbRsaPssSignatureAlgorithm(String("SHA-384")))) return 8;
        if (x509Same(algorithm, xbRsaPssSignatureAlgorithm(String("SHA-512")))) return 9;
        if (x509Same(algorithm, xvRsaPkcs1(String("1.2.840.113549.1.1.14")))) return 10;
        if (x509Same(algorithm, xvRsaPkcs1(String("1.2.840.113549.1.1.11")))) return 11;
        if (x509Same(algorithm, xvRsaPkcs1(String("1.2.840.113549.1.1.12")))) return 12;
        if (x509Same(algorithm, xvRsaPkcs1(String("1.2.840.113549.1.1.13")))) return 13;
    } catch (e: CryptoException&) {
        return -1;
    }
    return -1;
}

// AlgorithmIdentifier of RSASSA-PKCS1-v1_5: the OID with explicit NULL parameters.
private xvRsaPkcs1(oid: const String&) : unsigned byte[]! throws(CryptoException) {
    return xbSeq(xbConcat(xbOidTlv(oid), xbTlv(5, xbEmpty())));
}

private xvIsProcessedExtension(oid: const String&) : bool {
    if (oid == String("2.5.29.19")) return true;
    if (oid == String("2.5.29.15")) return true;
    if (oid == String("2.5.29.37")) return true;
    if (oid == String("2.5.29.17")) return true;
    if (oid == String("2.5.29.14")) return true;
    if (oid == String("2.5.29.35")) return true;
    return false;
}

/**
 * True when every critical extension is one this evaluation understands (basicConstraints,
 * keyUsage, extendedKeyUsage, subjectAltName, subject/authority key identifiers) and every
 * understood extension is present at most once and decodes. Any other critical extension,
 * for example nameConstraints or policyConstraints, is not processed and fails closed.
 */
private xvExtensionsUnderstood(cert: const X509Certificate&, purposeRequested: bool) : bool {
    ok: bool = true;
    try {
        // A critical extendedKeyUsage restricts the certificate, but without a requested
        // purpose nothing enforces it, so the evaluation refuses rather than ignores it.
        if (!purposeRequested && cert.hasExtendedKeyUsage() &&
            cert.extensionIsCritical((unsigned int) cert.indexOfExtension(String("2.5.29.37")))) ok = false;
        count: unsigned int = cert.extensionCount();
        i: unsigned int = 0u;
        while (i < count) {
            if (cert.extensionIsCritical(i) && !xvIsProcessedExtension(cert.extensionOid(i))) ok = false;
            ++i;
        }
        if (cert.hasBasicConstraints()) cert.basicConstraints();
        if (cert.hasKeyUsage()) cert.keyUsage();
        if (cert.hasExtendedKeyUsage()) cert.extendedKeyUsageCount();
        if (cert.hasSubjectAltNames()) cert.subjectAltNames();
        if (cert.hasSubjectKeyIdentifier()) cert.subjectKeyIdentifier();
        if (cert.hasAuthorityKeyIdentifier()) cert.authorityKeyIdentifier();
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

private xvCovers(cert: const X509Certificate&, at: const k::time::Instant&) : bool {
    ok: bool = false;
    try {
        ok = cert.coversTime(at);
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

// Issuer/subject linkage uses X509Name::compare (RFC 5280 section 7.1 matching, exact DER
// equality first). An empty Name never links, and a comparison that cannot be decided
// (Unsupported, malformed, ICU absent) fails closed as not linked.
private xvIssuerNameLinks(subject: const X509Certificate&, issuer: const X509Certificate&) : bool {
    ok: bool = false;
    try {
        issuerName: X509Name! = subject.issuer();
        subjectName: X509Name! = issuer.subject();
        ok = issuerName.rdnCount() > 0u && issuerName.compare(subjectName) == X509NameMatch::Match;
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

// Self-issued: issuer and subject Names match; undecidable counts as not self-issued.
private xvSelfIssued(certificate: const X509Certificate&) : bool {
    ok: bool = false;
    try {
        issuerName: X509Name! = certificate.issuer();
        subjectName: X509Name! = certificate.subject();
        ok = issuerName.compare(subjectName) == X509NameMatch::Match;
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

// Compares only what is present on both sides: the AKI keyIdentifier with the issuer SKI and
// the AKI serial number with the issuer serial number.
private xvIssuerKeyIdentifiers(subject: const X509Certificate&, issuer: const X509Certificate&) : bool {
    ok: bool = true;
    try {
        if (subject.hasAuthorityKeyIdentifier()) {
            aki: X509AuthorityKeyIdentifier! = subject.authorityKeyIdentifier();
            // authorityCertIssuer cannot be matched against the issuer Name here: fail closed.
            if (aki.hasAuthorityIssuer()) ok = false;
            if (aki.hasKeyIdentifier() && issuer.hasSubjectKeyIdentifier()) {
                if (!x509Same(aki.keyIdentifier(), issuer.subjectKeyIdentifier())) ok = false;
            }
            if (aki.hasAuthoritySerialNumber()) {
                if (!x509Same(aki.authoritySerialNumber(), issuer.serialNumber())) ok = false;
            }
        }
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

private xvIssuerIsCa(issuer: const X509Certificate&) : bool {
    ok: bool = false;
    try {
        ok = issuer.version() == 3 && issuer.hasBasicConstraints() && issuer.basicConstraints().isCa();
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

private xvIssuerKeyUsage(issuer: const X509Certificate&) : bool {
    ok: bool = false;
    try {
        ok = !issuer.hasKeyUsage() || issuer.keyUsage().has(X509KeyUsageBit::KeyCertSign);
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

// A pathLenConstraint of 0 forbids a CA subject unless the subject is self-issued.
private xvIssuerPathLength(subject: const X509Certificate&, issuer: const X509Certificate&) : bool {
    ok: bool = true;
    try {
        if (issuer.hasBasicConstraints() && subject.hasBasicConstraints()) {
            limit: X509BasicConstraints = issuer.basicConstraints();
            own: X509BasicConstraints = subject.basicConstraints();
            if (limit.hasPathLength() && limit.pathLength() == 0u && own.isCa() &&
                !xvSelfIssued(subject)) ok = false;
        }
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

private xvSignatureAlgorithmAllowed(subject: const X509Certificate&, allowed: unsigned int) : bool {
    ok: bool = false;
    try {
        if (subject.signatureAlgorithmsMatch()) {
            index: int = xvAlgorithmIndex(subject.signatureAlgorithmDer());
            if (index >= 0) ok = ((allowed >> (unsigned int) index) & 1u) != 0u;
        }
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

private xvSignatureValid(subject: const X509Certificate&, issuer: const X509Certificate&) : bool {
    ok: bool = false;
    try {
        ok = subject.verifySignatureBy(issuer) == X509SignatureStatus::Valid;
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

// Opt-in internationalized path: a matching presented dNSName (without its wildcard label)
// must itself be a canonical A-label name. Anything else, including a build without ICU,
// is not a match.
private xvPresentedAlabelsValid(presented: const unsigned byte[]) : bool {
    from: unsigned int = 0u;
    if (presented.size != 0u && (int) presented[0u] == 42) from = 2u;
    text: unsigned byte[]! = new unsigned byte[presented.size - from];
    i: unsigned int = 0u;
    while (i < text.size) {
        text[i] = presented[from + i];
        ++i;
    }
    ok: bool = false;
    try {
        ok = X509DnsName::isValidAscii(String(text));
    } catch (e: CryptoException&) {
        ok = false;
    }
    delete text;
    return ok;
}

private xvIdentityMatches(subject: const X509Certificate&, hasDns: bool, dns: const unsigned byte[],
        hasIp: bool, ip: const unsigned byte[], idna: bool) : bool {
    ok: bool = false;
    try {
        if (subject.hasSubjectAltNames()) {
            names: X509GeneralNames! = subject.subjectAltNames();
            dnsFound: bool = !hasDns;
            ipFound: bool = !hasIp;
            i: unsigned int = 0u;
            while (i < names.size()) {
                kind: X509GeneralNameType = names.type(i);
                if (hasDns && kind == X509GeneralNameType::DnsName) {
                    value: unsigned byte[]! = names.value(i);
                    if (xvDnsMatches(value, dns) && (!idna || xvPresentedAlabelsValid(value))) dnsFound = true;
                    delete value;
                }
                if (hasIp && kind == X509GeneralNameType::IpAddress) {
                    value: unsigned byte[]! = names.value(i);
                    if (x509Same(value, ip)) ipFound = true;
                    delete value;
                }
                ++i;
            }
            ok = dnsFound && ipFound;
        }
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

// No extendedKeyUsage means no purpose restriction; anyExtendedKeyUsage satisfies any purpose.
private xvEkuPermits(cert: const X509Certificate&, purpose: int) : bool throws(CryptoException) {
    if (!cert.hasExtendedKeyUsage()) return true;
    wanted: String = xvPurposeOid(purpose);
    count: unsigned int = cert.extendedKeyUsageCount();
    i: unsigned int = 0u;
    while (i < count) {
        oid: String = cert.extendedKeyUsageOid(i);
        if (oid == wanted || oid == String("2.5.29.37.0")) return true;
        ++i;
    }
    return false;
}

// The issuer extendedKeyUsage, when present, must permit the purpose too (OpenSSL-style
// issuer restriction); the subject keyUsage must allow it.
private xvPurposeAllowed(subject: const X509Certificate&, issuer: const X509Certificate&, purpose: int) : bool {
    ok: bool = true;
    try {
        ok = xvEkuPermits(subject, purpose) && xvEkuPermits(issuer, purpose);
        if (ok && subject.hasKeyUsage()) ok = xvUsageAllows(subject.keyUsage(), purpose);
    } catch (e: CryptoException&) {
        ok = false;
    }
    return ok;
}

private xvIpOctets(address: const String&) : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    return xbCall(11, arcUtf8(address), xbEmpty(), 0L, &num);
}

/**
 * Explicit inputs of a direct issuer check. There is no default clock, trust store,
 * network access or Common Name fallback: the evaluation time is mandatory, and a name or
 * purpose is checked only when requested. The default signature-algorithm set holds the
 * SHA-2 and EdDSA algorithms of X509SignatureAlgorithm (no SHA-1, no MD5); it can be narrowed
 * with clearSignatureAlgorithms() and allowSignatureAlgorithm().
 */
public final class X509DirectCheckPolicy {
    friend X509DirectCheckResult;
private:
    _time: k::time::Instant;
    _hasDns: bool;
    _idna: bool;
    _dns: unsigned byte[]!;
    _hasIp: bool;
    _ip: unsigned byte[]!;
    _purpose: int;
    _algorithms: unsigned int;

    X509DirectCheckPolicy(at: const k::time::Instant&) : _time(at), _hasDns(false), _idna(false), _hasIp(false), _purpose(-1), _algorithms(16383u) {
        _dns = xbEmpty();
        _ip = xbEmpty();
    }
    X509DirectCheckPolicy(other: const X509DirectCheckPolicy&) -> delete;
    operator =(other: const X509DirectCheckPolicy&) -> delete;
public:
    ~X509DirectCheckPolicy() {
        if (_dns != null) {
            delete _dns;
            _dns = null;
        }
        if (_ip != null) {
            delete _ip;
            _ip = null;
        }
    }

    /**
     * A policy evaluating validity at this exact instant; sub-second values are compared
     * precisely against the whole-second validity bounds. There is no default: the caller
     * always supplies the instant (for example from k::time::SystemClock).
     */
    static atTime(at: const k::time::Instant&) : X509DirectCheckPolicy! {
        return new X509DirectCheckPolicy(at);
    }

    /**
     * Requires a subjectAltName dNSName matching this host name (ASCII, A-label form,
     * no wildcard, no trailing dot; case-insensitive). The Common Name is never consulted.
     * Throws CryptoInvalidInputException for an unusable name.
     */
    expectDnsName(name: const String&) : X509DirectCheckPolicy& throws(CryptoException) {
        // The replacement is computed once, before the current value is touched, so a refused
        // name leaves the policy unchanged; the assignment then transfers ownership and frees
        // the previous array.
        _dns = xvDnsReference(name);
        _hasDns = true;
        _idna = false;
        return this;
    }

    /**
     * Opt-in variant of expectDnsName accepting a U-label, A-label or mixed host name. The
     * name is converted with X509DnsName::toAscii (UTS #46 non-transitional) and then
     * matched exactly like expectDnsName: against presented dNSName values, which must
     * already be ASCII A-labels, never transcoded; a wildcard stays valid only as the whole
     * leftmost presented label. Each matching presented name is also required to be a
     * canonical A-label name. The Common Name is never consulted.
     * Throws CryptoUnsupportedException without ICU, CryptoMalformedInputException for an
     * invalid name (a wildcard or root label included), CryptoLimitException for an
     * overlong input; a refused name leaves the policy unchanged. Underscores are refused
     * here (STD3 rules), unlike expectDnsName.
     */
    expectInternationalizedDnsName(name: const String&) : X509DirectCheckPolicy& throws(CryptoException) {
        converted: String = X509DnsName::toAscii(name);
        _dns = xvDnsReference(converted);
        _hasDns = true;
        _idna = true;
        return this;
    }

    /** Requires a subjectAltName iPAddress equal to this IPv4 or IPv6 text. */
    expectIpAddress(address: const String&) : X509DirectCheckPolicy& throws(CryptoException) {
        _ip = xvIpOctets(address);
        _hasIp = true;
        return this;
    }

    /** Requires the subject certificate to permit this purpose (extendedKeyUsage and keyUsage). */
    requirePurpose(purpose: X509Purpose) : X509DirectCheckPolicy& {
        _purpose = xvPurposeIndex(purpose);
        return this;
    }

    /** Removes every accepted signature algorithm; allow the wanted ones afterwards. */
    clearSignatureAlgorithms() : X509DirectCheckPolicy& {
        _algorithms = 0u;
        return this;
    }
    allowSignatureAlgorithm(algorithm: X509SignatureAlgorithm) : X509DirectCheckPolicy& {
        _algorithms = _algorithms | xvAlgorithmBit(algorithm);
        return this;
    }

    const evaluationTime() : k::time::Instant { return _time; }
    const hasDnsName() : bool { return _hasDns; }
    const hasIpAddress() : bool { return _hasIp; }
    const hasPurpose() : bool { return _purpose >= 0; }
    const allowsSignatureAlgorithm(algorithm: X509SignatureAlgorithm) : bool {
        return (_algorithms & xvAlgorithmBit(algorithm)) != 0u;
    }
}

/**
 * Outcome of checking one certificate directly against one issuer certificate. This is
 * NOT chain validation and NOT a trust decision: the issuer is whatever the caller supplied.
 * It is not anchored to any trust store, its own signature, revocation status, name
 * constraints and policies are not examined, and no path is built. satisfiesPolicy() only
 * means every requested local check passed.
 *
 * Checks (all mandatory): the subject signature algorithm is allowed by the policy,
 * canonically encoded and identical in the TBS and outer fields; the signature verifies
 * under the issuer key; the explicit instant lies within both validity periods; the subject
 * issuer Name is byte-identical to the issuer subject Name and non-empty; authority key
 * identifier and serial match the issuer when both sides carry them; the issuer is a v3
 * certificate with basicConstraints cA, keyCertSign when it has keyUsage, and a path length
 * of 0 forbids a non-self-issued CA subject; every critical extension of both certificates
 * is understood and every understood extension decodes (unknown critical extensions fail).
 * Identity and Purpose are evaluated only when requested.
 *
 * Extension-processing note: an understood critical extendedKeyUsage or subjectAltName is
 * enforced only through the requested purpose or name; without them it is merely validated.
 */
public final class X509DirectCheckResult {
private:
    _passed: unsigned int;
    _failed: unsigned int;
    _required: unsigned int;
    _time: k::time::Instant;

    X509DirectCheckResult(passed: unsigned int, failed: unsigned int, required: unsigned int, at: const k::time::Instant&)
        : _passed(passed), _failed(failed), _required(required), _time(at) {}
    X509DirectCheckResult(other: const X509DirectCheckResult&) -> delete;
    operator =(other: const X509DirectCheckResult&) -> delete;
public:
    /**
     * Evaluates the subject against the issuer under the policy. Local failures are
     * reported in the result, never thrown; a CryptoException is reserved for provider
     * failures.
     */
    static evaluate(subject: const X509Certificate&, issuer: const X509Certificate&,
            policy: const X509DirectCheckPolicy&) : X509DirectCheckResult! throws(CryptoException) {
        passed: unsigned int = 0u;
        failed: unsigned int = 0u;
        required: unsigned int = xvMandatoryChecks();
        at: k::time::Instant = policy.evaluationTime();
        bit: unsigned int = 0u;
        ok: bool = false;

        bit = xvCheckBit(X509DirectCheck::SignatureAlgorithm);
        ok = xvSignatureAlgorithmAllowed(subject, policy._algorithms);
        if (ok) passed = passed | bit; else failed = failed | bit;

        // A signature is only evaluated under an accepted algorithm.
        if (ok) {
            bit = xvCheckBit(X509DirectCheck::Signature);
            ok = xvSignatureValid(subject, issuer);
            if (ok) passed = passed | bit; else failed = failed | bit;
        }

        bit = xvCheckBit(X509DirectCheck::SubjectValidity);
        ok = xvCovers(subject, at);
        if (ok) passed = passed | bit; else failed = failed | bit;

        bit = xvCheckBit(X509DirectCheck::IssuerValidity);
        ok = xvCovers(issuer, at);
        if (ok) passed = passed | bit; else failed = failed | bit;

        bit = xvCheckBit(X509DirectCheck::IssuerName);
        ok = xvIssuerNameLinks(subject, issuer);
        if (ok) passed = passed | bit; else failed = failed | bit;

        bit = xvCheckBit(X509DirectCheck::IssuerKeyIdentifier);
        ok = xvIssuerKeyIdentifiers(subject, issuer);
        if (ok) passed = passed | bit; else failed = failed | bit;

        bit = xvCheckBit(X509DirectCheck::IssuerCa);
        ok = xvIssuerIsCa(issuer);
        if (ok) passed = passed | bit; else failed = failed | bit;

        bit = xvCheckBit(X509DirectCheck::IssuerKeyUsage);
        ok = xvIssuerKeyUsage(issuer);
        if (ok) passed = passed | bit; else failed = failed | bit;

        bit = xvCheckBit(X509DirectCheck::IssuerPathLength);
        ok = xvIssuerPathLength(subject, issuer);
        if (ok) passed = passed | bit; else failed = failed | bit;

        bit = xvCheckBit(X509DirectCheck::Extensions);
        purposeRequested: bool = policy._purpose >= 0;
        ok = xvExtensionsUnderstood(subject, purposeRequested) && xvExtensionsUnderstood(issuer, purposeRequested);
        if (ok) passed = passed | bit; else failed = failed | bit;

        if (policy._hasDns || policy._hasIp) {
            bit = xvCheckBit(X509DirectCheck::Identity);
            required = required | bit;
            ok = xvIdentityMatches(subject, policy._hasDns, policy._dns, policy._hasIp, policy._ip, policy._idna);
            if (ok) passed = passed | bit; else failed = failed | bit;
        }

        if (policy._purpose >= 0) {
            bit = xvCheckBit(X509DirectCheck::Purpose);
            required = required | bit;
            ok = xvPurposeAllowed(subject, issuer, policy._purpose);
            if (ok) passed = passed | bit; else failed = failed | bit;
        }

        return new X509DirectCheckResult(passed, failed, required, at);
    }

    /** The instant the validity periods were compared with. */
    const evaluationTime() : k::time::Instant { return _time; }

    const status(check: X509DirectCheck) : X509CheckStatus {
        bit: unsigned int = xvCheckBit(check);
        if ((_failed & bit) != 0u) return X509CheckStatus::Failed;
        if ((_passed & bit) != 0u) return X509CheckStatus::Passed;
        return X509CheckStatus::NotChecked;
    }

    /** True when at least one check failed. */
    const hasFailures() : bool { return _failed != 0u; }

    /**
     * True when every mandatory check, and the requested identity and purpose checks, passed.
     * This is not a trust or chain-validation verdict (see the class description).
     */
    const satisfiesPolicy() : bool {
        return _failed == 0u && (_passed & _required) == _required;
    }
}
