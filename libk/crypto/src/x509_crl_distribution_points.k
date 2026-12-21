/*
 * K Language standard library -- X.509 CRL distribution points and freshest CRL
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

// Typed, lossless access to the cRLDistributionPoints (2.5.29.31) and freshestCRL (2.5.29.46)
// extensions of RFC 5280, sections 4.2.1.13 and 4.2.1.15. Both share one encoding:
//   CRLDistributionPoints ::= SEQUENCE SIZE (1..MAX) OF DistributionPoint
//   DistributionPoint ::= SEQUENCE {
//       distributionPoint [0] DistributionPointName OPTIONAL,
//       reasons           [1] ReasonFlags OPTIONAL,
//       cRLIssuer         [2] GeneralNames OPTIONAL }
//   DistributionPointName ::= CHOICE {
//       fullName                [0] GeneralNames,
//       nameRelativeToCRLIssuer [1] RelativeDistinguishedName }
//
// Everything here is a DER walk implemented in K. Decoding keeps the exact extnValue octets, so
// every GeneralName alternative (including unknown ones inside other names) stays available
// unchanged. Names are returned as data only: nothing is fetched, no URI scheme is checked, and
// no trust, revocation or chain decision is derived from them.

private xcdMaximumSize() : unsigned int { return 1048576u; }
private xcdMaximumPoints() : unsigned int { return 1024u; }
private xcdMaximumNames() : unsigned int { return 1024u; }

private xcdLengthOctets(length: unsigned int) : unsigned int {
    if (length < 128u) return 1u;
    if (length < 256u) return 2u;
    if (length < 65536u) return 3u;
    if (length < 16777216u) return 4u;
    return 5u;
}

// Content length of the definite, minimally encoded length at pos; the content must fit before end.
private xcdContentLength(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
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
private xcdTlvSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end) throw CryptoMalformedInputException();
    if (((unsigned int) data[pos] & 31u) == 31u) throw CryptoMalformedInputException();
    length: unsigned int = xcdContentLength(data, pos + 1u, end);
    return 1u + xcdLengthOctets(length) + length;
}

// Offset of the content of the TLV at pos, which must already be known to be well formed.
private xcdContentStart(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    return pos + 1u + xcdLengthOctets(xcdContentLength(data, pos + 1u, end));
}

private xcdSlice(data: const unsigned byte[], from: unsigned int, count: unsigned int) : unsigned byte[]! {
    result: unsigned byte[]! = new unsigned byte[count];
    i: unsigned int = 0u;
    while (i < count) {
        result[i] = data[from + i];
        ++i;
    }
    return result;
}

// An OBJECT IDENTIFIER TLV with non-empty, properly terminated and non-padded arcs.
private xcdOidSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end || (unsigned int) data[pos] != 6u) throw CryptoMalformedInputException();
    size: unsigned int = xcdTlvSize(data, pos, end);
    start: unsigned int = xcdContentStart(data, pos, end);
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
private xcdGeneralNameSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end) throw CryptoMalformedInputException();
    tag: unsigned int = (unsigned int) data[pos];
    number: unsigned int = tag & 31u;
    if ((tag & 192u) != 128u || number > 8u) throw CryptoMalformedInputException();
    constructed: bool = number == 0u || number == 3u || number == 4u || number == 5u;
    if (((tag & 32u) != 0u) != constructed) throw CryptoMalformedInputException();
    return xcdTlvSize(data, pos, end);
}

// GeneralNames content occupying exactly [start, end): one to 1024 GeneralNames.
private xcdCheckNames(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : void throws(CryptoException) {
    if (start >= end) throw CryptoMalformedInputException();
    pos: unsigned int = start;
    count: unsigned int = 0u;
    while (pos < end) {
        if (count >= xcdMaximumNames()) throw CryptoLimitException();
        pos = pos + xcdGeneralNameSize(data, pos, end);
        ++count;
    }
}

// RelativeDistinguishedName content occupying exactly [start, end): AttributeTypeAndValue
// SEQUENCEs, each an OID followed by exactly one value TLV.
private xcdCheckRdn(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : void throws(CryptoException) {
    if (start >= end) throw CryptoMalformedInputException();
    pos: unsigned int = start;
    count: unsigned int = 0u;
    while (pos < end) {
        if (count >= xcdMaximumNames()) throw CryptoLimitException();
        if ((unsigned int) data[pos] != 48u) throw CryptoMalformedInputException();
        size: unsigned int = xcdTlvSize(data, pos, end);
        stop: unsigned int = pos + size;
        valueStart: unsigned int = xcdContentStart(data, pos, stop);
        valueStart = valueStart + xcdOidSize(data, valueStart, stop);
        if (valueStart + xcdTlvSize(data, valueStart, stop) != stop) throw CryptoMalformedInputException();
        pos = stop;
        ++count;
    }
}

// ReasonFlags content (unused-bit octet plus at most two flag octets) of a DER named bit list:
// trailing zero bits are removed, so the last flag octet is non-zero and its unused-bit count
// is exactly its number of trailing zero bits. No flags at all is the single octet 0.
private xcdCheckReasons(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : void throws(CryptoException) {
    length: unsigned int = end - start;
    if (length < 1u || length > 3u) throw CryptoMalformedInputException();
    unused: unsigned int = (unsigned int) data[start];
    if (unused > 7u) throw CryptoMalformedInputException();
    if (length == 1u) {
        if (unused != 0u) throw CryptoMalformedInputException();
        return;
    }
    last: unsigned int = (unsigned int) data[end - 1u];
    if (last == 0u) throw CryptoMalformedInputException();
    if ((last & (((unsigned int) 1u << unused) - 1u)) != 0u) throw CryptoMalformedInputException();
    if (((last >> unused) & 1u) == 0u) throw CryptoMalformedInputException();
}

// One DistributionPoint SEQUENCE TLV occupying exactly [start, end).
private xcdCheckPoint(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : void throws(CryptoException) {
    if ((unsigned int) data[start] != 48u) throw CryptoMalformedInputException();
    pos: unsigned int = xcdContentStart(data, start, end);
    present: bool = false;
    if (pos < end && (unsigned int) data[pos] == 160u) {
        size: unsigned int = xcdTlvSize(data, pos, end);
        stop: unsigned int = pos + size;
        inner: unsigned int = xcdContentStart(data, pos, stop);
        if (inner >= stop) throw CryptoMalformedInputException();
        choice: unsigned int = (unsigned int) data[inner];
        if (inner + xcdTlvSize(data, inner, stop) != stop) throw CryptoMalformedInputException();
        content: unsigned int = xcdContentStart(data, inner, stop);
        if (choice == 160u) {
            xcdCheckNames(data, content, stop);
        } else if (choice == 161u) {
            xcdCheckRdn(data, content, stop);
        } else {
            throw CryptoMalformedInputException();
        }
        present = true;
        pos = stop;
    }
    if (pos < end && (unsigned int) data[pos] == 129u) {
        stop: unsigned int = pos + xcdTlvSize(data, pos, end);
        xcdCheckReasons(data, xcdContentStart(data, pos, stop), stop);
        pos = stop;
    }
    if (pos < end && (unsigned int) data[pos] == 162u) {
        stop: unsigned int = pos + xcdTlvSize(data, pos, end);
        xcdCheckNames(data, xcdContentStart(data, pos, stop), stop);
        present = true;
        pos = stop;
    }
    // RFC 5280: a DistributionPoint must not consist of only the reasons field.
    if (pos != end || !present) throw CryptoMalformedInputException();
}

// Validates a complete extnValue and returns its number of distribution points.
private xcdValidate(der: const unsigned byte[]) : unsigned int throws(CryptoException) {
    if (der.size > xcdMaximumSize()) throw CryptoLimitException();
    if (der.size == 0u || (unsigned int) der[0u] != 48u) throw CryptoMalformedInputException();
    if (xcdTlvSize(der, 0u, der.size) != der.size) throw CryptoMalformedInputException();
    pos: unsigned int = xcdContentStart(der, 0u, der.size);
    if (pos == der.size) throw CryptoMalformedInputException();
    count: unsigned int = 0u;
    while (pos < der.size) {
        if (count >= xcdMaximumPoints()) throw CryptoLimitException();
        size: unsigned int = xcdTlvSize(der, pos, der.size);
        xcdCheckPoint(der, pos, pos + size);
        pos = pos + size;
        ++count;
    }
    return count;
}

// Re-tags the content of the TLV at start as a new TLV with the given tag.
private xcdRetag(data: const unsigned byte[], start: unsigned int, tag: int) : unsigned byte[]! throws(CryptoException) {
    size: unsigned int = xcdTlvSize(data, start, data.size);
    content: unsigned int = xcdContentStart(data, start, data.size);
    return xbTlv(tag, xcdSlice(data, content, start + size - content));
}

/**
 * Immutable decoded CRLDistributionPoints value, used for both cRLDistributionPoints and
 * freshestCRL. The exact DER is retained: der() returns the input octets and every accessor
 * is a view of it, so any GeneralName alternative is preserved. Parsing checks the structure
 * (a non-empty, definite and minimally encoded SEQUENCE of at most 1024 points; each point
 * has at least a distributionPoint or a cRLIssuer, in this order, with reasons optionally
 * between them; GeneralNames are non-empty with context tags 0 to 8 in their primitive or
 * constructed form; ReasonFlags are a minimal DER named bit list of at most 16 bits) but never interprets
 * or fetches a name; this is not validation of any kind.
 */
public final class X509CrlDistributionPoints {
private:
    _der: unsigned byte[]!;
    _count: unsigned int;

    X509CrlDistributionPoints(der: const unsigned byte[], count: unsigned int) : _count(count) {
        _der = x509Copy(der);
    }
    X509CrlDistributionPoints(other: const X509CrlDistributionPoints&) -> delete;
    operator =(other: const X509CrlDistributionPoints&) -> delete;

    const _pointStart(index: unsigned int) : unsigned int throws(CryptoException) {
        if (index >= _count) throw CryptoInvalidInputException();
        pos: unsigned int = xcdContentStart(_der, 0u, _der.size);
        i: unsigned int = 0u;
        while (i < index) {
            pos = pos + xcdTlvSize(_der, pos, _der.size);
            ++i;
        }
        return pos;
    }
    // Offset of the point's child with this tag, or -1.
    const _find(index: unsigned int, tag: unsigned int) : int throws(CryptoException) {
        start: unsigned int = _pointStart(index);
        end: unsigned int = start + xcdTlvSize(_der, start, _der.size);
        pos: unsigned int = xcdContentStart(_der, start, end);
        while (pos < end) {
            if ((unsigned int) _der[pos] == tag) return (int) pos;
            pos = pos + xcdTlvSize(_der, pos, end);
        }
        return -1;
    }
    const _require(index: unsigned int, tag: unsigned int) : unsigned int throws(CryptoException) {
        found: int = _find(index, tag);
        if (found < 0) throw CryptoInvalidInputException();
        return (unsigned int) found;
    }
    // Offset of the DistributionPointName CHOICE TLV inside distributionPoint [0].
    const _choice(index: unsigned int) : unsigned int throws(CryptoException) {
        outer: unsigned int = _require(index, 160u);
        return xcdContentStart(_der, outer, outer + xcdTlvSize(_der, outer, _der.size));
    }
public:
    ~X509CrlDistributionPoints() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Validates and copies one extnValue (the DER SEQUENCE of distribution points). */
    static parse(der: const unsigned byte[]) : X509CrlDistributionPoints! throws(CryptoException) {
        count: unsigned int = xcdValidate(der);
        return new X509CrlDistributionPoints(der, count);
    }

    /** The exact DER of the extnValue. */
    const der() : unsigned byte[]! { return x509Copy(_der); }
    const sameEncodingAs(other: const X509CrlDistributionPoints&) : bool { return x509Same(_der, other._der); }
    const size() : unsigned int { return _count; }

    /** DER of the whole DistributionPoint SEQUENCE. */
    const pointDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _pointStart(index);
        return xcdSlice(_der, start, xcdTlvSize(_der, start, _der.size));
    }

    const hasDistributionPoint(index: unsigned int) : bool throws(CryptoException) { return _find(index, 160u) >= 0; }
    const hasFullName(index: unsigned int) : bool throws(CryptoException) {
        return hasDistributionPoint(index) && (unsigned int) _der[_choice(index)] == 160u;
    }
    const hasRelativeName(index: unsigned int) : bool throws(CryptoException) {
        return hasDistributionPoint(index) && (unsigned int) _der[_choice(index)] == 161u;
    }
    const hasReasons(index: unsigned int) : bool throws(CryptoException) { return _find(index, 129u) >= 0; }
    const hasCrlIssuer(index: unsigned int) : bool throws(CryptoException) { return _find(index, 162u) >= 0; }

    /**
     * DER of the DistributionPointName CHOICE as encoded (its [0] fullName or [1]
     * relative-name tag included); CryptoInvalidInputException when absent.
     */
    const distributionPointNameDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _choice(index);
        return xcdSlice(_der, start, xcdTlvSize(_der, start, _der.size));
    }
    /**
     * The fullName as an X509GeneralNames; CryptoInvalidInputException when the point has no
     * fullName. Typed access to a name can throw CryptoUnsupportedException or
     * CryptoMalformedInputException for alternatives or content it cannot decode; the exact
     * bytes stay available through fullNameDer.
     */
    const fullNames(index: unsigned int) : X509GeneralNames! throws(CryptoException) {
        return X509GeneralNames::parse(fullNameDer(index));
    }
    /** The fullName as a re-tagged GeneralNames SEQUENCE; its entries are the original octets. */
    const fullNameDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        if (!hasFullName(index)) throw CryptoInvalidInputException();
        return xcdRetag(_der, _choice(index), 48);
    }
    /** The nameRelativeToCRLIssuer as a re-tagged RelativeDistinguishedName SET. */
    const relativeNameDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        if (!hasRelativeName(index)) throw CryptoInvalidInputException();
        return xcdRetag(_der, _choice(index), 49);
    }

    /** DER of the reasons [1] BIT STRING as encoded. */
    const reasonsDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _require(index, 129u);
        return xcdSlice(_der, start, xcdTlvSize(_der, start, _der.size));
    }
    /**
     * ReasonFlags as a bit mask where named bit n of RFC 5280 is mask bit n (see
     * X509CrlDistributionPointsExtensions::reason*). Bits beyond the named ones are kept.
     */
    const reasonsMask(index: unsigned int) : unsigned int throws(CryptoException) {
        start: unsigned int = _require(index, 129u);
        content: unsigned int = xcdContentStart(_der, start, _der.size);
        end: unsigned int = start + xcdTlvSize(_der, start, _der.size);
        mask: unsigned int = 0u;
        octet: unsigned int = 0u;
        while (content + 1u + octet < end) {
            bits: unsigned int = (unsigned int) _der[content + 1u + octet];
            bit: unsigned int = 0u;
            while (bit < 8u) {
                if ((bits & (128u >> bit)) != 0u) mask = mask | ((unsigned int) 1u << (octet * 8u + bit));
                ++bit;
            }
            ++octet;
        }
        return mask;
    }

    /** DER of the cRLIssuer [2] element as encoded. */
    const crlIssuerElementDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _require(index, 162u);
        return xcdSlice(_der, start, xcdTlvSize(_der, start, _der.size));
    }
    /** The cRLIssuer as a re-tagged GeneralNames SEQUENCE; its entries are the original octets. */
    const crlIssuerDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        return xcdRetag(_der, _require(index, 162u), 48);
    }
    const crlIssuerNames(index: unsigned int) : X509GeneralNames! throws(CryptoException) {
        return X509GeneralNames::parse(crlIssuerDer(index));
    }

    /** True when some point has a fullName holding a URI name. */
    const hasUri() : bool throws(CryptoException) {
        i: unsigned int = 0u;
        while (i < _count) {
            if (hasFullName(i)) {
                names: X509GeneralNames! = fullNames(i);
                j: unsigned int = 0u;
                while (j < names.size()) {
                    if (names.type(j) == X509GeneralNameType::Uri) return true;
                    ++j;
                }
            }
            ++i;
        }
        return false;
    }
}

/**
 * Builds one DistributionPoint. At least a distribution point name (full or relative) or a
 * cRLIssuer is required, as RFC 5280 forbids a reasons-only point. Setters validate before
 * they change anything and throw CryptoInvalidInputException for refused values. Names are
 * given as complete DER, so every GeneralName alternative can be emitted unchanged; setting a
 * name again replaces the previous one. Non-copyable.
 */
public final class X509DistributionPointBuilder {
private:
    _name: unsigned byte[]!;
    _reasons: unsigned byte[]!;
    _issuer: unsigned byte[]!;

    X509DistributionPointBuilder(other: const X509DistributionPointBuilder&) -> delete;
    operator =(other: const X509DistributionPointBuilder&) -> delete;

    // The checked content of a GeneralNames SEQUENCE.
    static _namesContent(namesDer: const unsigned byte[]) : unsigned byte[]! throws(CryptoException) {
        try {
            if (namesDer.size == 0u || (unsigned int) namesDer[0u] != 48u) throw CryptoInvalidInputException();
            if (xcdTlvSize(namesDer, 0u, namesDer.size) != namesDer.size) throw CryptoInvalidInputException();
            start: unsigned int = xcdContentStart(namesDer, 0u, namesDer.size);
            xcdCheckNames(namesDer, start, namesDer.size);
            return xcdSlice(namesDer, start, namesDer.size - start);
        } catch (e: CryptoMalformedInputException&) {
            throw CryptoInvalidInputException();
        }
    }
public:
    X509DistributionPointBuilder() {
        _name = xbEmpty();
        _reasons = xbEmpty();
        _issuer = xbEmpty();
    }

    /** distributionPoint fullName from a DER GeneralNames SEQUENCE (every alternative allowed). */
    fullNameDer(namesDer: const unsigned byte[]) : X509DistributionPointBuilder& throws(CryptoException) {
        encoded: unsigned byte[]! = xbTlv(0xA0, xbTlv(0xA0, _namesContent(namesDer)));
        _name = encoded;
        return this;
    }
    fullName(names: const X509GeneralNames&) : X509DistributionPointBuilder& throws(CryptoException) {
        return fullNameDer(names.der());
    }
    /** fullName holding one URI. */
    fullNameUri(uri: const String&) : X509DistributionPointBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addUri(uri);
        built: X509GeneralNames! = names.build();
        return fullNameDer(built.der());
    }
    /** nameRelativeToCRLIssuer from a DER RelativeDistinguishedName SET. */
    relativeNameDer(rdnDer: const unsigned byte[]) : X509DistributionPointBuilder& throws(CryptoException) {
        try {
            if (rdnDer.size == 0u || (unsigned int) rdnDer[0u] != 49u) throw CryptoInvalidInputException();
            if (xcdTlvSize(rdnDer, 0u, rdnDer.size) != rdnDer.size) throw CryptoInvalidInputException();
            start: unsigned int = xcdContentStart(rdnDer, 0u, rdnDer.size);
            xcdCheckRdn(rdnDer, start, rdnDer.size);
            encoded: unsigned byte[]! = xbTlv(0xA0, xbTlv(0xA1, xcdSlice(rdnDer, start, rdnDer.size - start)));
            _name = encoded;
        } catch (e: CryptoMalformedInputException&) {
            throw CryptoInvalidInputException();
        }
        return this;
    }
    /**
     * ReasonFlags from a mask where named bit n is mask bit n. A zero mask or bits above 15
     * are refused. Encoded as a minimal DER named bit list.
     */
    reasons(mask: unsigned int) : X509DistributionPointBuilder& throws(CryptoException) {
        if (mask == 0u || mask > 65535u) throw CryptoInvalidInputException();
        first: unsigned int = 0u;
        second: unsigned int = 0u;
        bit: unsigned int = 0u;
        while (bit < 16u) {
            if ((mask & ((unsigned int) 1u << bit)) != 0u) {
                if (bit < 8u) first = first | (128u >> bit);
                else second = second | (128u >> (bit - 8u));
            }
            ++bit;
        }
        last: unsigned int = first;
        count: unsigned int = 1u;
        if (second != 0u) {
            last = second;
            count = 2u;
        }
        unused: unsigned int = 0u;
        while ((last & ((unsigned int) 1u << unused)) == 0u) ++unused;
        content: unsigned byte[]! = new unsigned byte[count + 1u];
        content[0u] = (unsigned byte) unused;
        content[1u] = (unsigned byte) first;
        if (count == 2u) content[2u] = (unsigned byte) second;
        encoded: unsigned byte[]! = xbTlv(0x81, content);
        _reasons = encoded;
        return this;
    }
    /** cRLIssuer from a DER GeneralNames SEQUENCE. */
    crlIssuerDer(namesDer: const unsigned byte[]) : X509DistributionPointBuilder& throws(CryptoException) {
        encoded: unsigned byte[]! = xbTlv(0xA2, _namesContent(namesDer));
        _issuer = encoded;
        return this;
    }
    crlIssuer(names: const X509GeneralNames&) : X509DistributionPointBuilder& throws(CryptoException) {
        return crlIssuerDer(names.der());
    }

    /** The DistributionPoint SEQUENCE DER; CryptoInvalidInputException without a name or issuer. */
    build() : unsigned byte[]! throws(CryptoException) {
        if (_name.size == 0u && _issuer.size == 0u) throw CryptoInvalidInputException();
        return xbSeq(xbConcat(xbConcat(_name, _reasons), _issuer));
    }
}

/**
 * Builds a CRLDistributionPoints value; points keep the order they are added in. addPoint
 * takes a built X509DistributionPointBuilder and addUri is the common single-URI form.
 * Refused values throw CryptoInvalidInputException (CryptoLimitException beyond 1024 points)
 * and leave the builder unchanged. The result is parsed back through
 * X509CrlDistributionPoints::parse. Non-copyable.
 */
public final class X509CrlDistributionPointsBuilder {
private:
    _items: unsigned byte[]!;
    _count: unsigned int;

    X509CrlDistributionPointsBuilder(other: const X509CrlDistributionPointsBuilder&) -> delete;
    operator =(other: const X509CrlDistributionPointsBuilder&) -> delete;
public:
    X509CrlDistributionPointsBuilder() : _count(0u) { _items = xbEmpty(); }

    const size() : unsigned int { return _count; }

    addPoint(point: X509DistributionPointBuilder&) : X509CrlDistributionPointsBuilder& throws(CryptoException) {
        if (_count >= xcdMaximumPoints()) throw CryptoLimitException();
        entry: unsigned byte[]! = point.build();
        _items = xbConcat(_items, entry);
        ++_count;
        return this;
    }
    /** A point whose fullName is one URI. */
    addUri(uri: const String&) : X509CrlDistributionPointsBuilder& throws(CryptoException) {
        point: X509DistributionPointBuilder;
        point.fullNameUri(uri);
        return addPoint(point);
    }

    /** At least one point is required. */
    build() : X509CrlDistributionPoints! throws(CryptoException) {
        if (_count == 0u) throw CryptoInvalidInputException();
        return X509CrlDistributionPoints::parse(xbSeq(_items));
    }
}

/**
 * Reading and installing the two extensions on certificates and reading them from CRLs
 * through the existing raw extension access and X509CertificateBuilder::addExtension.
 * Nothing here reserves an OID or removes a raw capability: both stay available as raw
 * extensions, and installing one is exactly an addExtension call (a second installation is
 * refused by the builder's duplicate rule). RFC 5280 requires both extensions to be
 * non-critical, so they are installed non-critical; use addExtension for anything else. The
 * decoded locations are never fetched and no revocation status is derived from them.
 */
public final class X509CrlDistributionPointsExtensions {
private:
    X509CrlDistributionPointsExtensions() {}

    static _load(certificate: const X509Certificate&, oid: const String&) : X509CrlDistributionPoints! throws(CryptoException) {
        index: int = certificate.indexOfExtension(oid);
        if (index < 0) throw CryptoInvalidInputException();
        value: unsigned byte[]! = certificate.extensionValue((unsigned int) index);
        return X509CrlDistributionPoints::parse(value);
    }
    static _critical(certificate: const X509Certificate&, oid: const String&) : bool throws(CryptoException) {
        index: int = certificate.indexOfExtension(oid);
        if (index < 0) throw CryptoInvalidInputException();
        return certificate.extensionIsCritical((unsigned int) index);
    }
    // CRLs have no OID lookup: the first match, or -1; duplicates make the value ambiguous.
    static _crlIndex(crl: const X509Crl&, oid: const String&) : int throws(CryptoException) {
        found: int = -1;
        i: unsigned int = 0u;
        count: unsigned int = crl.extensionCount();
        while (i < count) {
            if (crl.extensionOid(i) == oid) {
                if (found >= 0) throw CryptoMalformedInputException();
                found = (int) i;
            }
            ++i;
        }
        return found;
    }
public:
    static crlDistributionPointsOid() : String { return String("2.5.29.31"); }
    static freshestCrlOid() : String { return String("2.5.29.46"); }

    /** ReasonFlags mask bits (RFC 5280 named bit numbers). */
    static reasonKeyCompromise() : unsigned int { return 2u; }
    static reasonCaCompromise() : unsigned int { return 4u; }
    static reasonAffiliationChanged() : unsigned int { return 8u; }
    static reasonSuperseded() : unsigned int { return 16u; }
    static reasonCessationOfOperation() : unsigned int { return 32u; }
    static reasonCertificateHold() : unsigned int { return 64u; }
    static reasonPrivilegeWithdrawn() : unsigned int { return 128u; }
    static reasonAaCompromise() : unsigned int { return 256u; }

    /** True when the certificate carries the extension; a duplicated extension throws CryptoMalformedInputException. */
    static hasCrlDistributionPoints(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return certificate.indexOfExtension(crlDistributionPointsOid()) >= 0;
    }
    /** Decoded extension; CryptoInvalidInputException when absent, CryptoMalformedInputException when invalid. */
    static crlDistributionPoints(certificate: const X509Certificate&) : X509CrlDistributionPoints! throws(CryptoException) {
        return _load(certificate, crlDistributionPointsOid());
    }
    static isCrlDistributionPointsCritical(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return _critical(certificate, crlDistributionPointsOid());
    }

    static hasFreshestCrl(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return certificate.indexOfExtension(freshestCrlOid()) >= 0;
    }
    static freshestCrl(certificate: const X509Certificate&) : X509CrlDistributionPoints! throws(CryptoException) {
        return _load(certificate, freshestCrlOid());
    }
    static isFreshestCrlCritical(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return _critical(certificate, freshestCrlOid());
    }

    /** freshestCRL of a CRL (delta CRL locations); CryptoInvalidInputException when absent. */
    static hasFreshestCrl(crl: const X509Crl&) : bool throws(CryptoException) {
        return _crlIndex(crl, freshestCrlOid()) >= 0;
    }
    static freshestCrl(crl: const X509Crl&) : X509CrlDistributionPoints! throws(CryptoException) {
        index: int = _crlIndex(crl, freshestCrlOid());
        if (index < 0) throw CryptoInvalidInputException();
        value: unsigned byte[]! = crl.extensionValue((unsigned int) index);
        return X509CrlDistributionPoints::parse(value);
    }

    /** Adds a non-critical cRLDistributionPoints through addExtension. */
    static addCrlDistributionPoints(builder: X509CertificateBuilder&, points: const X509CrlDistributionPoints&)
            : X509CertificateBuilder& throws(CryptoException) {
        return builder.addExtension(crlDistributionPointsOid(), false, points.der());
    }
    /** Adds a non-critical freshestCRL through addExtension. */
    static addFreshestCrl(builder: X509CertificateBuilder&, points: const X509CrlDistributionPoints&)
            : X509CertificateBuilder& throws(CryptoException) {
        return builder.addExtension(freshestCrlOid(), false, points.der());
    }
}
