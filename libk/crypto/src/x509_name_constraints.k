/*
 * K Language standard library -- X.509 name constraints
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

// Typed, lossless access to the nameConstraints extension (2.5.29.30) of RFC 5280, section
// 4.2.1.10:
//   NameConstraints ::= SEQUENCE {
//       permittedSubtrees [0] GeneralSubtrees OPTIONAL,
//       excludedSubtrees  [1] GeneralSubtrees OPTIONAL }
//   GeneralSubtrees ::= SEQUENCE SIZE (1..MAX) OF GeneralSubtree
//   GeneralSubtree ::= SEQUENCE {
//       base    GeneralName,
//       minimum [0] BaseDistance DEFAULT 0,
//       maximum [1] BaseDistance OPTIONAL }
//
// Everything here is a DER walk implemented in K. Decoding keeps the exact extnValue octets, so
// every GeneralName alternative and every bound stay available unchanged. The value is data
// only: no chain, name or constraint is evaluated and nothing is fetched or trusted.

private xncMaximumSize() : unsigned int { return 1048576u; }
private xncMaximumSubtrees() : unsigned int { return 1024u; }

private xncLengthOctets(length: unsigned int) : unsigned int {
    if (length < 128u) return 1u;
    if (length < 256u) return 2u;
    if (length < 65536u) return 3u;
    if (length < 16777216u) return 4u;
    return 5u;
}

// Content length of the definite, minimally encoded length at pos; the content must fit before end.
private xncContentLength(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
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
private xncTlvSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end) throw CryptoMalformedInputException();
    if (((unsigned int) data[pos] & 31u) == 31u) throw CryptoMalformedInputException();
    length: unsigned int = xncContentLength(data, pos + 1u, end);
    return 1u + xncLengthOctets(length) + length;
}

// Offset of the content of the TLV at pos, which must already be known to be well formed.
private xncContentStart(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    return pos + 1u + xncLengthOctets(xncContentLength(data, pos + 1u, end));
}

private xncSlice(data: const unsigned byte[], from: unsigned int, count: unsigned int) : unsigned byte[]! {
    result: unsigned byte[]! = new unsigned byte[count];
    i: unsigned int = 0u;
    while (i < count) {
        result[i] = data[from + i];
        ++i;
    }
    return result;
}

// An OBJECT IDENTIFIER TLV with non-empty, properly terminated and non-padded arcs.
private xncOidSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end || (unsigned int) data[pos] != 6u) throw CryptoMalformedInputException();
    size: unsigned int = xncTlvSize(data, pos, end);
    start: unsigned int = xncContentStart(data, pos, end);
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

// A GeneralName: a context tag 0..8 with the constructed bit the alternative requires. Only the
// framing is checked, plus the minimal shape of otherName and directoryName; the content of
// the other alternatives (including empty names, valid as constraints) is kept as is.
private xncGeneralNameSize(data: const unsigned byte[], pos: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    if (pos >= end) throw CryptoMalformedInputException();
    tag: unsigned int = (unsigned int) data[pos];
    number: unsigned int = tag & 31u;
    if ((tag & 192u) != 128u || number > 8u) throw CryptoMalformedInputException();
    constructed: bool = number == 0u || number == 3u || number == 4u || number == 5u;
    if (((tag & 32u) != 0u) != constructed) throw CryptoMalformedInputException();
    size: unsigned int = xncTlvSize(data, pos, end);
    stop: unsigned int = pos + size;
    content: unsigned int = xncContentStart(data, pos, stop);
    if (number == 4u) {
        if (content >= stop || (unsigned int) data[content] != 48u) throw CryptoMalformedInputException();
        if (content + xncTlvSize(data, content, stop) != stop) throw CryptoMalformedInputException();
    }
    if (number == 0u) {
        value: unsigned int = content + xncOidSize(data, content, stop);
        if (value >= stop || (unsigned int) data[value] != 160u) throw CryptoMalformedInputException();
        if (value + xncTlvSize(data, value, stop) != stop) throw CryptoMalformedInputException();
    }
    return size;
}

// A BaseDistance: the content of a primitive INTEGER at [start, end) that is minimal and not negative.
private xncCheckDistance(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : void throws(CryptoException) {
    if (start >= end) throw CryptoMalformedInputException();
    first: unsigned int = (unsigned int) data[start];
    if (first >= 128u) throw CryptoMalformedInputException();
    if (end - start > 1u && first == 0u && ((unsigned int) data[start + 1u] & 128u) == 0u) {
        throw CryptoMalformedInputException();
    }
}

// True when the BaseDistance content at [start, end) is zero.
private xncDistanceIsZero(data: const unsigned byte[], start: unsigned int, end: unsigned int) : bool {
    return end - start == 1u && (unsigned int) data[start] == 0u;
}

// One GeneralSubtree SEQUENCE TLV occupying exactly [start, end).
private xncCheckSubtree(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : void throws(CryptoException) {
    if ((unsigned int) data[start] != 48u) throw CryptoMalformedInputException();
    pos: unsigned int = xncContentStart(data, start, end);
    pos = pos + xncGeneralNameSize(data, pos, end);
    if (pos < end && (unsigned int) data[pos] == 128u) {
        stop: unsigned int = pos + xncTlvSize(data, pos, end);
        content: unsigned int = xncContentStart(data, pos, stop);
        xncCheckDistance(data, content, stop);
        // minimum DEFAULT 0: DER forbids encoding the default value.
        if (xncDistanceIsZero(data, content, stop)) throw CryptoMalformedInputException();
        pos = stop;
    }
    if (pos < end && (unsigned int) data[pos] == 129u) {
        stop: unsigned int = pos + xncTlvSize(data, pos, end);
        xncCheckDistance(data, xncContentStart(data, pos, stop), stop);
        pos = stop;
    }
    if (pos != end) throw CryptoMalformedInputException();
}

// GeneralSubtrees content occupying exactly [start, end): one to 1024 GeneralSubtrees.
private xncCheckSubtrees(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : void throws(CryptoException) {
    if (start >= end) throw CryptoMalformedInputException();
    pos: unsigned int = start;
    count: unsigned int = 0u;
    while (pos < end) {
        if (count >= xncMaximumSubtrees()) throw CryptoLimitException();
        size: unsigned int = xncTlvSize(data, pos, end);
        xncCheckSubtree(data, pos, pos + size);
        pos = pos + size;
        ++count;
    }
}

// Number of GeneralSubtrees in already validated content [start, end).
private xncCountSubtrees(data: const unsigned byte[], start: unsigned int, end: unsigned int)
        : unsigned int throws(CryptoException) {
    pos: unsigned int = start;
    count: unsigned int = 0u;
    while (pos < end) {
        pos = pos + xncTlvSize(data, pos, end);
        ++count;
    }
    return count;
}

// Validates a complete extnValue: at least one of permittedSubtrees [0] and excludedSubtrees
// [1], in this order, and nothing else.
private xncValidate(der: const unsigned byte[]) : void throws(CryptoException) {
    if (der.size > xncMaximumSize()) throw CryptoLimitException();
    if (der.size == 0u || (unsigned int) der[0u] != 48u) throw CryptoMalformedInputException();
    if (xncTlvSize(der, 0u, der.size) != der.size) throw CryptoMalformedInputException();
    pos: unsigned int = xncContentStart(der, 0u, der.size);
    if (pos == der.size) throw CryptoMalformedInputException();
    if ((unsigned int) der[pos] == 160u) {
        stop: unsigned int = pos + xncTlvSize(der, pos, der.size);
        xncCheckSubtrees(der, xncContentStart(der, pos, stop), stop);
        pos = stop;
    }
    if (pos < der.size && (unsigned int) der[pos] == 161u) {
        stop: unsigned int = pos + xncTlvSize(der, pos, der.size);
        xncCheckSubtrees(der, xncContentStart(der, pos, stop), stop);
        pos = stop;
    }
    if (pos != der.size) throw CryptoMalformedInputException();
}

// Offset of the section ([0] permitted or [1] excluded) of a validated value, or -1.
private xncSection(der: const unsigned byte[], excluded: bool) : int throws(CryptoException) {
    wanted: unsigned int = 160u;
    if (excluded) wanted = 161u;
    pos: unsigned int = xncContentStart(der, 0u, der.size);
    while (pos < der.size) {
        if ((unsigned int) der[pos] == wanted) return (int) pos;
        pos = pos + xncTlvSize(der, pos, der.size);
    }
    return -1;
}

// DER INTEGER with the given tag holding a minimal, non-negative big-endian encoding of value.
private xncDistance(tag: int, value: unsigned long) : unsigned byte[]! throws(CryptoException) {
    count: unsigned int = 1u;
    rest: unsigned long = value >> 8uL;
    while (rest != 0uL) {
        ++count;
        rest = rest >> 8uL;
    }
    shift: unsigned long = (unsigned long) ((count - 1u) * 8u);
    pad: unsigned int = 0u;
    if (((value >> shift) & 128uL) != 0uL) pad = 1u;
    content: unsigned byte[]! = new unsigned byte[count + pad];
    if (pad == 1u) content[0u] = 0;
    i: unsigned int = 0u;
    while (i < count) {
        shift = (unsigned long) ((count - 1u - i) * 8u);
        content[pad + i] = (unsigned byte) ((value >> shift) & 255uL);
        ++i;
    }
    return xbTlv(tag, content);
}

/**
 * Immutable decoded NameConstraints value. The exact DER is retained: der() returns the input
 * octets and every accessor is a view of it, so any GeneralName alternative and any bound is
 * preserved. Parsing checks the structure (a definite, minimally encoded SEQUENCE with at
 * least one of permittedSubtrees and excludedSubtrees, in this order, of one to 1024
 * GeneralSubtrees each; every base is a GeneralName with a context tag 0 to 8 in the form the
 * alternative requires; minimum and maximum are minimal non-negative INTEGERs and an
 * explicit minimum of 0, the DEFAULT, is refused as non-DER) but never evaluates a
 * constraint; this is not name or chain validation of any kind. Subtree accessors take
 * `excluded` to select the excluded rather than the permitted list; an index out of range
 * or a missing list throws CryptoInvalidInputException.
 */
public final class X509NameConstraints {
private:
    _der: unsigned byte[]!;
    _permitted: unsigned int;
    _excluded: unsigned int;

    X509NameConstraints(der: const unsigned byte[], permitted: unsigned int, excluded: unsigned int)
        : _permitted(permitted), _excluded(excluded) {
        _der = x509Copy(der);
    }
    X509NameConstraints(other: const X509NameConstraints&) -> delete;
    operator =(other: const X509NameConstraints&) -> delete;

    const _subtreeStart(excluded: bool, index: unsigned int) : unsigned int throws(CryptoException) {
        if (index >= subtreeCount(excluded)) throw CryptoInvalidInputException();
        section: int = xncSection(_der, excluded);
        stop: unsigned int = (unsigned int) section + xncTlvSize(_der, (unsigned int) section, _der.size);
        pos: unsigned int = xncContentStart(_der, (unsigned int) section, stop);
        i: unsigned int = 0u;
        while (i < index) {
            pos = pos + xncTlvSize(_der, pos, stop);
            ++i;
        }
        return pos;
    }
    // Offset of the base GeneralName TLV of the subtree.
    const _base(excluded: bool, index: unsigned int) : unsigned int throws(CryptoException) {
        start: unsigned int = _subtreeStart(excluded, index);
        return xncContentStart(_der, start, start + xncTlvSize(_der, start, _der.size));
    }
    // Offset of the subtree's minimum (tag 128) or maximum (tag 129) INTEGER TLV, or -1.
    const _bound(excluded: bool, index: unsigned int, tag: unsigned int) : int throws(CryptoException) {
        start: unsigned int = _subtreeStart(excluded, index);
        end: unsigned int = start + xncTlvSize(_der, start, _der.size);
        pos: unsigned int = _base(excluded, index);
        pos = pos + xncTlvSize(_der, pos, end);
        while (pos < end) {
            if ((unsigned int) _der[pos] == tag) return (int) pos;
            pos = pos + xncTlvSize(_der, pos, end);
        }
        return -1;
    }
    const _distanceValue(offset: unsigned int) : unsigned long throws(CryptoException) {
        content: unsigned int = xncContentStart(_der, offset, _der.size);
        end: unsigned int = offset + xncTlvSize(_der, offset, _der.size);
        if (end - content > 1u && (unsigned int) _der[content] == 0u) ++content;
        if (end - content > 8u) throw CryptoUnsupportedException();
        value: unsigned long = 0uL;
        while (content < end) {
            value = (value << 8uL) | (unsigned long) _der[content];
            ++content;
        }
        return value;
    }
    const _sectionDer(excluded: bool) : unsigned byte[]! throws(CryptoException) {
        section: int = xncSection(_der, excluded);
        if (section < 0) throw CryptoInvalidInputException();
        size: unsigned int = xncTlvSize(_der, (unsigned int) section, _der.size);
        content: unsigned int = xncContentStart(_der, (unsigned int) section, _der.size);
        return xbSeq(xncSlice(_der, content, (unsigned int) section + size - content));
    }
public:
    ~X509NameConstraints() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Validates and copies one extnValue (the DER NameConstraints SEQUENCE). */
    static parse(der: const unsigned byte[]) : X509NameConstraints! throws(CryptoException) {
        xncValidate(der);
        permitted: unsigned int = 0u;
        excluded: unsigned int = 0u;
        section: int = xncSection(der, false);
        if (section >= 0) {
            stop: unsigned int = (unsigned int) section + xncTlvSize(der, (unsigned int) section, der.size);
            permitted = xncCountSubtrees(der, xncContentStart(der, (unsigned int) section, stop), stop);
        }
        section = xncSection(der, true);
        if (section >= 0) {
            stop: unsigned int = (unsigned int) section + xncTlvSize(der, (unsigned int) section, der.size);
            excluded = xncCountSubtrees(der, xncContentStart(der, (unsigned int) section, stop), stop);
        }
        return new X509NameConstraints(der, permitted, excluded);
    }

    /** The exact DER of the extnValue. */
    const der() : unsigned byte[]! { return x509Copy(_der); }
    const sameEncodingAs(other: const X509NameConstraints&) : bool { return x509Same(_der, other._der); }

    const hasPermitted() : bool { return _permitted != 0u; }
    const hasExcluded() : bool { return _excluded != 0u; }
    const subtreeCount(excluded: bool) : unsigned int {
        if (excluded) return _excluded;
        return _permitted;
    }
    const permittedSize() : unsigned int { return _permitted; }
    const excludedSize() : unsigned int { return _excluded; }

    /** The permitted or excluded list as a re-tagged GeneralSubtrees SEQUENCE; entries are the original octets. */
    const subtreesDer(excluded: bool) : unsigned byte[]! throws(CryptoException) { return _sectionDer(excluded); }

    /** DER of the whole GeneralSubtree SEQUENCE. */
    const subtreeDer(excluded: bool, index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _subtreeStart(excluded, index);
        return xncSlice(_der, start, xncTlvSize(_der, start, _der.size));
    }
    /** DER of the base GeneralName as encoded, whatever its alternative. */
    const baseDer(excluded: bool, index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _base(excluded, index);
        return xncSlice(_der, start, xncTlvSize(_der, start, _der.size));
    }
    const baseType(excluded: bool, index: unsigned int) : X509GeneralNameType throws(CryptoException) {
        return x509GeneralNameTypeOf((long) ((unsigned int) _der[_base(excluded, index)] & 31u));
    }
    /** Raw content octets of the base (for an IP address, the address followed by its mask). */
    const baseValue(excluded: bool, index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        start: unsigned int = _base(excluded, index);
        content: unsigned int = xncContentStart(_der, start, _der.size);
        return xncSlice(_der, content, start + xncTlvSize(_der, start, _der.size) - content);
    }
    /**
     * The base as a one-entry X509GeneralNames. Typed access to its text can throw
     * CryptoUnsupportedException or CryptoMalformedInputException (an IP constraint holds an
     * address and a mask); baseDer and baseValue always work.
     */
    const baseNames(excluded: bool, index: unsigned int) : X509GeneralNames! throws(CryptoException) {
        return X509GeneralNames::parse(xbSeq(baseDer(excluded, index)));
    }

    /** True when the subtree encodes a minimum (never the default 0). */
    const hasMinimum(excluded: bool, index: unsigned int) : bool throws(CryptoException) {
        return _bound(excluded, index, 128u) >= 0;
    }
    const hasMaximum(excluded: bool, index: unsigned int) : bool throws(CryptoException) {
        return _bound(excluded, index, 129u) >= 0;
    }
    /** DER of the [0] minimum as encoded; CryptoInvalidInputException when absent. */
    const minimumDer(excluded: bool, index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        offset: int = _bound(excluded, index, 128u);
        if (offset < 0) throw CryptoInvalidInputException();
        return xncSlice(_der, (unsigned int) offset, xncTlvSize(_der, (unsigned int) offset, _der.size));
    }
    const maximumDer(excluded: bool, index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        offset: int = _bound(excluded, index, 129u);
        if (offset < 0) throw CryptoInvalidInputException();
        return xncSlice(_der, (unsigned int) offset, xncTlvSize(_der, (unsigned int) offset, _der.size));
    }
    /** Effective minimum: 0 (the default) when absent. CryptoUnsupportedException beyond 64 bits (use minimumDer). */
    const minimum(excluded: bool, index: unsigned int) : unsigned long throws(CryptoException) {
        offset: int = _bound(excluded, index, 128u);
        if (offset < 0) return 0uL;
        return _distanceValue((unsigned int) offset);
    }
    /** Maximum; CryptoInvalidInputException when absent (unbounded), CryptoUnsupportedException beyond 64 bits. */
    const maximum(excluded: bool, index: unsigned int) : unsigned long throws(CryptoException) {
        offset: int = _bound(excluded, index, 129u);
        if (offset < 0) throw CryptoInvalidInputException();
        return _distanceValue((unsigned int) offset);
    }
}

/**
 * Builds a NameConstraints value. Subtrees keep the order they are added in within each list.
 * Bases are complete GeneralName DER, so every alternative can be emitted unchanged; typed
 * helpers cover the common DNS, e-mail, URI and IP forms. A minimum of 0 is never encoded (it
 * is the DEFAULT). Refused values throw CryptoInvalidInputException (CryptoLimitException
 * beyond 1024 subtrees per list) and leave the builder unchanged. At least one subtree is
 * required by build(), and the result is parsed back through X509NameConstraints::parse.
 * Non-copyable.
 */
public final class X509NameConstraintsBuilder {
private:
    _permitted: unsigned byte[]!;
    _excluded: unsigned byte[]!;
    _permittedCount: unsigned int;
    _excludedCount: unsigned int;

    X509NameConstraintsBuilder(other: const X509NameConstraintsBuilder&) -> delete;
    operator =(other: const X509NameConstraintsBuilder&) -> delete;

    // Checked complete base GeneralName TLV.
    static _checkedBase(baseDer: const unsigned byte[]) : void throws(CryptoException) {
        try {
            if (baseDer.size == 0u || xncGeneralNameSize(baseDer, 0u, baseDer.size) != baseDer.size) {
                throw CryptoInvalidInputException();
            }
        } catch (e: CryptoMalformedInputException&) {
            throw CryptoInvalidInputException();
        }
    }
    static _subtree(baseDer: const unsigned byte[], minimum: unsigned long, hasMaximum: bool, maximum: unsigned long)
            : unsigned byte[]! throws(CryptoException) {
        _checkedBase(baseDer);
        content: unsigned byte[]! = xbConcat(baseDer, xbEmpty());
        if (minimum != 0uL) content = xbConcat(content, xncDistance(0x80, minimum));
        if (hasMaximum) content = xbConcat(content, xncDistance(0x81, maximum));
        return xbSeq(content);
    }
    _append(excluded: bool, subtree: const unsigned byte[]) : X509NameConstraintsBuilder& throws(CryptoException) {
        if (subtreeCount(excluded) >= xncMaximumSubtrees()) throw CryptoLimitException();
        if (excluded) {
            _excluded = xbConcat(_excluded, subtree);
            ++_excludedCount;
        } else {
            _permitted = xbConcat(_permitted, subtree);
            ++_permittedCount;
        }
        return this;
    }
    _addBase(excluded: bool, baseDer: const unsigned byte[], minimum: unsigned long, hasMaximum: bool, maximum: unsigned long)
            : X509NameConstraintsBuilder& throws(CryptoException) {
        subtree: unsigned byte[]! = _subtree(baseDer, minimum, hasMaximum, maximum);
        return _append(excluded, subtree);
    }
    _addIa5(excluded: bool, names: X509GeneralNamesBuilder&) : X509NameConstraintsBuilder& throws(CryptoException) {
        built: X509GeneralNames! = names.build();
        // The one-entry GeneralNames SEQUENCE content is exactly the base GeneralName.
        namesDer: unsigned byte[]! = built.der();
        start: unsigned int = xncContentStart(namesDer, 0u, namesDer.size);
        return _addBase(excluded, xncSlice(namesDer, start, namesDer.size - start), 0uL, false, 0uL);
    }
    _addSubtreeDer(excluded: bool, subtreeDer: const unsigned byte[]) : X509NameConstraintsBuilder& throws(CryptoException) {
        try {
            if (subtreeDer.size == 0u || xncTlvSize(subtreeDer, 0u, subtreeDer.size) != subtreeDer.size) {
                throw CryptoInvalidInputException();
            }
            xncCheckSubtree(subtreeDer, 0u, subtreeDer.size);
        } catch (e: CryptoMalformedInputException&) {
            throw CryptoInvalidInputException();
        }
        return _append(excluded, subtreeDer);
    }
    _addIpMask(excluded: bool, addressAndMask: const unsigned byte[]) : X509NameConstraintsBuilder& throws(CryptoException) {
        if (addressAndMask.size != 8u && addressAndMask.size != 32u) throw CryptoInvalidInputException();
        return _addBase(excluded, xbTlv(0x87, addressAndMask), 0uL, false, 0uL);
    }
public:
    X509NameConstraintsBuilder() : _permittedCount(0u), _excludedCount(0u) {
        _permitted = xbEmpty();
        _excluded = xbEmpty();
    }

    const subtreeCount(excluded: bool) : unsigned int {
        if (excluded) return _excludedCount;
        return _permittedCount;
    }

    /** A complete GeneralSubtree SEQUENCE DER, validated like a parsed one. */
    addPermittedSubtreeDer(subtreeDer: const unsigned byte[]) : X509NameConstraintsBuilder& throws(CryptoException) {
        return _addSubtreeDer(false, subtreeDer);
    }
    addExcludedSubtreeDer(subtreeDer: const unsigned byte[]) : X509NameConstraintsBuilder& throws(CryptoException) {
        return _addSubtreeDer(true, subtreeDer);
    }

    /** A subtree with a base GeneralName given as complete DER (any alternative) and no bounds. */
    addPermitted(baseDer: const unsigned byte[]) : X509NameConstraintsBuilder& throws(CryptoException) {
        return _addBase(false, baseDer, 0uL, false, 0uL);
    }
    addExcluded(baseDer: const unsigned byte[]) : X509NameConstraintsBuilder& throws(CryptoException) {
        return _addBase(true, baseDer, 0uL, false, 0uL);
    }
    /** A subtree with a minimum (omitted when 0) and a maximum bound. */
    addPermittedRange(baseDer: const unsigned byte[], minimum: unsigned long, maximum: unsigned long)
            : X509NameConstraintsBuilder& throws(CryptoException) {
        return _addBase(false, baseDer, minimum, true, maximum);
    }
    addExcludedRange(baseDer: const unsigned byte[], minimum: unsigned long, maximum: unsigned long)
            : X509NameConstraintsBuilder& throws(CryptoException) {
        return _addBase(true, baseDer, minimum, true, maximum);
    }
    /** A subtree with only a minimum bound (no maximum); a minimum of 0 is the default and is omitted. */
    addPermittedFrom(baseDer: const unsigned byte[], minimum: unsigned long) : X509NameConstraintsBuilder& throws(CryptoException) {
        return _addBase(false, baseDer, minimum, false, 0uL);
    }
    addExcludedFrom(baseDer: const unsigned byte[], minimum: unsigned long) : X509NameConstraintsBuilder& throws(CryptoException) {
        return _addBase(true, baseDer, minimum, false, 0uL);
    }

    /** DNS name constraints (text as accepted by X509GeneralNamesBuilder::addDns). */
    addPermittedDns(name: const String&) : X509NameConstraintsBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addDns(name);
        return _addIa5(false, names);
    }
    addExcludedDns(name: const String&) : X509NameConstraintsBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addDns(name);
        return _addIa5(true, names);
    }
    addPermittedEmail(address: const String&) : X509NameConstraintsBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addEmail(address);
        return _addIa5(false, names);
    }
    addExcludedEmail(address: const String&) : X509NameConstraintsBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addEmail(address);
        return _addIa5(true, names);
    }
    addPermittedUri(uri: const String&) : X509NameConstraintsBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addUri(uri);
        return _addIa5(false, names);
    }
    addExcludedUri(uri: const String&) : X509NameConstraintsBuilder& throws(CryptoException) {
        names: X509GeneralNamesBuilder;
        names.addUri(uri);
        return _addIa5(true, names);
    }
    /** IP constraint from 8 (IPv4) or 32 (IPv6) octets: the address followed by its mask. */
    addPermittedIp(addressAndMask: const unsigned byte[]) : X509NameConstraintsBuilder& throws(CryptoException) {
        return _addIpMask(false, addressAndMask);
    }
    addExcludedIp(addressAndMask: const unsigned byte[]) : X509NameConstraintsBuilder& throws(CryptoException) {
        return _addIpMask(true, addressAndMask);
    }

    /** At least one subtree is required. */
    build() : X509NameConstraints! throws(CryptoException) {
        if (_permittedCount == 0u && _excludedCount == 0u) throw CryptoInvalidInputException();
        content: unsigned byte[]! = xbEmpty();
        if (_permittedCount != 0u) content = xbConcat(content, xbTlv(0xA0, _permitted));
        if (_excludedCount != 0u) content = xbConcat(content, xbTlv(0xA1, _excluded));
        return X509NameConstraints::parse(xbSeq(content));
    }
}

/**
 * Reading and installing the extension on certificates through the existing raw extension
 * access and X509CertificateBuilder::addExtension. Nothing here reserves the OID or removes a
 * raw capability: the extension stays available as a raw extension and installing it is
 * exactly an addExtension call (a second installation is refused by the builder's duplicate
 * rule). RFC 5280 requires the extension to be critical in conforming CA certificates, so it
 * is installed critical by default; the three-argument overload sets any criticality. The
 * decoded constraints are never applied to names or chains.
 */
public final class X509NameConstraintsExtensions {
private:
    X509NameConstraintsExtensions() {}
public:
    static nameConstraintsOid() : String { return String("2.5.29.30"); }

    /** True when the certificate carries the extension; a duplicated extension throws CryptoMalformedInputException. */
    static hasNameConstraints(certificate: const X509Certificate&) : bool throws(CryptoException) {
        return certificate.indexOfExtension(nameConstraintsOid()) >= 0;
    }
    /** Decoded extension; CryptoInvalidInputException when absent, CryptoMalformedInputException when invalid. */
    static nameConstraints(certificate: const X509Certificate&) : X509NameConstraints! throws(CryptoException) {
        index: int = certificate.indexOfExtension(nameConstraintsOid());
        if (index < 0) throw CryptoInvalidInputException();
        value: unsigned byte[]! = certificate.extensionValue((unsigned int) index);
        return X509NameConstraints::parse(value);
    }
    static isNameConstraintsCritical(certificate: const X509Certificate&) : bool throws(CryptoException) {
        index: int = certificate.indexOfExtension(nameConstraintsOid());
        if (index < 0) throw CryptoInvalidInputException();
        return certificate.extensionIsCritical((unsigned int) index);
    }

    /** Adds a critical nameConstraints through addExtension. */
    static addNameConstraints(builder: X509CertificateBuilder&, constraints: const X509NameConstraints&)
            : X509CertificateBuilder& throws(CryptoException) {
        return builder.addExtension(nameConstraintsOid(), true, constraints.der());
    }
    static addNameConstraints(builder: X509CertificateBuilder&, constraints: const X509NameConstraints&, critical: bool)
            : X509CertificateBuilder& throws(CryptoException) {
        return builder.addExtension(nameConstraintsOid(), critical, constraints.der());
    }
}
