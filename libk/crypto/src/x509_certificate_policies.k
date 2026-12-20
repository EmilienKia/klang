/*
 * K Language standard library -- X.509 certificate policy extensions
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

// Typed, lossless access to the policy metadata extensions of RFC 5280, section 4.2.1:
//   certificatePolicies   2.5.29.32  SEQUENCE SIZE (1..MAX) OF PolicyInformation
//   policyMappings        2.5.29.33  SEQUENCE SIZE (1..MAX) OF SEQUENCE { OID, OID }
//   policyConstraints     2.5.29.36  SEQUENCE { [0] SkipCerts OPTIONAL, [1] SkipCerts OPTIONAL }
//   inhibitAnyPolicy      2.5.29.54  SkipCerts (INTEGER)
//
// Everything here is a bounded DER walk implemented in K. Decoding keeps the exact extnValue
// octets, so unknown policy and qualifier OIDs and the exact DER of every qualifier stay
// available unchanged. This is metadata only: there is no certification path validation, no
// policy tree and no policy enforcement, and nothing is fetched.

private xplMaximumSize() : unsigned int { return 1048576u; }
private xplMaximumEntries() : unsigned int { return 1024u; }
private xplMaximumQualifiers() : unsigned int { return 64u; }
private xplMaximumSkip() : long { return 2147483647L; }

private xplLengthOctets(length: unsigned int) : unsigned int {
    if (length < 128u) return 1u;
    if (length < 256u) return 2u;
    if (length < 65536u) return 3u;
    if (length < 16777216u) return 4u;
    return 5u;
}

// Content length of the definite, minimally encoded length starting at pos; the content must fit before end.
private xplContentLength(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end) throw CryptoMalformedInputException();
    first: unsigned int = (unsigned int) data[pos];
    length: unsigned int = 0u;
    consumed: unsigned int = 1u;
    if (first < 128u) {
        length = first;
    } else {
        count: unsigned int = first & 127u;
        if (count == 0u || count > 4u || count > end - pos - 1u) throw CryptoMalformedInputException();
        if ((unsigned int) data[pos + 1u] == 0u) throw CryptoMalformedInputException();
        i: unsigned int = 0u;
        while (i < count) {
            length = (length << 8u) | (unsigned int) data[pos + 1u + i];
            ++i;
        }
        if (length < 128u) throw CryptoMalformedInputException();
        consumed = 1u + count;
    }
    if (length > end - pos - consumed) throw CryptoMalformedInputException();
    return length;
}

// Total size of the TLV at pos (single-octet tag, definite minimal length) that fits before end.
private xplTlvSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end) throw CryptoMalformedInputException();
    if (((unsigned int) data[pos] & 31u) == 31u) throw CryptoMalformedInputException();
    length: unsigned int = xplContentLength(data, pos + 1u, end);
    return 1u + xplLengthOctets(length) + length;
}

// Number of identifier octets at pos: 1, or a minimally encoded high-tag-number form
// (tag number at least 31, at most 4 continuation octets) that must end before end.
private xplTagOctets(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end) throw CryptoMalformedInputException();
    if (((unsigned int) data[pos] & 31u) != 31u) return 1u;
    if (pos + 1u >= end || (unsigned int) data[pos + 1u] == 128u) throw CryptoMalformedInputException();
    i: unsigned int = 1u;
    while (((unsigned int) data[pos + i] & 128u) != 0u) {
        ++i;
        if (i > 4u || pos + i >= end) throw CryptoMalformedInputException();
    }
    if (i == 1u && (unsigned int) data[pos + 1u] < 31u) throw CryptoMalformedInputException();
    return i + 1u;
}

// Total size of an arbitrary TLV (any minimal tag form, definite minimal length) that fits before end.
private xplAnyTlvSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    tag: unsigned int = xplTagOctets(data, pos, end);
    length: unsigned int = xplContentLength(data, pos + tag, end);
    return tag + xplLengthOctets(length) + length;
}

// Offset of the content of the TLV at pos, which must already be known to be well formed.
private xplContentStart(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    return pos + 1u + xplLengthOctets(xplContentLength(data, pos + 1u, end));
}

private xplSlice(data: const unsigned byte[], from: unsigned int, count: unsigned int) : unsigned byte[]! {
    result: unsigned byte[]! = new unsigned byte[count];
    i: unsigned int = 0u;
    while (i < count) {
        result[i] = data[from + i];
        ++i;
    }
    return result;
}

// An OBJECT IDENTIFIER TLV with non-empty, properly terminated and non-padded arcs.
private xplOidSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end || (unsigned int) data[pos] != 6u) throw CryptoMalformedInputException();
    size: unsigned int = xplTlvSize(data, pos, end);
    start: unsigned int = xplContentStart(data, pos, end);
    stop: unsigned int = pos + size;
    if (start >= stop) throw CryptoMalformedInputException();
    if (((unsigned int) data[stop - 1u] & 128u) != 0u) throw CryptoMalformedInputException();
    arcStart: bool = true;
    i: unsigned int = start;
    while (i < stop) {
        octet: unsigned int = (unsigned int) data[i];
        if (arcStart && octet == 128u) throw CryptoMalformedInputException();
        arcStart = (octet & 128u) == 0u;
        ++i;
    }
    return size;
}

// Dotted-decimal text of the OID TLV at pos, which must already be known to be well formed.
private xplOidText(data: const unsigned byte[], pos: unsigned int, end: unsigned int) : String throws(CryptoException) {
    size: unsigned int = xplTlvSize(data, pos, end);
    start: unsigned int = xplContentStart(data, pos, end);
    registered: unsigned byte[]! = xbTlv(0x88, xplSlice(data, start, pos + size - start));
    names: X509GeneralNames! = X509GeneralNames::parse(xbSeq(registered));
    return names.text(0u);
}

// The value of the SkipCerts INTEGER (given a tag) at pos: non-negative, minimal, at most 2^31 - 1.
private xplSkipCerts(data: const unsigned byte[], pos: unsigned int, end: unsigned int, tag: unsigned int)
        : long throws(CryptoException) {
    if (pos >= end || (unsigned int) data[pos] != tag) throw CryptoMalformedInputException();
    size: unsigned int = xplTlvSize(data, pos, end);
    start: unsigned int = xplContentStart(data, pos, end);
    count: unsigned int = pos + size - start;
    if (count == 0u) throw CryptoMalformedInputException();
    first: unsigned int = (unsigned int) data[start];
    if ((first & 128u) != 0u) throw CryptoMalformedInputException();
    if (count > 1u && first == 0u && ((unsigned int) data[start + 1u] & 128u) == 0u) throw CryptoMalformedInputException();
    skip: unsigned int = 0u;
    if (first == 0u && count > 1u) skip = 1u;
    if (count - skip > 4u) throw CryptoLimitException();
    value: long = 0L;
    i: unsigned int = start + skip;
    while (i < start + count) {
        value = (value << 8L) | (long) data[i];
        ++i;
    }
    if (value > xplMaximumSkip()) throw CryptoLimitException();
    return value;
}

// Replaces the tag of a TLV (used to turn an INTEGER or IA5String into an implicit/other tag).
private xplRetag(der: const unsigned byte[], tag: unsigned int) : unsigned byte[]! {
    result: unsigned byte[]! = x509Copy(der);
    result[0u] = (unsigned byte) tag;
    return result;
}

// One PolicyQualifierInfo TLV occupying exactly [start, end): SEQUENCE { OID, ANY }.
private xplCheckQualifier(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : void throws(CryptoException) {
    if ((unsigned int) data[start] != 48u) throw CryptoMalformedInputException();
    contentStart: unsigned int = xplContentStart(data, start, end);
    qualifier: unsigned int = contentStart + xplOidSize(data, contentStart, end);
    if (qualifier + xplAnyTlvSize(data, qualifier, end) != end) throw CryptoMalformedInputException();
}

// One PolicyInformation TLV occupying exactly [start, end).
private xplCheckPolicy(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : void throws(CryptoException) {
    if ((unsigned int) data[start] != 48u) throw CryptoMalformedInputException();
    contentStart: unsigned int = xplContentStart(data, start, end);
    after: unsigned int = contentStart + xplOidSize(data, contentStart, end);
    if (after == end) return;
    if ((unsigned int) data[after] != 48u) throw CryptoMalformedInputException();
    listSize: unsigned int = xplTlvSize(data, after, end);
    if (after + listSize != end) throw CryptoMalformedInputException();
    pos: unsigned int = xplContentStart(data, after, end);
    if (pos == end) throw CryptoMalformedInputException();
    count: unsigned int = 0u;
    while (pos < end) {
        if (count >= xplMaximumQualifiers()) throw CryptoLimitException();
        size: unsigned int = xplTlvSize(data, pos, end);
        xplCheckQualifier(data, pos, pos + size);
        pos = pos + size;
        ++count;
    }
}

// One PolicyMapping TLV occupying exactly [start, end): SEQUENCE { OID, OID }.
private xplCheckMapping(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : void throws(CryptoException) {
    if ((unsigned int) data[start] != 48u) throw CryptoMalformedInputException();
    contentStart: unsigned int = xplContentStart(data, start, end);
    second: unsigned int = contentStart + xplOidSize(data, contentStart, end);
    if (second + xplOidSize(data, second, end) != end) throw CryptoMalformedInputException();
}

// Validates a complete non-empty SEQUENCE OF (kind 0 PolicyInformation, 1 PolicyMapping) and returns its size.
private xplValidateList(der: const unsigned byte[], kind: int) : unsigned int throws(CryptoException) {
    if (der.size > xplMaximumSize()) throw CryptoLimitException();
    if (der.size == 0u || (unsigned int) der[0u] != 48u) throw CryptoMalformedInputException();
    if (xplTlvSize(der, 0u, der.size) != der.size) throw CryptoMalformedInputException();
    pos: unsigned int = xplContentStart(der, 0u, der.size);
    if (pos == der.size) throw CryptoMalformedInputException();
    count: unsigned int = 0u;
    while (pos < der.size) {
        if (count >= xplMaximumEntries()) throw CryptoLimitException();
        size: unsigned int = xplTlvSize(der, pos, der.size);
        if (kind == 0) xplCheckPolicy(der, pos, pos + size);
        else xplCheckMapping(der, pos, pos + size);
        pos = pos + size;
        ++count;
    }
    return count;
}

// Start of the index-th entry of an already validated SEQUENCE OF.
private xplEntryStart(der: const unsigned byte[], index: unsigned int) : unsigned int throws(CryptoException) {
    pos: unsigned int = xplContentStart(der, 0u, der.size);
    i: unsigned int = 0u;
    while (i < index) {
        pos = pos + xplTlvSize(der, pos, der.size);
        ++i;
    }
    return pos;
}

/**
 * Immutable decoded certificatePolicies value (2.5.29.32). The exact DER is retained: der()
 * returns the input octets and every accessor is a view of it, so unknown policy and qualifier
 * OIDs and the exact DER of each qualifier are preserved. Parsing checks the structure (a
 * non-empty, definite and minimally encoded SEQUENCE of at most 1024 PolicyInformation, each
 * with an OID and an optional non-empty list of at most 64 qualifiers, each an OID followed by
 * exactly one TLV with a minimally encoded tag, high-tag-number forms included) but never interprets a qualifier's content, rejects
 * duplicate policy OIDs, or applies any policy. Not path validation of any kind.
 */
public final class X509CertificatePolicies {
private:
    _der: unsigned byte[]!;
    _count: unsigned int;

    X509CertificatePolicies(der: const unsigned byte[], count: unsigned int) : _count(count) {
        _der = x509Copy(der);
    }
    X509CertificatePolicies(other: const X509CertificatePolicies&) -> delete;
    operator =(other: const X509CertificatePolicies&) -> delete;

    const _policyStart(index: unsigned int) : unsigned int throws(CryptoException) {
        if (index >= _count) throw CryptoInvalidInputException();
        return xplEntryStart(_der, index);
    }
    // Start of the qualifiers SEQUENCE, or the end of the policy when it has none.
    const _afterOid(policy: unsigned int) : unsigned int throws(CryptoException) {
        end: unsigned int = policy + xplTlvSize(_der, policy, _der.size);
        contentStart: unsigned int = xplContentStart(_der, policy, end);
        return contentStart + xplTlvSize(_der, contentStart, end);
    }
    const _qualifierCountAt(policy: unsigned int) : unsigned int throws(CryptoException) {
        end: unsigned int = policy + xplTlvSize(_der, policy, _der.size);
        after: unsigned int = _afterOid(policy);
        if (after == end) return 0u;
        pos: unsigned int = xplContentStart(_der, after, end);
        count: unsigned int = 0u;
        while (pos < end) {
            pos = pos + xplTlvSize(_der, pos, end);
            ++count;
        }
        return count;
    }
    const _qualifierStart(policy: unsigned int, index: unsigned int) : unsigned int throws(CryptoException) {
        end: unsigned int = policy + xplTlvSize(_der, policy, _der.size);
        after: unsigned int = _afterOid(policy);
        if (after == end || index >= _qualifierCountAt(policy)) throw CryptoInvalidInputException();
        pos: unsigned int = xplContentStart(_der, after, end);
        i: unsigned int = 0u;
        while (i < index) {
            pos = pos + xplTlvSize(_der, pos, end);
            ++i;
        }
        return pos;
    }
    // Offset of the qualifier's OID (part 0), of its value TLV (part 1) or the end of the qualifier (part 2).
    const _qualifierParts(policy: unsigned int, index: unsigned int, part: int) : unsigned int throws(CryptoException) {
        start: unsigned int = _qualifierStart(policy, index);
        end: unsigned int = start + xplTlvSize(_der, start, _der.size);
        oid: unsigned int = xplContentStart(_der, start, end);
        if (part == 0) return oid;
        if (part == 1) return oid + xplTlvSize(_der, oid, end);
        return end;
    }
public:
    ~X509CertificatePolicies() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Validates and copies one extnValue (the DER SEQUENCE of PolicyInformation). */
    static parse(der: const unsigned byte[]) : X509CertificatePolicies! throws(CryptoException) {
        count: unsigned int = xplValidateList(der, 0);
        return new X509CertificatePolicies(der, count);
    }

    /** The exact DER of the extnValue. */
    const der() : unsigned byte[]! { return x509Copy(_der); }
    const sameEncodingAs(other: const X509CertificatePolicies&) : bool { return x509Same(_der, other._der); }
    const size() : unsigned int { return _count; }

    /** DER of the whole PolicyInformation SEQUENCE. */
    const policyDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _policyStart(index);
        return xplSlice(_der, start, xplTlvSize(_der, start, _der.size));
    }
    /** Dotted-decimal policyIdentifier, known or not. */
    const policyOid(index: unsigned int) : String throws(CryptoException) {
        start: unsigned int = _policyStart(index);
        end: unsigned int = start + xplTlvSize(_der, start, _der.size);
        return xplOidText(_der, xplContentStart(_der, start, end), end);
    }
    /** DER of the policyIdentifier OBJECT IDENTIFIER. */
    const policyOidDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _policyStart(index);
        end: unsigned int = start + xplTlvSize(_der, start, _der.size);
        oid: unsigned int = xplContentStart(_der, start, end);
        return xplSlice(_der, oid, xplTlvSize(_der, oid, end));
    }
    /** Number of qualifiers of a policy (0 when the optional list is absent). */
    const qualifierCount(index: unsigned int) : unsigned int throws(CryptoException) {
        return _qualifierCountAt(_policyStart(index));
    }
    /** DER of the whole PolicyQualifierInfo SEQUENCE. */
    const qualifierDer(index: unsigned int, qualifier: unsigned int) : unsigned byte[]! throws(CryptoException) {
        policy: unsigned int = _policyStart(index);
        start: unsigned int = _qualifierStart(policy, qualifier);
        return xplSlice(_der, start, xplTlvSize(_der, start, _der.size));
    }
    /** Dotted-decimal policyQualifierId, known or not. */
    const qualifierOid(index: unsigned int, qualifier: unsigned int) : String throws(CryptoException) {
        policy: unsigned int = _policyStart(index);
        start: unsigned int = _qualifierParts(policy, qualifier, 0);
        return xplOidText(_der, start, _qualifierParts(policy, qualifier, 2));
    }
    /** Exact DER TLV of the qualifier value, whatever its type. */
    const qualifierValueDer(index: unsigned int, qualifier: unsigned int) : unsigned byte[]! throws(CryptoException) {
        policy: unsigned int = _policyStart(index);
        start: unsigned int = _qualifierParts(policy, qualifier, 1);
        return xplSlice(_der, start, _qualifierParts(policy, qualifier, 2) - start);
    }
    /**
     * Text of a CPS pointer qualifier (id-qt-cps, 1.3.6.1.5.5.7.2.1, IA5String).
     * CryptoInvalidInputException when the qualifier is not a CPS pointer.
     */
    const cpsUri(index: unsigned int, qualifier: unsigned int) : String throws(CryptoException) {
        if (qualifierOid(index, qualifier) != String("1.3.6.1.5.5.7.2.1")) throw CryptoInvalidInputException();
        value: unsigned byte[]! = qualifierValueDer(index, qualifier);
        if ((unsigned int) value[0u] != 22u) throw CryptoInvalidInputException();
        names: X509GeneralNames! = X509GeneralNames::parse(xbSeq(xplRetag(value, 134u)));
        return names.text(0u);
    }

    /** Index of the first policy at or after from whose identifier is oid, or -1. */
    const indexOfPolicy(oid: const String&, from: unsigned int) : int throws(CryptoException) {
        i: unsigned int = from;
        while (i < _count) {
            if (policyOid(i) == oid) return (int) i;
            ++i;
        }
        return -1;
    }
    const hasPolicy(oid: const String&) : bool throws(CryptoException) {
        return indexOfPolicy(oid, 0u) >= 0;
    }
    /** True when anyPolicy (2.5.29.32.0) is listed. */
    const hasAnyPolicy() : bool throws(CryptoException) {
        return hasPolicy(String("2.5.29.32.0"));
    }
}

/**
 * Builds a certificatePolicies value. addPolicy starts a policy; addCpsQualifier,
 * addUserNoticeText and addQualifier append a qualifier to the most recently added policy.
 * Policy and qualifier OIDs are arbitrary dotted OIDs and a qualifier value is any single DER
 * TLV (kept byte for byte). Setters throw CryptoInvalidInputException for refused values
 * (CryptoLimitException beyond 1024 policies or 64 qualifiers per policy) and leave the builder
 * unchanged. Duplicate policy OIDs are not refused. The builder is non-copyable and the result
 * is parsed back through X509CertificatePolicies::parse.
 */
public final class X509CertificatePoliciesBuilder {
private:
    _items: unsigned byte[]!;
    _count: unsigned int;
    _hasCurrent: bool;
    _currentOid: unsigned byte[]!;
    _currentQualifiers: unsigned byte[]!;
    _currentCount: unsigned int;

    X509CertificatePoliciesBuilder(other: const X509CertificatePoliciesBuilder&) -> delete;
    operator =(other: const X509CertificatePoliciesBuilder&) -> delete;

    const _encodeCurrent() : unsigned byte[]! throws(CryptoException) {
        content: unsigned byte[]! = x509Copy(_currentOid);
        if (_currentCount > 0u) content = xbConcat(content, xbSeq(_currentQualifiers));
        return xbSeq(content);
    }
public:
    X509CertificatePoliciesBuilder() : _count(0u), _hasCurrent(false), _currentCount(0u) {
        _items = xbEmpty();
        _currentOid = xbEmpty();
        _currentQualifiers = xbEmpty();
    }

    /** Number of policies added so far. */
    const size() : unsigned int {
        if (_hasCurrent) return _count + 1u;
        return _count;
    }

    /** Starts a new policy with the given identifier (anyPolicy and unknown OIDs included). */
    addPolicy(oid: const String&) : X509CertificatePoliciesBuilder& throws(CryptoException) {
        if (size() >= xplMaximumEntries()) throw CryptoLimitException();
        oidTlv: unsigned byte[]! = xbOidTlv(oid);
        if (_hasCurrent) {
            _items = xbConcat(_items, _encodeCurrent());
            ++_count;
        }
        _hasCurrent = true;
        _currentOid = oidTlv;
        _currentQualifiers = xbEmpty();
        _currentCount = 0u;
        return this;
    }

    /** Appends any qualifier: its OID and its value as one complete DER TLV. */
    addQualifier(qualifierOid: const String&, valueDer: const unsigned byte[])
            : X509CertificatePoliciesBuilder& throws(CryptoException) {
        if (!_hasCurrent) throw CryptoInvalidInputException();
        if (_currentCount >= xplMaximumQualifiers()) throw CryptoLimitException();
        oidTlv: unsigned byte[]! = xbOidTlv(qualifierOid);
        try {
            if (xplAnyTlvSize(valueDer, 0u, valueDer.size) != valueDer.size) throw CryptoInvalidInputException();
        } catch (e: CryptoMalformedInputException&) {
            throw CryptoInvalidInputException();
        }
        _currentQualifiers = xbConcat(_currentQualifiers, xbSeq(xbConcat(oidTlv, valueDer)));
        ++_currentCount;
        return this;
    }

    /** id-qt-cps (1.3.6.1.5.5.7.2.1) with an IA5String URI. */
    addCpsQualifier(uri: const String&) : X509CertificatePoliciesBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addUri(uri);
        built: X509GeneralNames! = names.build();
        der: unsigned byte[]! = built.der();
        start: unsigned int = xplContentStart(der, 0u, der.size);
        value: unsigned byte[]! = xplRetag(xplSlice(der, start, der.size - start), 22u);
        return addQualifier(String("1.3.6.1.5.5.7.2.1"), value);
    }

    /** id-qt-unotice (1.3.6.1.5.5.7.2.2) with only an explicitText UTF8String (length is not limited here). */
    addUserNoticeText(text: const String&) : X509CertificatePoliciesBuilder& throws(CryptoException) {
        value: unsigned byte[]! = xbSeq(xbString(0x0C, text));
        return addQualifier(String("1.3.6.1.5.5.7.2.2"), value);
    }

    /** At least one policy is required. */
    build() : X509CertificatePolicies! throws(CryptoException) {
        if (size() == 0u) throw CryptoInvalidInputException();
        items: unsigned byte[]! = x509Copy(_items);
        if (_hasCurrent) items = xbConcat(items, _encodeCurrent());
        return X509CertificatePolicies::parse(xbSeq(items));
    }
}

/**
 * Immutable decoded policyMappings value (2.5.29.33): a non-empty SEQUENCE of at most 1024
 * (issuerDomainPolicy, subjectDomainPolicy) OID pairs. The exact DER is retained and every
 * OID, known or not (anyPolicy included), is exposed as written. Mappings are data only:
 * nothing is applied.
 */
public final class X509PolicyMappings {
private:
    _der: unsigned byte[]!;
    _count: unsigned int;

    X509PolicyMappings(der: const unsigned byte[], count: unsigned int) : _count(count) {
        _der = x509Copy(der);
    }
    X509PolicyMappings(other: const X509PolicyMappings&) -> delete;
    operator =(other: const X509PolicyMappings&) -> delete;

    const _oidAt(index: unsigned int, second: bool) : String throws(CryptoException) {
        if (index >= _count) throw CryptoInvalidInputException();
        start: unsigned int = xplEntryStart(_der, index);
        end: unsigned int = start + xplTlvSize(_der, start, _der.size);
        pos: unsigned int = xplContentStart(_der, start, end);
        if (second) pos = pos + xplTlvSize(_der, pos, end);
        return xplOidText(_der, pos, end);
    }
public:
    ~X509PolicyMappings() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    static parse(der: const unsigned byte[]) : X509PolicyMappings! throws(CryptoException) {
        count: unsigned int = xplValidateList(der, 1);
        return new X509PolicyMappings(der, count);
    }

    const der() : unsigned byte[]! { return x509Copy(_der); }
    const sameEncodingAs(other: const X509PolicyMappings&) : bool { return x509Same(_der, other._der); }
    const size() : unsigned int { return _count; }

    /** DER of the whole mapping SEQUENCE. */
    const mappingDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        if (index >= _count) throw CryptoInvalidInputException();
        start: unsigned int = xplEntryStart(_der, index);
        return xplSlice(_der, start, xplTlvSize(_der, start, _der.size));
    }
    const issuerDomainPolicy(index: unsigned int) : String throws(CryptoException) { return _oidAt(index, false); }
    const subjectDomainPolicy(index: unsigned int) : String throws(CryptoException) { return _oidAt(index, true); }

    const hasMapping(issuer: const String&, subject: const String&) : bool throws(CryptoException) {
        i: unsigned int = 0u;
        while (i < _count) {
            if (_oidAt(i, false) == issuer && _oidAt(i, true) == subject) return true;
            ++i;
        }
        return false;
    }
}

/**
 * Builds a policyMappings value. Order is kept and duplicates are not refused. RFC 5280 forbids
 * anyPolicy (2.5.29.32.0) on either side, so add() refuses it with CryptoInvalidInputException
 * (a parsed value still preserves it). Setters leave the builder unchanged on failure.
 */
public final class X509PolicyMappingsBuilder {
private:
    _items: unsigned byte[]!;
    _count: unsigned int;

    X509PolicyMappingsBuilder(other: const X509PolicyMappingsBuilder&) -> delete;
    operator =(other: const X509PolicyMappingsBuilder&) -> delete;
public:
    X509PolicyMappingsBuilder() : _count(0u) { _items = xbEmpty(); }

    const size() : unsigned int { return _count; }

    add(issuer: const String&, subject: const String&) : X509PolicyMappingsBuilder& throws(CryptoException) {
        if (_count >= xplMaximumEntries()) throw CryptoLimitException();
        any: String = String("2.5.29.32.0");
        issuerTlv: unsigned byte[]! = xbOidTlv(issuer);
        subjectTlv: unsigned byte[]! = xbOidTlv(subject);
        if (issuer == any || subject == any) throw CryptoInvalidInputException();
        _items = xbConcat(_items, xbSeq(xbConcat(issuerTlv, subjectTlv)));
        ++_count;
        return this;
    }

    /** At least one mapping is required. */
    build() : X509PolicyMappings! throws(CryptoException) {
        if (_count == 0u) throw CryptoInvalidInputException();
        return X509PolicyMappings::parse(xbSeq(_items));
    }
}

/**
 * Immutable decoded policyConstraints value (2.5.29.36): optional requireExplicitPolicy [0]
 * and inhibitPolicyMapping [1] skip counts, each an INTEGER between 0 and 2^31 - 1 (larger
 * values throw CryptoLimitException). At least one must be present. Metadata only: no policy
 * processing is performed.
 */
public final class X509PolicyConstraints {
private:
    _der: unsigned byte[]!;
    _require: long;
    _inhibit: long;

    X509PolicyConstraints(der: const unsigned byte[], require: long, inhibit: long) : _require(require), _inhibit(inhibit) {
        _der = x509Copy(der);
    }
    X509PolicyConstraints(other: const X509PolicyConstraints&) -> delete;
    operator =(other: const X509PolicyConstraints&) -> delete;
public:
    ~X509PolicyConstraints() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    static parse(der: const unsigned byte[]) : X509PolicyConstraints! throws(CryptoException) {
        if (der.size > xplMaximumSize()) throw CryptoLimitException();
        if (der.size == 0u || (unsigned int) der[0u] != 48u) throw CryptoMalformedInputException();
        if (xplTlvSize(der, 0u, der.size) != der.size) throw CryptoMalformedInputException();
        pos: unsigned int = xplContentStart(der, 0u, der.size);
        if (pos == der.size) throw CryptoMalformedInputException();
        require: long = -1L;
        inhibit: long = -1L;
        if ((unsigned int) der[pos] == 128u) {
            require = xplSkipCerts(der, pos, der.size, 128u);
            pos = pos + xplTlvSize(der, pos, der.size);
        }
        if (pos < der.size && (unsigned int) der[pos] == 129u) {
            inhibit = xplSkipCerts(der, pos, der.size, 129u);
            pos = pos + xplTlvSize(der, pos, der.size);
        }
        if (pos != der.size) throw CryptoMalformedInputException();
        return new X509PolicyConstraints(der, require, inhibit);
    }

    const der() : unsigned byte[]! { return x509Copy(_der); }
    const sameEncodingAs(other: const X509PolicyConstraints&) : bool { return x509Same(_der, other._der); }

    const hasRequireExplicitPolicy() : bool { return _require >= 0L; }
    /** SkipCerts of requireExplicitPolicy; CryptoInvalidInputException when absent. */
    const requireExplicitPolicy() : long throws(CryptoException) {
        if (_require < 0L) throw CryptoInvalidInputException();
        return _require;
    }
    const hasInhibitPolicyMapping() : bool { return _inhibit >= 0L; }
    /** SkipCerts of inhibitPolicyMapping; CryptoInvalidInputException when absent. */
    const inhibitPolicyMapping() : long throws(CryptoException) {
        if (_inhibit < 0L) throw CryptoInvalidInputException();
        return _inhibit;
    }
}

/**
 * Builds a policyConstraints value. Each setter takes a skip count between 0 and 2^31 - 1
 * (CryptoInvalidInputException otherwise); build() requires at least one field.
 */
public final class X509PolicyConstraintsBuilder {
private:
    _require: long;
    _inhibit: long;

    X509PolicyConstraintsBuilder(other: const X509PolicyConstraintsBuilder&) -> delete;
    operator =(other: const X509PolicyConstraintsBuilder&) -> delete;
public:
    X509PolicyConstraintsBuilder() : _require(-1L), _inhibit(-1L) {}

    requireExplicitPolicy(skipCerts: long) : X509PolicyConstraintsBuilder& throws(CryptoException) {
        if (skipCerts < 0L || skipCerts > xplMaximumSkip()) throw CryptoInvalidInputException();
        _require = skipCerts;
        return this;
    }
    inhibitPolicyMapping(skipCerts: long) : X509PolicyConstraintsBuilder& throws(CryptoException) {
        if (skipCerts < 0L || skipCerts > xplMaximumSkip()) throw CryptoInvalidInputException();
        _inhibit = skipCerts;
        return this;
    }

    build() : X509PolicyConstraints! throws(CryptoException) {
        if (_require < 0L && _inhibit < 0L) throw CryptoInvalidInputException();
        content: unsigned byte[]! = xbEmpty();
        if (_require >= 0L) content = xbConcat(content, xplRetag(xbInt(_require), 128u));
        if (_inhibit >= 0L) content = xbConcat(content, xplRetag(xbInt(_inhibit), 129u));
        return X509PolicyConstraints::parse(xbSeq(content));
    }
}

/**
 * Immutable decoded inhibitAnyPolicy value (2.5.29.54): one SkipCerts INTEGER between 0 and
 * 2^31 - 1 (larger values throw CryptoLimitException). Metadata only.
 */
public final class X509InhibitAnyPolicy {
private:
    _der: unsigned byte[]!;
    _skipCerts: long;

    X509InhibitAnyPolicy(der: const unsigned byte[], skipCerts: long) : _skipCerts(skipCerts) {
        _der = x509Copy(der);
    }
    X509InhibitAnyPolicy(other: const X509InhibitAnyPolicy&) -> delete;
    operator =(other: const X509InhibitAnyPolicy&) -> delete;
public:
    ~X509InhibitAnyPolicy() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    static parse(der: const unsigned byte[]) : X509InhibitAnyPolicy! throws(CryptoException) {
        if (der.size > xplMaximumSize()) throw CryptoLimitException();
        if (der.size == 0u) throw CryptoMalformedInputException();
        if (xplTlvSize(der, 0u, der.size) != der.size) throw CryptoMalformedInputException();
        return new X509InhibitAnyPolicy(der, xplSkipCerts(der, 0u, der.size, 2u));
    }
    /** Encodes SkipCerts (0 to 2^31 - 1; CryptoInvalidInputException otherwise). */
    static of(skipCerts: long) : X509InhibitAnyPolicy! throws(CryptoException) {
        if (skipCerts < 0L || skipCerts > xplMaximumSkip()) throw CryptoInvalidInputException();
        return parse(xbInt(skipCerts));
    }

    const der() : unsigned byte[]! { return x509Copy(_der); }
    const sameEncodingAs(other: const X509InhibitAnyPolicy&) : bool { return x509Same(_der, other._der); }
    const skipCerts() : long { return _skipCerts; }
}

/**
 * Reading and installing the four extensions through the existing raw extension access and
 * X509CertificateBuilder::addExtension. Nothing reserves an OID or removes a raw capability:
 * installing here is exactly an addExtension call (so a second installation is refused by its
 * duplicate rule) and the criticality is always chosen by the caller. RFC 5280 recommends
 * non-critical certificatePolicies, critical policyMappings and requires a critical
 * inhibitAnyPolicy; that is the caller's choice and is not enforced.
 */
public final class X509PolicyExtensions {
private:
    X509PolicyExtensions() {}

    static _value(certificate: const X509Certificate&, oid: const String&) : unsigned byte[]! throws(CryptoException) {
        index: int = certificate.indexOfExtension(oid);
        if (index < 0) throw CryptoInvalidInputException();
        return certificate.extensionValue((unsigned int) index);
    }
    static _critical(certificate: const X509Certificate&, oid: const String&) : bool throws(CryptoException) {
        index: int = certificate.indexOfExtension(oid);
        if (index < 0) throw CryptoInvalidInputException();
        return certificate.extensionIsCritical((unsigned int) index);
    }
public:
    static certificatePoliciesOid() : String { return String("2.5.29.32"); }
    static policyMappingsOid() : String { return String("2.5.29.33"); }
    static policyConstraintsOid() : String { return String("2.5.29.36"); }
    static inhibitAnyPolicyOid() : String { return String("2.5.29.54"); }
    static anyPolicyOid() : String { return String("2.5.29.32.0"); }
    static cpsQualifierOid() : String { return String("1.3.6.1.5.5.7.2.1"); }
    static userNoticeQualifierOid() : String { return String("1.3.6.1.5.5.7.2.2"); }

    /** True when present; a duplicated extension throws CryptoMalformedInputException. */
    static hasCertificatePolicies(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return certificate.indexOfExtension(certificatePoliciesOid()) >= 0;
    }
    /** Decoded extension; CryptoInvalidInputException when absent, CryptoMalformedInputException when invalid. */
    static certificatePolicies(certificate: const X509Certificate&) : X509CertificatePolicies! throws(CryptoException) {
        return X509CertificatePolicies::parse(_value(certificate, certificatePoliciesOid()));
    }
    static isCertificatePoliciesCritical(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return _critical(certificate, certificatePoliciesOid());
    }

    static hasPolicyMappings(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return certificate.indexOfExtension(policyMappingsOid()) >= 0;
    }
    static policyMappings(certificate: const X509Certificate&) : X509PolicyMappings! throws(CryptoException) {
        return X509PolicyMappings::parse(_value(certificate, policyMappingsOid()));
    }
    static isPolicyMappingsCritical(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return _critical(certificate, policyMappingsOid());
    }

    static hasPolicyConstraints(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return certificate.indexOfExtension(policyConstraintsOid()) >= 0;
    }
    static policyConstraints(certificate: const X509Certificate&) : X509PolicyConstraints! throws(CryptoException) {
        return X509PolicyConstraints::parse(_value(certificate, policyConstraintsOid()));
    }
    static isPolicyConstraintsCritical(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return _critical(certificate, policyConstraintsOid());
    }

    static hasInhibitAnyPolicy(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return certificate.indexOfExtension(inhibitAnyPolicyOid()) >= 0;
    }
    static inhibitAnyPolicy(certificate: const X509Certificate&) : X509InhibitAnyPolicy! throws(CryptoException) {
        return X509InhibitAnyPolicy::parse(_value(certificate, inhibitAnyPolicyOid()));
    }
    static isInhibitAnyPolicyCritical(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return _critical(certificate, inhibitAnyPolicyOid());
    }

    static addCertificatePolicies(builder: X509CertificateBuilder&, value: const X509CertificatePolicies&, critical: bool)
            : X509CertificateBuilder& throws(CryptoException) {
        return builder.addExtension(certificatePoliciesOid(), critical, value.der());
    }
    static addPolicyMappings(builder: X509CertificateBuilder&, value: const X509PolicyMappings&, critical: bool)
            : X509CertificateBuilder& throws(CryptoException) {
        return builder.addExtension(policyMappingsOid(), critical, value.der());
    }
    static addPolicyConstraints(builder: X509CertificateBuilder&, value: const X509PolicyConstraints&, critical: bool)
            : X509CertificateBuilder& throws(CryptoException) {
        return builder.addExtension(policyConstraintsOid(), critical, value.der());
    }
    static addInhibitAnyPolicy(builder: X509CertificateBuilder&, value: const X509InhibitAnyPolicy&, critical: bool)
            : X509CertificateBuilder& throws(CryptoException) {
        return builder.addExtension(inhibitAnyPolicyOid(), critical, value.der());
    }
}
