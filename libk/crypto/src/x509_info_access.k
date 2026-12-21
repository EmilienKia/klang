/*
 * K Language standard library -- X.509 authority and subject information access
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

// Typed, lossless access to the authorityInfoAccess (1.3.6.1.5.5.7.1.1) and
// subjectInfoAccess (1.3.6.1.5.5.7.1.11) extensions of RFC 5280, section 4.2.2.
//
// Both extensions share the AuthorityInfoAccessSyntax encoding:
//   SEQUENCE SIZE (1..MAX) OF AccessDescription
//   AccessDescription ::= SEQUENCE { accessMethod OBJECT IDENTIFIER, accessLocation GeneralName }
//
// Everything here is a DER walk implemented in K. Decoding keeps the exact extnValue octets, so
// unknown access methods and every GeneralName alternative stay available unchanged. Locations
// are returned as data only: nothing is fetched, no URI scheme is checked, and no trust,
// revocation or chain decision is derived from them.

private xiaMaximumSize() : unsigned int { return 1048576u; }
private xiaMaximumEntries() : unsigned int { return 1024u; }

private xiaLengthOctets(length: unsigned int) : unsigned int {
    if (length < 128u) return 1u;
    if (length < 256u) return 2u;
    if (length < 65536u) return 3u;
    if (length < 16777216u) return 4u;
    return 5u;
}

// Content length of the definite, minimally encoded length starting at pos; the content must fit before end.
private xiaContentLength(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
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
private xiaTlvSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end) throw CryptoMalformedInputException();
    if (((unsigned int) data[pos] & 31u) == 31u) throw CryptoMalformedInputException();
    length: unsigned int = xiaContentLength(data, pos + 1u, end);
    return 1u + xiaLengthOctets(length) + length;
}

// Offset of the content of the TLV at pos, which must already be known to be well formed.
private xiaContentStart(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    return pos + 1u + xiaLengthOctets(xiaContentLength(data, pos + 1u, end));
}

private xiaSlice(data: const unsigned byte[], from: unsigned int, count: unsigned int) : unsigned byte[]! {
    result: unsigned byte[]! = new unsigned byte[count];
    i: unsigned int = 0u;
    while (i < count) {
        result[i] = data[from + i];
        ++i;
    }
    return result;
}

// An OBJECT IDENTIFIER TLV with non-empty, properly terminated and non-padded arcs.
private xiaOidSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end || (unsigned int) data[pos] != 6u) throw CryptoMalformedInputException();
    size: unsigned int = xiaTlvSize(data, pos, end);
    start: unsigned int = xiaContentStart(data, pos, end);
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

// A GeneralName: a context tag 0..8 with the constructed bit the alternative requires.
private xiaGeneralNameSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end) throw CryptoMalformedInputException();
    tag: unsigned int = (unsigned int) data[pos];
    number: unsigned int = tag & 31u;
    if ((tag & 192u) != 128u || number > 8u) throw CryptoMalformedInputException();
    constructed: bool = number == 0u || number == 3u || number == 4u || number == 5u;
    if (((tag & 32u) != 0u) != constructed) throw CryptoMalformedInputException();
    return xiaTlvSize(data, pos, end);
}

// One AccessDescription TLV occupying exactly [start, end).
private xiaCheckDescription(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : void throws(CryptoException) {
    if ((unsigned int) data[start] != 48u) throw CryptoMalformedInputException();
    contentStart: unsigned int = xiaContentStart(data, start, end);
    locationStart: unsigned int = contentStart + xiaOidSize(data, contentStart, end);
    locationSize: unsigned int = xiaGeneralNameSize(data, locationStart, end);
    if (locationStart + locationSize != end) throw CryptoMalformedInputException();
}

// Validates a complete extnValue and returns its number of descriptions.
private xiaValidate(der: const unsigned byte[]) : unsigned int throws(CryptoException) {
    if (der.size > xiaMaximumSize()) throw CryptoLimitException();
    if (der.size == 0u || (unsigned int) der[0u] != 48u) throw CryptoMalformedInputException();
    if (xiaTlvSize(der, 0u, der.size) != der.size) throw CryptoMalformedInputException();
    pos: unsigned int = xiaContentStart(der, 0u, der.size);
    if (pos == der.size) throw CryptoMalformedInputException();
    count: unsigned int = 0u;
    while (pos < der.size) {
        if (count >= xiaMaximumEntries()) throw CryptoLimitException();
        size: unsigned int = xiaTlvSize(der, pos, der.size);
        xiaCheckDescription(der, pos, pos + size);
        pos = pos + size;
        ++count;
    }
    return count;
}

/**
 * Immutable decoded AuthorityInfoAccessSyntax value, used for both authorityInfoAccess and
 * subjectInfoAccess. The exact DER is retained: der() returns the input octets, and every
 * accessor is a view of it, so unknown access methods and unusual GeneralName alternatives are
 * preserved. Parsing checks the structure (a non-empty, definite and minimally encoded
 * SEQUENCE of at most 1024 descriptions, each an OID and a GeneralName with a context tag 0 to
 * 8 and the matching primitive or constructed form) but never interprets or fetches a
 * location; this is not validation of any kind.
 */
public final class X509InfoAccess {
private:
    _der: unsigned byte[]!;
    _count: unsigned int;

    X509InfoAccess(der: const unsigned byte[], count: unsigned int) : _count(count) {
        _der = x509Copy(der);
    }
    X509InfoAccess(other: const X509InfoAccess&) -> delete;
    operator =(other: const X509InfoAccess&) -> delete;

    const _descriptionStart(index: unsigned int) : unsigned int throws(CryptoException) {
        if (index >= _count) throw CryptoInvalidInputException();
        pos: unsigned int = xiaContentStart(_der, 0u, _der.size);
        i: unsigned int = 0u;
        while (i < index) {
            pos = pos + xiaTlvSize(_der, pos, _der.size);
            ++i;
        }
        return pos;
    }
    const _methodStart(index: unsigned int) : unsigned int throws(CryptoException) {
        start: unsigned int = _descriptionStart(index);
        return xiaContentStart(_der, start, start + xiaTlvSize(_der, start, _der.size));
    }
    const _locationStart(index: unsigned int) : unsigned int throws(CryptoException) {
        method: unsigned int = _methodStart(index);
        return method + xiaTlvSize(_der, method, _der.size);
    }
public:
    ~X509InfoAccess() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Validates and copies one extnValue (the DER SEQUENCE of descriptions). */
    static parse(der: const unsigned byte[]) : X509InfoAccess! throws(CryptoException) {
        count: unsigned int = xiaValidate(der);
        return new X509InfoAccess(der, count);
    }

    /** The exact DER of the extnValue. */
    const der() : unsigned byte[]! { return x509Copy(_der); }
    const sameEncodingAs(other: const X509InfoAccess&) : bool { return x509Same(_der, other._der); }
    const size() : unsigned int { return _count; }

    /** DER of the whole AccessDescription SEQUENCE. */
    const descriptionDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _descriptionStart(index);
        return xiaSlice(_der, start, xiaTlvSize(_der, start, _der.size));
    }
    /** DER of the accessMethod OBJECT IDENTIFIER, known or not. */
    const methodDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _methodStart(index);
        return xiaSlice(_der, start, xiaTlvSize(_der, start, _der.size));
    }
    /** Dotted-decimal accessMethod. */
    const methodOid(index: unsigned int) : String throws(CryptoException) {
        start: unsigned int = _methodStart(index);
        size: unsigned int = xiaTlvSize(_der, start, _der.size);
        contentStart: unsigned int = xiaContentStart(_der, start, _der.size);
        registered: unsigned byte[]! = xbTlv(0x88, xiaSlice(_der, contentStart, start + size - contentStart));
        names: X509GeneralNames! = X509GeneralNames::parse(xbSeq(registered));
        return names.text(0u);
    }

    /** DER of the whole accessLocation GeneralName (its tag included). */
    const locationDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _locationStart(index);
        return xiaSlice(_der, start, xiaTlvSize(_der, start, _der.size));
    }
    /** The GeneralName alternative; the ordinal is the context tag number. */
    const locationType(index: unsigned int) : X509GeneralNameType throws(CryptoException) {
        start: unsigned int = _locationStart(index);
        return x509GeneralNameTypeOf((long) ((unsigned int) _der[start] & 31u));
    }
    /** Raw content octets of the location (for a URI, its IA5String text). */
    const locationValue(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _locationStart(index);
        size: unsigned int = xiaTlvSize(_der, start, _der.size);
        contentStart: unsigned int = xiaContentStart(_der, start, _der.size);
        return xiaSlice(_der, contentStart, start + size - contentStart);
    }
    /**
     * Text of the location with the rules of X509GeneralNames::text (URI, DNS, RFC 822, IP,
     * registered ID, directory name); other alternatives throw CryptoUnsupportedException and
     * invalid content CryptoMalformedInputException.
     */
    const locationText(index: unsigned int) : String throws(CryptoException) {
        names: X509GeneralNames! = X509GeneralNames::parse(xbSeq(locationDer(index)));
        return names.text(0u);
    }
    /** The location as a one-entry X509GeneralNames, for directoryName and typed access. */
    const locationNames(index: unsigned int) : X509GeneralNames! throws(CryptoException) {
        return X509GeneralNames::parse(xbSeq(locationDer(index)));
    }

    /** Index of the first description at or after from whose method is oid, or -1. */
    const indexOfMethod(oid: const String&, from: unsigned int) : int throws(CryptoException) {
        i: unsigned int = from;
        while (i < _count) {
            if (methodOid(i) == oid) return (int) i;
            ++i;
        }
        return -1;
    }
    const hasMethod(oid: const String&) : bool throws(CryptoException) {
        return indexOfMethod(oid, 0u) >= 0;
    }
    /** True when a description with this method has a URI location. */
    const hasUri(oid: const String&) : bool throws(CryptoException) {
        i: unsigned int = 0u;
        while (i < _count) {
            if (locationType(i) == X509GeneralNameType::Uri && methodOid(i) == oid) return true;
            ++i;
        }
        return false;
    }
    /** URI text of the first description with this method and a URI location; CryptoInvalidInputException if none. */
    const firstUri(oid: const String&) : String throws(CryptoException) {
        i: unsigned int = 0u;
        while (i < _count) {
            if (locationType(i) == X509GeneralNameType::Uri && methodOid(i) == oid) return locationText(i);
            ++i;
        }
        throw CryptoInvalidInputException();
    }
}

/**
 * Builds an AuthorityInfoAccessSyntax value. Descriptions keep the order they are added in.
 * Methods are arbitrary dotted OIDs, so unknown methods are supported; helpers cover the
 * OCSP, caIssuers, caRepository and timeStamping methods with URI locations. Setters throw
 * CryptoInvalidInputException for refused values (CryptoLimitException beyond 1024
 * descriptions) and leave the builder unchanged. The builder is non-copyable and the result
 * is parsed back through X509InfoAccess::parse.
 */
public final class X509InfoAccessBuilder {
private:
    _items: unsigned byte[]!;
    _count: unsigned int;

    X509InfoAccessBuilder(other: const X509InfoAccessBuilder&) -> delete;
    operator =(other: const X509InfoAccessBuilder&) -> delete;

    _push(method: const String&, location: const unsigned byte[]) : X509InfoAccessBuilder& throws(CryptoException) {
        if (_count >= xiaMaximumEntries()) throw CryptoLimitException();
        try {
            if (xiaGeneralNameSize(location, 0u, location.size) != location.size) throw CryptoInvalidInputException();
            names: X509GeneralNames! = X509GeneralNames::parse(xbSeq(location));
        } catch (e: CryptoMalformedInputException&) {
            throw CryptoInvalidInputException();
        }
        entry: unsigned byte[]! = xbSeq(xbConcat(xbOidTlv(method), location));
        _items = xbConcat(_items, entry);
        ++_count;
        return this;
    }

    // The GeneralName TLV of a builder holding exactly one entry (the content of its SEQUENCE).
    static _only(names: X509GeneralNamesBuilder&) : unsigned byte[]! throws(CryptoException) {
        built: X509GeneralNames! = names.build();
        der: unsigned byte[]! = built.der();
        start: unsigned int = xiaContentStart(der, 0u, der.size);
        return xiaSlice(der, start, der.size - start);
    }
public:
    X509InfoAccessBuilder() : _count(0u) { _items = xbEmpty(); }

    const size() : unsigned int { return _count; }

    /** Any GeneralName, given as its complete DER TLV. */
    addGeneralName(method: const String&, generalNameDer: const unsigned byte[]) : X509InfoAccessBuilder& throws(CryptoException) {
        return _push(method, generalNameDer);
    }
    addUri(method: const String&, uri: const String&) : X509InfoAccessBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addUri(uri);
        return _push(method, _only(names));
    }
    addDns(method: const String&, name: const String&) : X509InfoAccessBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addDns(name);
        return _push(method, _only(names));
    }
    addEmail(method: const String&, address: const String&) : X509InfoAccessBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addEmail(address);
        return _push(method, _only(names));
    }
    addIp(method: const String&, address: const String&) : X509InfoAccessBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addIp(address);
        return _push(method, _only(names));
    }
    addIpOctets(method: const String&, octets: const unsigned byte[]) : X509InfoAccessBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addIpOctets(octets);
        return _push(method, _only(names));
    }
    addRegisteredId(method: const String&, oid: const String&) : X509InfoAccessBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addRegisteredId(oid);
        return _push(method, _only(names));
    }
    addDirectoryName(method: const String&, name: const X509Name&) : X509InfoAccessBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addDirectoryName(name);
        return _push(method, _only(names));
    }
    addOtherName(method: const String&, oid: const String&, valueDer: const unsigned byte[]) : X509InfoAccessBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addOtherName(oid, valueDer);
        return _push(method, _only(names));
    }

    /** id-ad-ocsp (1.3.6.1.5.5.7.48.1) with a URI location. */
    addOcsp(uri: const String&) : X509InfoAccessBuilder& throws(CryptoException) {
        return addUri(String("1.3.6.1.5.5.7.48.1"), uri);
    }
    /** id-ad-caIssuers (1.3.6.1.5.5.7.48.2) with a URI location. */
    addCaIssuers(uri: const String&) : X509InfoAccessBuilder& throws(CryptoException) {
        return addUri(String("1.3.6.1.5.5.7.48.2"), uri);
    }
    /** id-ad-timeStamping (1.3.6.1.5.5.7.48.3) with a URI location. */
    addTimeStamping(uri: const String&) : X509InfoAccessBuilder& throws(CryptoException) {
        return addUri(String("1.3.6.1.5.5.7.48.3"), uri);
    }
    /** id-ad-caRepository (1.3.6.1.5.5.7.48.5) with a URI location. */
    addCaRepository(uri: const String&) : X509InfoAccessBuilder& throws(CryptoException) {
        return addUri(String("1.3.6.1.5.5.7.48.5"), uri);
    }

    /** At least one description is required. */
    build() : X509InfoAccess! throws(CryptoException) {
        if (_count == 0u) throw CryptoInvalidInputException();
        return X509InfoAccess::parse(xbSeq(_items));
    }
}

/**
 * Reading and installing the two extensions on certificates through the existing raw
 * extension access and X509CertificateBuilder::addExtension. Nothing here reserves an OID or
 * removes a raw capability: the extensions stay available as raw extensions, installing one
 * here is exactly an addExtension call, and a second installation is refused by the builder's
 * duplicate rule. RFC 5280 requires both extensions to be non-critical, so they are always
 * installed non-critical (use addExtension directly for anything else).
 */
public final class X509InfoAccessExtensions {
private:
    X509InfoAccessExtensions() {}

    static _present(certificate: const X509Certificate&, oid: const String&) : bool throws(CryptoException) {
        return certificate.indexOfExtension(oid) >= 0;
    }
    static _load(certificate: const X509Certificate&, oid: const String&) : X509InfoAccess! throws(CryptoException) {
        index: int = certificate.indexOfExtension(oid);
        if (index < 0) throw CryptoInvalidInputException();
        value: unsigned byte[]! = certificate.extensionValue((unsigned int) index);
        return X509InfoAccess::parse(value);
    }
    static _critical(certificate: const X509Certificate&, oid: const String&) : bool throws(CryptoException) {
        index: int = certificate.indexOfExtension(oid);
        if (index < 0) throw CryptoInvalidInputException();
        return certificate.extensionIsCritical((unsigned int) index);
    }
public:
    static authorityInfoAccessOid() : String { return String("1.3.6.1.5.5.7.1.1"); }
    static subjectInfoAccessOid() : String { return String("1.3.6.1.5.5.7.1.11"); }

    static ocspMethodOid() : String { return String("1.3.6.1.5.5.7.48.1"); }
    static caIssuersMethodOid() : String { return String("1.3.6.1.5.5.7.48.2"); }
    static timeStampingMethodOid() : String { return String("1.3.6.1.5.5.7.48.3"); }
    static caRepositoryMethodOid() : String { return String("1.3.6.1.5.5.7.48.5"); }

    /** True when the certificate carries the extension; a duplicated extension throws CryptoMalformedInputException. */
    static hasAuthorityInfoAccess(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return _present(certificate, authorityInfoAccessOid());
    }
    /** Decoded extension; CryptoInvalidInputException when absent, CryptoMalformedInputException when its value is invalid. */
    static authorityInfoAccess(certificate: const X509Certificate&) : X509InfoAccess! throws(CryptoException) {
        return _load(certificate, authorityInfoAccessOid());
    }
    static isAuthorityInfoAccessCritical(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return _critical(certificate, authorityInfoAccessOid());
    }

    static hasSubjectInfoAccess(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return _present(certificate, subjectInfoAccessOid());
    }
    static subjectInfoAccess(certificate: const X509Certificate&) : X509InfoAccess! throws(CryptoException) {
        return _load(certificate, subjectInfoAccessOid());
    }
    static isSubjectInfoAccessCritical(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return _critical(certificate, subjectInfoAccessOid());
    }

    /** Adds a non-critical authorityInfoAccess through addExtension. */
    static addAuthorityInfoAccess(builder: X509CertificateBuilder&, info: const X509InfoAccess&)
            : X509CertificateBuilder& throws(CryptoException) {
        return builder.addExtension(authorityInfoAccessOid(), false, info.der());
    }
    /** Adds a non-critical subjectInfoAccess through addExtension. */
    static addSubjectInfoAccess(builder: X509CertificateBuilder&, info: const X509InfoAccess&)
            : X509CertificateBuilder& throws(CryptoException) {
        return builder.addExtension(subjectInfoAccessOid(), false, info.der());
    }
}
