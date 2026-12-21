/*
 * K Language standard library -- X.509 certificates (parsing and inspection)
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

private struct NativeX509Certificate {}

@ffi::Extern("C") private __k_x509_parse(data: const unsigned byte*, length: unsigned long,
    encoding: int, limits: const unsigned long*, status: int*) : NativeX509Certificate*;
@ffi::Extern("C") private __k_x509_free(certificate: NativeX509Certificate*);
@ffi::Extern("C") private __k_x509_cert_query(certificate: NativeX509Certificate*, op: int,
    index: unsigned long, num: long*, status: int*) : NativeSerBuffer*;
@ffi::Extern("C") private __k_x509_verify(der: const unsigned byte*, length: unsigned long,
    spki: const unsigned byte*, spkiLength: unsigned long, num: long*, status: int*);
@ffi::Extern("C") private __k_x509_query(op: int, data: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, a: unsigned long, b: unsigned long, num: long*, num2: long*,
    status: int*) : NativeSerBuffer*;
@ffi::Extern("C") private __k_x509_string_prep(data: const unsigned byte*, length: unsigned long,
    rule: int, status: int*) : NativeSerBuffer*;
@ffi::Extern("C") private __k_x509_string_prep_available() : int;

// Certificate operation numbers of x509_ffi.c (KX_C_*).
// 0 version, 1 DER, 2 TBS, 3 signature algorithm DER, 4 signature algorithm OID,
// 5 signature algorithm name, 6 algorithms consistent, 7 signature, 8 serial,
// 9 issuer, 10 subject, 11 notBefore, 12 notAfter, 13 notBefore text, 14 notAfter text,
// 15 SPKI, 16 SPKI algorithm OID, 17 extension count, 18 extension OID,
// 19 extension critical, 20 extension value, 21 extension DER, 22 PEM,
// 23 issuer unique id, 24 subject unique id.
// Value query numbers (KX_Q_*).
// 0 name check, 1 attribute count, 2 attribute OID, 3 attribute tag, 4 attribute value,
// 5 attribute text, 6 RFC 4514, 7 basicConstraints, 8 keyUsage, 9 OID count, 10 OID at,
// 11 octets, 12 AKI key id, 13 AKI issuer, 14 AKI serial, 15 general names count,
// 16 type, 17 value, 18 text.

private x509Bytes(buffer: NativeSerBuffer*) : unsigned byte[]! throws(CryptoException) {
    if (buffer == null) throw CryptoOperationException();
    return serTake(buffer);
}

private x509String(buffer: NativeSerBuffer*) : String throws(CryptoException) {
    bytes: unsigned byte[]! = x509Bytes(buffer);
    try {
        return String(bytes);
    } finally {
        delete bytes;
    }
}

private x509Copy(source: const unsigned byte[]) : unsigned byte[]! {
    result: unsigned byte[]! = new unsigned byte[source.size];
    i: unsigned int = 0u;
    while (i < source.size) {
        result[i] = source[i];
        ++i;
    }
    return result;
}

private x509Same(a: const unsigned byte[], b: const unsigned byte[]) : bool {
    if (a.size != b.size) return false;
    i: unsigned int = 0u;
    while (i < a.size) {
        if (a[i] != b[i]) return false;
        ++i;
    }
    return true;
}

// Semantic Name linkage on DER Names (X509Name::compare). Identical bytes match without parsing;
// otherwise both Names are parsed, so malformed input throws and undecidable is Unsupported.
private x509NameDerCompare(a: const unsigned byte[], b: const unsigned byte[], policy: CryptoLoadPolicy)
        : X509NameMatch throws(CryptoException) {
    if (x509Same(a, b)) return X509NameMatch::Match;
    first: X509Name! = X509Name::parse(a, policy);
    second: X509Name! = X509Name::parse(b, policy);
    return first.compare(second);
}

// Like x509NameDerCompare, but Unsupported throws CryptoUnsupportedException (fail closed).
private x509NameDerMatches(a: const unsigned byte[], b: const unsigned byte[], policy: CryptoLoadPolicy)
        : bool throws(CryptoException) {
    outcome: X509NameMatch = x509NameDerCompare(a, b, policy);
    if (outcome == X509NameMatch::Unsupported) throw CryptoUnsupportedException();
    return outcome == X509NameMatch::Match;
}

private x509CertBuffer(native: NativeX509Certificate*, op: int, index: unsigned long,
        num: long*) : NativeSerBuffer* throws(CryptoException) {
    status: int = 0;
    buffer: NativeSerBuffer* = __k_x509_cert_query(native, op, index, num, &status);
    serCheck(status);
    return buffer;
}

private x509CertNumber(native: NativeX509Certificate*, op: int, index: unsigned long)
        : long throws(CryptoException) {
    num: long = 0L;
    buffer: NativeSerBuffer* = x509CertBuffer(native, op, index, &num);
    if (buffer != null) __k_ser_buf_release(buffer);
    return num;
}

private x509CertBytes(native: NativeX509Certificate*, op: int, index: unsigned long)
        : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    return x509Bytes(x509CertBuffer(native, op, index, &num));
}

private x509CertString(native: NativeX509Certificate*, op: int, index: unsigned long)
        : String throws(CryptoException) {
    num: long = 0L;
    return x509String(x509CertBuffer(native, op, index, &num));
}

private x509Raw(op: int, data: const unsigned byte[], policy: CryptoLoadPolicy, a: unsigned long,
        b: unsigned long, num: long*, num2: long*) : NativeSerBuffer* throws(CryptoException) {
    limits: unsigned long[]! = policy.toArray();
    try {
        status: int = 0;
        buffer: NativeSerBuffer* = __k_x509_query(op, pwkdfData(data), (unsigned long) data.size,
            &limits[0u], a, b, num, num2, &status);
        serCheck(status);
        return buffer;
    } finally {
        delete limits;
    }
}

private x509QueryNumber(op: int, data: const unsigned byte[], policy: CryptoLoadPolicy,
        a: unsigned long, b: unsigned long) : long throws(CryptoException) {
    num: long = 0L;
    num2: long = 0L;
    buffer: NativeSerBuffer* = x509Raw(op, data, policy, a, b, &num, &num2);
    if (buffer != null) __k_ser_buf_release(buffer);
    return num;
}

private x509QueryBytes(op: int, data: const unsigned byte[], policy: CryptoLoadPolicy,
        a: unsigned long, b: unsigned long) : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    num2: long = 0L;
    return x509Bytes(x509Raw(op, data, policy, a, b, &num, &num2));
}

private x509QueryString(op: int, data: const unsigned byte[], policy: CryptoLoadPolicy,
        a: unsigned long, b: unsigned long) : String throws(CryptoException) {
    num: long = 0L;
    num2: long = 0L;
    return x509String(x509Raw(op, data, policy, a, b, &num, &num2));
}

/** Presence flag of an optional part (the native result number), releasing any buffer. */
private x509QueryPresent(op: int, data: const unsigned byte[], policy: CryptoLoadPolicy)
        : bool throws(CryptoException) {
    return x509QueryNumber(op, data, policy, 0uL, 0uL) != 0L;
}

private x509KeyUsageIndex(bit: X509KeyUsageBit) : int {
    if (bit == X509KeyUsageBit::DigitalSignature) return 0;
    if (bit == X509KeyUsageBit::NonRepudiation) return 1;
    if (bit == X509KeyUsageBit::KeyEncipherment) return 2;
    if (bit == X509KeyUsageBit::DataEncipherment) return 3;
    if (bit == X509KeyUsageBit::KeyAgreement) return 4;
    if (bit == X509KeyUsageBit::KeyCertSign) return 5;
    if (bit == X509KeyUsageBit::CrlSign) return 6;
    if (bit == X509KeyUsageBit::EncipherOnly) return 7;
    return 8;
}

private x509GeneralNameTypeOf(tag: long) : X509GeneralNameType {
    if (tag == 0L) return X509GeneralNameType::OtherName;
    if (tag == 1L) return X509GeneralNameType::Rfc822Name;
    if (tag == 2L) return X509GeneralNameType::DnsName;
    if (tag == 3L) return X509GeneralNameType::X400Address;
    if (tag == 4L) return X509GeneralNameType::DirectoryName;
    if (tag == 5L) return X509GeneralNameType::EdiPartyName;
    if (tag == 6L) return X509GeneralNameType::Uri;
    if (tag == 7L) return X509GeneralNameType::IpAddress;
    return X509GeneralNameType::RegisteredId;
}

/** GeneralName alternatives; the order is the ASN.1 context tag number. */
public enum X509GeneralNameType {
    OtherName;
    Rfc822Name;
    DnsName;
    X400Address;
    DirectoryName;
    EdiPartyName;
    Uri;
    IpAddress;
    RegisteredId;
}

/**
 * Outcome of a bare signature check. Valid means only that the signature verifies under
 * the supplied key; it says nothing about who holds the key, time, names or trust.
 * Unsupported means the signature algorithm or the key could not be evaluated.
 */
public enum X509SignatureStatus {
    Valid;
    Invalid;
    Unsupported;
}

private x509VerifyDer(certificate: const unsigned byte[], spki: const unsigned byte[])
        : X509SignatureStatus throws(CryptoException) {
    num: long = 0L;
    status: int = 0;
    __k_x509_verify(pwkdfData(certificate), (unsigned long) certificate.size,
        pwkdfData(spki), (unsigned long) spki.size, &num, &status);
    serCheck(status);
    if (num == 1L) return X509SignatureStatus::Valid;
    if (num == 0L) return X509SignatureStatus::Invalid;
    return X509SignatureStatus::Unsupported;
}

/** KeyUsage bits; the order is the ASN.1 named bit position. */
public enum X509KeyUsageBit {
    DigitalSignature;
    NonRepudiation;
    KeyEncipherment;
    DataEncipherment;
    KeyAgreement;
    KeyCertSign;
    CrlSign;
    EncipherOnly;
    DecipherOnly;
}

/** Decoded basicConstraints extension. */
public final struct X509BasicConstraints {
private:
    _ca: bool;
    _hasPathLength: bool;
    _pathLength: unsigned int;
public:
    X509BasicConstraints(ca: bool, hasPathLength: bool, pathLength: unsigned int)
        : _ca(ca), _hasPathLength(hasPathLength), _pathLength(pathLength) {}
    /** The cA flag as encoded (false when absent from the extension). */
    const isCa() : bool { return _ca; }
    const hasPathLength() : bool { return _hasPathLength; }
    /** The pathLenConstraint; zero when absent (see hasPathLength). */
    const pathLength() : unsigned int { return _pathLength; }
}

/** Decoded keyUsage extension: bit i of mask() is the named bit i of the encoding. */
public final struct X509KeyUsage {
private:
    _mask: unsigned int;
public:
    X509KeyUsage(mask: unsigned int) : _mask(mask) {}
    const mask() : unsigned int { return _mask; }
    /** A usage with no bit set. */
    static none() : X509KeyUsage { return X509KeyUsage(0u); }
    /** A copy with one more bit set. */
    const with(bit: X509KeyUsageBit) : X509KeyUsage {
        position: int = x509KeyUsageIndex(bit);
        return X509KeyUsage(_mask | (1u << (unsigned int) position));
    }
    const has(bit: X509KeyUsageBit) : bool {
        position: int = x509KeyUsageIndex(bit);
        return ((_mask >> (unsigned int) position) & 1u) != 0u;
    }
}

/**
 * Result of a standards-based X.509 Name comparison (X509Name::compare).
 * Match: the Names are equal under the matching rules of their attribute types, or are
 * byte-identical. NoMatch: they differ decisively (different RDN structure, attribute types
 * or prepared values). Unsupported: equality could not be decided, because an attribute type
 * has no implemented matching rule, a value type is not supported by the rule, a value
 * cannot be prepared, or ICU RFC 4518 preparation is unavailable. Unsupported must be
 * treated as "not equal"; it never means equal.
 */
public enum X509NameMatch {
    Match;
    NoMatch;
    Unsupported;
}

// Matching rule of an attribute type: 0 none implemented, 1 caseIgnoreMatch on a
// DirectoryString, 2 caseIgnoreIA5Match (domainComponent and emailAddress).
private x509NameRule(oid: const String&) : int {
    if (oid == String("2.5.4.3") || oid == String("2.5.4.4") || oid == String("2.5.4.5") ||
        oid == String("2.5.4.6") || oid == String("2.5.4.7") || oid == String("2.5.4.8") ||
        oid == String("2.5.4.9") || oid == String("2.5.4.10") || oid == String("2.5.4.11") ||
        oid == String("2.5.4.12") || oid == String("2.5.4.41") || oid == String("2.5.4.42") ||
        oid == String("2.5.4.43") || oid == String("2.5.4.44") || oid == String("2.5.4.46") ||
        oid == String("2.5.4.65")) return 1;
    if (oid == String("0.9.2342.19200300.100.1.25") || oid == String("1.2.840.113549.1.9.1")) return 2;
    return 0;
}

/** RFC 4518 caseIgnore preparation (ICU) of text; throws CryptoUnsupportedException when unavailable. */
private x509PrepareCaseIgnore(text: const String&) : unsigned byte[]! throws(CryptoException) {
    raw: unsigned byte[]! = text.toUtf8();
    size: unsigned int = raw.size;
    if (size != 0u && raw[size - 1u] == 0) --size;
    status: int = 0;
    buffer: NativeSerBuffer* = __k_x509_string_prep(pwkdfData(raw), (unsigned long) size, 0, &status);
    delete raw;
    serCheck(status);
    return x509Bytes(buffer);
}

/**
 * An immutable X.509 Name (a DER SEQUENCE of relative distinguished names). The exact
 * DER is retained; attributes are read by RDN and attribute index, in encoding order,
 * so multi-valued RDNs, unknown attribute types and every string type stay visible.
 */
public final class X509Name {
    friend X509Certificate;
    friend X509GeneralNames;
private:
    _der: unsigned byte[]!;
    _policy: CryptoLoadPolicy;
    _rdns: unsigned int;

    X509Name(der: const unsigned byte[], policy: CryptoLoadPolicy, rdns: unsigned int)
        : _policy(policy), _rdns(rdns) {
        _der = x509Copy(der);
    }
    X509Name(other: const X509Name&) -> delete;
    operator =(other: const X509Name&) -> delete;
public:
    ~X509Name() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Validates and copies a DER Name (strict DER, bounded). */
    static parse(der: const unsigned byte[], policy: CryptoLoadPolicy) : X509Name! throws(CryptoException) {
        count: long = x509QueryNumber(0, der, policy, 0uL, 0uL);
        return new X509Name(der, policy, (unsigned int) count);
    }
    static parse(der: const unsigned byte[]) : X509Name! throws(CryptoException) {
        return parse(der, CryptoLoadPolicy::defaults());
    }

    /** A copy of the exact DER encoding. */
    const der() : unsigned byte[]! { return x509Copy(_der); }

    /** Number of relative distinguished names; zero for the empty Name. */
    const rdnCount() : unsigned int { return _rdns; }

    /** Number of attributes of one RDN (more than one for a multi-valued RDN). */
    const attributeCount(rdn: unsigned int) : unsigned int throws(CryptoException) {
        return (unsigned int) x509QueryNumber(1, _der, _policy, (unsigned long) rdn, 0uL);
    }
    /** Dotted-decimal attribute type. */
    const attributeOid(rdn: unsigned int, attribute: unsigned int) : String throws(CryptoException) {
        return x509QueryString(2, _der, _policy, (unsigned long) rdn, (unsigned long) attribute);
    }
    /** The ASN.1 tag octet of the attribute value (for example 12 UTF8String, 19 PrintableString). */
    const attributeTag(rdn: unsigned int, attribute: unsigned int) : int throws(CryptoException) {
        return (int) x509QueryNumber(3, _der, _policy, (unsigned long) rdn, (unsigned long) attribute);
    }
    /** The raw content octets of the attribute value, exactly as encoded. */
    const attributeValue(rdn: unsigned int, attribute: unsigned int) : unsigned byte[]! throws(CryptoException) {
        return x509QueryBytes(4, _der, _policy, (unsigned long) rdn, (unsigned long) attribute);
    }
    /**
     * The value decoded to text for UTF8String, PrintableString, IA5String, VisibleString,
     * NumericString, BMPString and UniversalString. Invalid encodings and embedded NULs
     * throw CryptoMalformedInputException; other value types (including TeletexString)
     * throw CryptoUnsupportedException. Use attributeValue for the raw octets.
     */
    const attributeText(rdn: unsigned int, attribute: unsigned int) : String throws(CryptoException) {
        return x509QueryString(5, _der, _policy, (unsigned long) rdn, (unsigned long) attribute);
    }

    /** RFC 4514 text (most significant RDN last, comma separated, escaped). */
    const toRfc4514() : String throws(CryptoException) {
        return x509QueryString(6, _der, _policy, 0uL, 0uL);
    }

    /** True when the first attribute of this type exists. */
    const hasAttribute(oid: const String&) : bool throws(CryptoException) {
        return _find(oid) >= 0;
    }
    /** Text of the first attribute of the given type, in encoding order; throws when absent. */
    const firstAttributeText(oid: const String&) : String throws(CryptoException) {
        position: long = _find(oid);
        if (position < 0L) throw CryptoInvalidInputException();
        return attributeText((unsigned int) (position / 4096L), (unsigned int) (position % 4096L));
    }

    /** Byte-for-byte DER equality; no name canonicalization is attempted. */
    const sameEncodingAs(other: const X509Name&) : bool { return x509Same(_der, other._der); }

    /** True when RFC 4518 string preparation (optional ICU) is usable by compare. */
    static isStringMatchingAvailable() : bool { return __k_x509_string_prep_available() != 0; }

    /**
     * Compares two Names per RFC 5280 section 7.1: RDNs are matched positionally; the
     * attributes of one RDN are matched as an unordered set by attribute type. Byte-identical
     * Names (and attribute values) always match without ICU. Otherwise values of
     * the attribute types with an implemented rule are compared after RFC 4518 preparation
     * (Map, NFKC Normalize, Prohibit by the ICU USPREP_RFC4518_LDAP_CI profile, then
     * insignificant space handling): caseIgnoreMatch for common name, surname, serial number,
     * country, locality, state, street, organization, organizational unit, title, name,
     * given name, initials, generation qualifier, DN qualifier and pseudonym (UTF8String,
     * PrintableString, BMPString or UniversalString); caseIgnoreIA5Match for domainComponent
     * and emailAddress (IA5String). Different attribute types, RDN counts or prepared values
     * give NoMatch. Unknown attribute types with different encodings, other value types
     * (such as TeletexString), unpreparable values (prohibited, including U+FFFD, or unassigned code points) and
     * a build without ICU give Unsupported, never Match. Malformed values throw.
     */
    const compare(other: const X509Name&) : X509NameMatch throws(CryptoException) {
        if (x509Same(_der, other._der)) return X509NameMatch::Match;
        if (_rdns != other._rdns) return X509NameMatch::NoMatch;
        undecided: bool = false;
        rdn: unsigned int = 0u;
        while (rdn < _rdns) {
            outcome: int = _rdnMatch(other, rdn);
            if (outcome == 1) return X509NameMatch::NoMatch;
            if (outcome == 2) undecided = true;
            ++rdn;
        }
        if (undecided) return X509NameMatch::Unsupported;
        return X509NameMatch::Match;
    }

    /** True for Match, false for NoMatch; throws CryptoUnsupportedException for Unsupported. */
    const matches(other: const X509Name&) : bool throws(CryptoException) {
        outcome: X509NameMatch = compare(other);
        if (outcome == X509NameMatch::Unsupported) throw CryptoUnsupportedException();
        return outcome == X509NameMatch::Match;
    }

private:
    // 0 match, 1 different, 2 undecided, for one RDN position.
    const _rdnMatch(other: const X509Name&, rdn: unsigned int) : int throws(CryptoException) {
        count: unsigned int = attributeCount(rdn);
        if (other.attributeCount(rdn) != count) return 1;
        used: unsigned byte[]! = new unsigned byte[count];
        try {
            i: unsigned int = 0u;
            while (i < count) {
                used[i] = 0;
                ++i;
            }
            undecided: bool = false;
            i = 0u;
            while (i < count) {
                oid: String = attributeOid(rdn, i);
                rule: int = x509NameRule(oid);
                found: bool = false;
                fallback: long = -1L;
                j: unsigned int = 0u;
                while (j < count && !found) {
                    if (used[j] == 0 && other.attributeOid(rdn, j) == oid) {
                        outcome: int = _valueMatch(other, rdn, i, j, rule);
                        if (outcome == 0) {
                            used[j] = 1;
                            found = true;
                        } else if (outcome == 2 && fallback < 0L) {
                            fallback = (long) j;
                        }
                    }
                    ++j;
                }
                if (!found) {
                    if (fallback < 0L) return 1;
                    used[(unsigned int) fallback] = 1;
                    undecided = true;
                }
                ++i;
            }
            if (undecided) return 2;
            return 0;
        } finally {
            delete used;
        }
    }

    // 0 match, 1 different, 2 undecided, for two attributes of the same type.
    const _valueMatch(other: const X509Name&, rdn: unsigned int, attribute: unsigned int,
            otherAttribute: unsigned int, rule: int) : int throws(CryptoException) {
        tagA: int = attributeTag(rdn, attribute);
        tagB: int = other.attributeTag(rdn, otherAttribute);
        valueA: unsigned byte[]! = attributeValue(rdn, attribute);
        valueB: unsigned byte[]! = other.attributeValue(rdn, otherAttribute);
        try {
            if (tagA == tagB && x509Same(valueA, valueB)) return 0;
        } finally {
            delete valueA;
            delete valueB;
        }
        if (rule == 0) return 2;
        if (rule == 1) {
            if (!_directoryStringTag(tagA) || !_directoryStringTag(tagB)) return 2;
        } else {
            if (tagA != 22 || tagB != 22) return 2;
        }
        try {
            preparedA: unsigned byte[]! = x509PrepareCaseIgnore(attributeText(rdn, attribute));
            preparedB: unsigned byte[]! = x509PrepareCaseIgnore(other.attributeText(rdn, otherAttribute));
            same: bool = x509Same(preparedA, preparedB);
            delete preparedA;
            delete preparedB;
            if (same) return 0;
            return 1;
        } catch (e: CryptoUnsupportedException&) {
            return 2;
        }
    }

    // UTF8String, PrintableString, UniversalString and BMPString.
    static _directoryStringTag(tag: int) : bool {
        return tag == 12 || tag == 19 || tag == 28 || tag == 30;
    }

    // rdn * 4096 + attribute of the first attribute of this type, or -1.
    const _find(oid: const String&) : long throws(CryptoException) {
        rdn: unsigned int = 0u;
        while (rdn < _rdns) {
            count: unsigned int = attributeCount(rdn);
            attribute: unsigned int = 0u;
            while (attribute < count) {
                candidate: String = attributeOid(rdn, attribute);
                if (candidate == oid) return (long) rdn * 4096L + (long) attribute;
                ++attribute;
            }
            ++rdn;
        }
        return -1L;
    }
}

/**
 * An immutable GeneralNames value (subjectAltName, issuerAltName, authority issuer).
 * Entries keep their encoding order. value() is always the raw content of the entry.
 */
public final class X509GeneralNames {
    friend X509Certificate;
    friend X509AuthorityKeyIdentifier;
private:
    _der: unsigned byte[]!;
    _policy: CryptoLoadPolicy;
    _count: unsigned int;

    X509GeneralNames(der: const unsigned byte[], policy: CryptoLoadPolicy, count: unsigned int)
        : _policy(policy), _count(count) {
        _der = x509Copy(der);
    }
    X509GeneralNames(other: const X509GeneralNames&) -> delete;
    operator =(other: const X509GeneralNames&) -> delete;
public:
    ~X509GeneralNames() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Validates and copies a DER GeneralNames SEQUENCE (at least one entry). */
    static parse(der: const unsigned byte[], policy: CryptoLoadPolicy) : X509GeneralNames! throws(CryptoException) {
        count: long = x509QueryNumber(15, der, policy, 0uL, 0uL);
        return new X509GeneralNames(der, policy, (unsigned int) count);
    }
    static parse(der: const unsigned byte[]) : X509GeneralNames! throws(CryptoException) {
        return parse(der, CryptoLoadPolicy::defaults());
    }

    const der() : unsigned byte[]! { return x509Copy(_der); }
    const size() : unsigned int { return _count; }

    const type(index: unsigned int) : X509GeneralNameType throws(CryptoException) {
        return x509GeneralNameTypeOf(x509QueryNumber(16, _der, _policy, (unsigned long) index, 0uL));
    }
    /**
     * Raw content octets: IA5 text for RFC 822, DNS and URI; 4 or 16 address octets for IP;
     * the OID content for registered IDs; the Name DER for directory names; the contents of
     * the structure for other names.
     */
    const value(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        return x509QueryBytes(17, _der, _policy, (unsigned long) index, 0uL);
    }
    /**
     * Text of RFC 822, DNS and URI names (ASCII, embedded NULs refused), IP addresses
     * (dotted or colon notation), registered IDs (dotted OID) and directory names
     * (RFC 4514). Other kinds throw CryptoUnsupportedException.
     */
    const text(index: unsigned int) : String throws(CryptoException) {
        return x509QueryString(18, _der, _policy, (unsigned long) index, 0uL);
    }
    /** The Name of a directory name entry; throws CryptoInvalidInputException for other kinds. */
    const directoryName(index: unsigned int) : X509Name! throws(CryptoException) {
        if (type(index) != X509GeneralNameType::DirectoryName) throw CryptoInvalidInputException();
        bytes: unsigned byte[]! = value(index);
        try {
            return X509Name::parse(bytes, _policy);
        } finally {
            delete bytes;
        }
    }
}

/** Decoded authorityKeyIdentifier extension; every part is optional. */
public final class X509AuthorityKeyIdentifier {
    friend X509Certificate;
private:
    _der: unsigned byte[]!;
    _policy: CryptoLoadPolicy;

    X509AuthorityKeyIdentifier(der: const unsigned byte[], policy: CryptoLoadPolicy) : _policy(policy) {
        _der = x509Copy(der);
    }
    X509AuthorityKeyIdentifier(other: const X509AuthorityKeyIdentifier&) -> delete;
    operator =(other: const X509AuthorityKeyIdentifier&) -> delete;
public:
    ~X509AuthorityKeyIdentifier() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    const hasKeyIdentifier() : bool throws(CryptoException) { return x509QueryPresent(12, _der, _policy); }
    const keyIdentifier() : unsigned byte[]! throws(CryptoException) {
        if (!hasKeyIdentifier()) throw CryptoInvalidInputException();
        return x509QueryBytes(12, _der, _policy, 0uL, 0uL);
    }
    const hasAuthorityIssuer() : bool throws(CryptoException) { return x509QueryPresent(13, _der, _policy); }
    const authorityIssuer() : X509GeneralNames! throws(CryptoException) {
        if (!hasAuthorityIssuer()) throw CryptoInvalidInputException();
        bytes: unsigned byte[]! = x509QueryBytes(13, _der, _policy, 0uL, 0uL);
        try {
            return X509GeneralNames::parse(bytes, _policy);
        } finally {
            delete bytes;
        }
    }
    const hasAuthoritySerialNumber() : bool throws(CryptoException) { return x509QueryPresent(14, _der, _policy); }
    /** The raw INTEGER content octets of the authority certificate serial number. */
    const authoritySerialNumber() : unsigned byte[]! throws(CryptoException) {
        if (!hasAuthoritySerialNumber()) throw CryptoInvalidInputException();
        return x509QueryBytes(14, _der, _policy, 0uL, 0uL);
    }
}

/**
 * An immutable, parsed X.509 certificate (RFC 5280). Loading accepts one certificate as
 * strict DER or as a single PEM "CERTIFICATE" block; trailing data, indefinite or
 * non-minimal lengths, oversized or too deeply nested input, malformed names, times,
 * extensions or key info are rejected. The exact DER is retained and every field is a
 * view of it, so unknown extensions, attribute types and algorithms are preserved.
 *
 * This type inspects a certificate. Apart from the explicit signature-only
 * verifySignature calls, it does not verify the validity period against a clock,
 * revocation, names or any chain, and it does not decide trust.
 */
public final class X509Certificate {
private:
    _native: NativeX509Certificate*;
    _policy: CryptoLoadPolicy;

    X509Certificate(native: NativeX509Certificate*, policy: CryptoLoadPolicy)
        : _native(native), _policy(policy) {}
    X509Certificate(other: const X509Certificate&) -> delete;
    operator =(other: const X509Certificate&) -> delete;

    // Index of the single extension with this OID, -1 when absent; duplicates are malformed.
    const _findExtension(oid: const String&) : int throws(CryptoException) {
        count: unsigned int = extensionCount();
        found: int = -1;
        i: unsigned int = 0u;
        while (i < count) {
            candidate: String = extensionOid(i);
            if (candidate == oid) {
                if (found >= 0) throw CryptoMalformedInputException();
                found = (int) i;
            }
            ++i;
        }
        return found;
    }

    const _hasExtension(oid: const String&) : bool throws(CryptoException) {
        return _findExtension(oid) >= 0;
    }

    const _requiredValue(oid: const String&) : unsigned byte[]! throws(CryptoException) {
        index: int = _findExtension(oid);
        if (index < 0) throw CryptoInvalidInputException();
        return extensionValue((unsigned int) index);
    }

    const _names(oid: const String&) : X509GeneralNames! throws(CryptoException) {
        value: unsigned byte[]! = _requiredValue(oid);
        try {
            return X509GeneralNames::parse(value, _policy);
        } finally {
            delete value;
        }
    }
public:
    ~X509Certificate() {
        __k_x509_free(_native);
        _native = null;
    }

    /** Loads one certificate, detecting DER or PEM, with the default limits. */
    static load(data: const unsigned byte[]) : X509Certificate! throws(CryptoException) {
        return load(data, CryptoEncoding::Auto, CryptoLoadPolicy::defaults());
    }

    /**
     * Loads one certificate. The encoding is Auto, Der or Pem; any other value throws
     * CryptoInvalidInputException. The policy bounds input size, decoded size and ASN.1
     * depth. Structural errors throw CryptoMalformedInputException, exceeded limits
     * CryptoLimitException, and a PEM block that is not a CERTIFICATE
     * CryptoUnsupportedException.
     */
    static load(data: const unsigned byte[], encoding: CryptoEncoding, policy: CryptoLoadPolicy)
            : X509Certificate! throws(CryptoException) {
        id: int = 0;
        if (encoding == CryptoEncoding::Der) id = 1;
        else if (encoding == CryptoEncoding::Pem) id = 2;
        else if (encoding != CryptoEncoding::Auto) throw CryptoInvalidInputException();
        limits: unsigned long[]! = policy.toArray();
        try {
            status: int = 0;
            native: NativeX509Certificate* = __k_x509_parse(pwkdfData(data), (unsigned long) data.size,
                id, &limits[0u], &status);
            serCheck(status);
            if (native == null) throw CryptoOperationException();
            return new X509Certificate(native, policy);
        } finally {
            delete limits;
        }
    }

    /** Certificate version: 1, 2 or 3. */
    const version() : int throws(CryptoException) { return (int) x509CertNumber(_native, 0, 0uL); }

    /** The exact DER encoding as loaded. */
    const der() : unsigned byte[]! throws(CryptoException) { return x509CertBytes(_native, 1, 0uL); }
    /** PEM text ("CERTIFICATE" label, 64-column lines) of the exact DER. */
    const pem() : unsigned byte[]! throws(CryptoException) { return x509CertBytes(_native, 22, 0uL); }
    /** The exact DER of the signed TBSCertificate. */
    const tbsDer() : unsigned byte[]! throws(CryptoException) { return x509CertBytes(_native, 2, 0uL); }
    /** Byte-for-byte DER equality. */
    const sameEncodingAs(other: const X509Certificate&) : bool throws(CryptoException) {
        mine: unsigned byte[]! = der();
        try {
            theirs: unsigned byte[]! = other.der();
            try {
                return x509Same(mine, theirs);
            } finally {
                delete theirs;
            }
        } finally {
            delete mine;
        }
    }

    /** Raw INTEGER content octets (two's complement), as encoded. */
    const serialNumber() : unsigned byte[]! throws(CryptoException) { return x509CertBytes(_native, 8, 0uL); }
    /** True when the encoded serial number is negative (non-conforming but preserved). */
    const serialNumberIsNegative() : bool throws(CryptoException) {
        num: long = 0L;
        buffer: NativeSerBuffer* = x509CertBuffer(_native, 8, 0uL, &num);
        if (buffer != null) __k_ser_buf_release(buffer);
        return num != 0L;
    }

    /** DER of the outer signatureAlgorithm AlgorithmIdentifier, parameters included. */
    const signatureAlgorithmDer() : unsigned byte[]! throws(CryptoException) { return x509CertBytes(_native, 3, 0uL); }
    const signatureAlgorithmOid() : String throws(CryptoException) { return x509CertString(_native, 4, 0uL); }
    /** The OpenSSL short name of the signature algorithm, or an empty string when unknown. */
    const signatureAlgorithmName() : String throws(CryptoException) { return x509CertString(_native, 5, 0uL); }
    /** True when the TBS and outer signature AlgorithmIdentifiers are byte-identical. */
    const signatureAlgorithmsMatch() : bool throws(CryptoException) { return x509CertNumber(_native, 6, 0uL) != 0L; }
    /** The signature BIT STRING octets (the unused-bits octet is required to be zero and is omitted). */
    const signature() : unsigned byte[]! throws(CryptoException) { return x509CertBytes(_native, 7, 0uL); }

    const issuerDer() : unsigned byte[]! throws(CryptoException) { return x509CertBytes(_native, 9, 0uL); }
    const subjectDer() : unsigned byte[]! throws(CryptoException) { return x509CertBytes(_native, 10, 0uL); }
    const issuer() : X509Name! throws(CryptoException) {
        bytes: unsigned byte[]! = issuerDer();
        try {
            return X509Name::parse(bytes, _policy);
        } finally {
            delete bytes;
        }
    }
    const subject() : X509Name! throws(CryptoException) {
        bytes: unsigned byte[]! = subjectDer();
        try {
            return X509Name::parse(bytes, _policy);
        } finally {
            delete bytes;
        }
    }

    /**
     * Start of the validity period as an exact instant (certificates have whole-second
     * precision, so the fraction is always zero).
     */
    const notBefore() : k::time::Instant throws(CryptoException) {
        return x509InstantFromPosix(x509CertNumber(_native, 11, 0uL));
    }
    /** End of the validity period (inclusive), as an exact instant. */
    const notAfter() : k::time::Instant throws(CryptoException) {
        return x509InstantFromPosix(x509CertNumber(_native, 12, 0uL));
    }
    /** The encoded time text (UTCTime or GeneralizedTime). */
    const notBeforeText() : String throws(CryptoException) { return x509CertString(_native, 13, 0uL); }
    const notAfterText() : String throws(CryptoException) { return x509CertString(_native, 14, 0uL); }
    /**
     * True when notBefore <= at <= notAfter, compared exactly on the instant timeline: one
     * nanosecond past notAfter is outside the period, and an inserted leap second after a
     * 23:59:59 notAfter is outside it too. The caller supplies the instant, and no trust or
     * chain decision is implied.
     */
    const coversTime(at: const k::time::Instant&) : bool throws(CryptoException) {
        return notBefore() <= at && at <= notAfter();
    }

    /**
     * Signature-only check of this certificate against a DER SubjectPublicKeyInfo. No
     * signature-algorithm policy, validity period, issuer name, extension, purpose or
     * trust is evaluated, so Valid must never be read as "this certificate is trusted".
     * Use X509DirectCheckResult::evaluate for the direct issuer checks.
     */
    const verifySignature(issuerSpkiDer: const unsigned byte[]) : X509SignatureStatus throws(CryptoException) {
        mine: unsigned byte[]! = der();
        try {
            return x509VerifyDer(mine, issuerSpkiDer);
        } finally {
            delete mine;
        }
    }
    /** Signature-only check against the public key of another certificate (see verifySignature). */
    const verifySignatureBy(issuer: const X509Certificate&) : X509SignatureStatus throws(CryptoException) {
        spki: unsigned byte[]! = issuer.subjectPublicKeyInfoDer();
        try {
            return verifySignature(spki);
        } finally {
            delete spki;
        }
    }

    /** DER of the SubjectPublicKeyInfo, whatever the key algorithm. */
    const subjectPublicKeyInfoDer() : unsigned byte[]! throws(CryptoException) { return x509CertBytes(_native, 15, 0uL); }
    const publicKeyAlgorithmOid() : String throws(CryptoException) { return x509CertString(_native, 16, 0uL); }
    /**
     * The subject public key as a new independent owner. Key types or parameters the
     * provider-aware key API does not support throw CryptoUnsupportedException; the
     * SubjectPublicKeyInfo stays available.
     */
    const publicKey() : PublicKey! throws(CryptoException) {
        spki: unsigned byte[]! = subjectPublicKeyInfoDer();
        try {
            return AsymmetricKeySerialization::loadPublic(spki,
                KeyLoadOptions::detect().withEncoding(CryptoEncoding::Der)
                    .withFormat(CryptoFormat::Spki).withPolicy(_policy));
        } finally {
            delete spki;
        }
    }

    /** True when the optional issuerUniqueID (v2/v3) is present. */
    const hasIssuerUniqueId() : bool throws(CryptoException) {
        num: long = 0L;
        buffer: NativeSerBuffer* = x509CertBuffer(_native, 23, 0uL, &num);
        if (buffer != null) __k_ser_buf_release(buffer);
        return num != 0L;
    }
    /** BIT STRING content octets, including the leading unused-bits octet. */
    const issuerUniqueId() : unsigned byte[]! throws(CryptoException) {
        if (!hasIssuerUniqueId()) throw CryptoInvalidInputException();
        return x509CertBytes(_native, 23, 0uL);
    }
    const hasSubjectUniqueId() : bool throws(CryptoException) {
        num: long = 0L;
        buffer: NativeSerBuffer* = x509CertBuffer(_native, 24, 0uL, &num);
        if (buffer != null) __k_ser_buf_release(buffer);
        return num != 0L;
    }
    const subjectUniqueId() : unsigned byte[]! throws(CryptoException) {
        if (!hasSubjectUniqueId()) throw CryptoInvalidInputException();
        return x509CertBytes(_native, 24, 0uL);
    }

    // ---- Extensions (raw, in encoding order) ----

    const extensionCount() : unsigned int throws(CryptoException) { return (unsigned int) x509CertNumber(_native, 17, 0uL); }
    /** Dotted-decimal extension identifier. */
    const extensionOid(index: unsigned int) : String throws(CryptoException) {
        return x509CertString(_native, 18, (unsigned long) index);
    }
    const extensionIsCritical(index: unsigned int) : bool throws(CryptoException) {
        return x509CertNumber(_native, 19, (unsigned long) index) != 0L;
    }
    /** Content octets of the extnValue OCTET STRING (itself usually a DER value). */
    const extensionValue(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        return x509CertBytes(_native, 20, (unsigned long) index);
    }
    /** DER of the whole Extension SEQUENCE. */
    const extensionDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        return x509CertBytes(_native, 21, (unsigned long) index);
    }
    /**
     * Index of the extension with this dotted OID, or -1. Duplicate extensions are
     * preserved and listed by index; a lookup for a duplicated OID throws
     * CryptoMalformedInputException.
     */
    const indexOfExtension(oid: const String&) : int throws(CryptoException) {
        return _findExtension(oid);
    }

    // ---- Typed extensions (2.5.29.x); all other extensions stay raw ----

    const hasBasicConstraints() : bool throws(CryptoException) { return _hasExtension(String("2.5.29.19")); }
    const basicConstraints() : X509BasicConstraints throws(CryptoException) {
        value: unsigned byte[]! = _requiredValue(String("2.5.29.19"));
        try {
            num: long = 0L;
            num2: long = 0L;
            buffer: NativeSerBuffer* = x509Raw(7, value, _policy, 0uL, 0uL, &num, &num2);
            if (buffer != null) __k_ser_buf_release(buffer);
            if (num2 < 0L) return X509BasicConstraints(num != 0L, false, 0u);
            return X509BasicConstraints(num != 0L, true, (unsigned int) num2);
        } finally {
            delete value;
        }
    }

    const hasKeyUsage() : bool throws(CryptoException) { return _hasExtension(String("2.5.29.15")); }
    const keyUsage() : X509KeyUsage throws(CryptoException) {
        value: unsigned byte[]! = _requiredValue(String("2.5.29.15"));
        try {
            return X509KeyUsage((unsigned int) x509QueryNumber(8, value, _policy, 0uL, 0uL));
        } finally {
            delete value;
        }
    }

    const hasExtendedKeyUsage() : bool throws(CryptoException) { return _hasExtension(String("2.5.29.37")); }
    const extendedKeyUsageCount() : unsigned int throws(CryptoException) {
        value: unsigned byte[]! = _requiredValue(String("2.5.29.37"));
        try {
            return (unsigned int) x509QueryNumber(9, value, _policy, 0uL, 0uL);
        } finally {
            delete value;
        }
    }
    /** Dotted-decimal purpose identifier at index, in encoding order. */
    const extendedKeyUsageOid(index: unsigned int) : String throws(CryptoException) {
        value: unsigned byte[]! = _requiredValue(String("2.5.29.37"));
        try {
            return x509QueryString(10, value, _policy, (unsigned long) index, 0uL);
        } finally {
            delete value;
        }
    }

    const hasSubjectKeyIdentifier() : bool throws(CryptoException) { return _hasExtension(String("2.5.29.14")); }
    const subjectKeyIdentifier() : unsigned byte[]! throws(CryptoException) {
        value: unsigned byte[]! = _requiredValue(String("2.5.29.14"));
        try {
            return x509QueryBytes(11, value, _policy, 0uL, 0uL);
        } finally {
            delete value;
        }
    }

    const hasAuthorityKeyIdentifier() : bool throws(CryptoException) { return _hasExtension(String("2.5.29.35")); }
    const authorityKeyIdentifier() : X509AuthorityKeyIdentifier! throws(CryptoException) {
        value: unsigned byte[]! = _requiredValue(String("2.5.29.35"));
        try {
            // Parts are validated lazily; reject an undecodable value up front.
            x509QueryPresent(12, value, _policy);
            return new X509AuthorityKeyIdentifier(value, _policy);
        } finally {
            delete value;
        }
    }

    const hasSubjectAltNames() : bool throws(CryptoException) { return _hasExtension(String("2.5.29.17")); }
    const subjectAltNames() : X509GeneralNames! throws(CryptoException) { return _names(String("2.5.29.17")); }
    const hasIssuerAltNames() : bool throws(CryptoException) { return _hasExtension(String("2.5.29.18")); }
    const issuerAltNames() : X509GeneralNames! throws(CryptoException) { return _names(String("2.5.29.18")); }
}
