/*
 * K Language standard library -- X.509 certificate construction
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

@ffi::Extern("C") private __k_x509_build(op: int, data: const unsigned byte*, length: unsigned long,
    data2: const unsigned byte*, length2: unsigned long, n: long, num: long*,
    status: int*) : NativeSerBuffer*;

// Operation numbers of x509_ffi.c (KX_B_*).
// 0 TLV (n = tag), 1 INTEGER from an unsigned magnitude, 2 INTEGER from n, 3 OID TLV,
// 4 OID content, 5 time (n = epoch seconds), 6 BIT STRING (n = unused bits), 7 SET OF sort,
// 8 string (n = tag), 9 SPKI key bits, 10 SHA-1 of the SPKI key bits, 11 IP text to octets,
// 12 extension list contains OID.

private xbCall(op: int, data: const unsigned byte[], data2: const unsigned byte[], n: long,
        num: long*) : unsigned byte[]! throws(CryptoException) {
    status: int = 0;
    buffer: NativeSerBuffer* = __k_x509_build(op, pwkdfData(data), (unsigned long) data.size,
        pwkdfData(data2), (unsigned long) data2.size, n, num, &status);
    serCheck(status);
    return x509Bytes(buffer);
}

private xbEmpty() : unsigned byte[]! { return new unsigned byte[0u]; }

private xbConcat(a: const unsigned byte[], b: const unsigned byte[]) : unsigned byte[]! {
    result: unsigned byte[]! = new unsigned byte[a.size + b.size];
    i: unsigned int = 0u;
    while (i < a.size) {
        result[i] = a[i];
        ++i;
    }
    j: unsigned int = 0u;
    while (j < b.size) {
        result[a.size + j] = b[j];
        ++j;
    }
    return result;
}

private xbTlv(tag: int, content: const unsigned byte[]) : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    return xbCall(0, content, xbEmpty(), (long) tag, &num);
}

private xbSeq(content: const unsigned byte[]) : unsigned byte[]! throws(CryptoException) {
    return xbTlv(0x30, content);
}

private xbOidTlv(oid: const String&) : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    return xbCall(3, arcUtf8(oid), xbEmpty(), 0L, &num);
}

private xbOidContent(oid: const String&) : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    return xbCall(4, arcUtf8(oid), xbEmpty(), 0L, &num);
}

private xbInt(value: long) : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    return xbCall(2, xbEmpty(), xbEmpty(), value, &num);
}

private xbTime(seconds: long) : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    return xbCall(5, xbEmpty(), xbEmpty(), seconds, &num);
}

private xbBitString(bits: const unsigned byte[], unused: int) : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    return xbCall(6, bits, xbEmpty(), (long) unused, &num);
}

private xbString(tag: int, text: const String&) : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    return xbCall(8, arcUtf8(text), xbEmpty(), (long) tag, &num);
}

private xbBoolTrue() : unsigned byte[]! throws(CryptoException) {
    one: unsigned byte[]! = new unsigned byte[1u];
    one[0u] = 255;
    return xbTlv(1, one);
}

/** DER Extension: extnID, criticality only when true, then the extnValue OCTET STRING. */
private xbExtension(oid: const String&, critical: bool, value: const unsigned byte[])
        : unsigned byte[]! throws(CryptoException) {
    body: unsigned byte[]! = xbOidTlv(oid);
    if (critical) body = xbConcat(body, xbBoolTrue());
    body = xbConcat(body, xbTlv(4, value));
    return xbSeq(body);
}

private xbHasExtension(list: const unsigned byte[], oid: const String&) : bool throws(CryptoException) {
    // The native check reports through num and returns no buffer, so xbCall cannot be used.
    num: long = 0L;
    status: int = 0;
    oidBytes: unsigned byte[]! = arcUtf8(oid);
    buffer: NativeSerBuffer* = __k_x509_build(12, pwkdfData(list), (unsigned long) list.size,
        pwkdfData(oidBytes), (unsigned long) oidBytes.size, 0L, &num, &status);
    if (buffer != null) __k_ser_buf_release(buffer);
    serCheck(status);
    return num != 0L;
}

private xbSignatureAlgorithm(oid: const String&) : unsigned byte[]! throws(CryptoException) {
    return xbSeq(xbOidTlv(oid));
}

private xbDigestOid(digest: const MessageDigestAlgorithm&) : String throws(CryptoException) {
    if (digest == String("SHA-224")) return String("2.16.840.1.101.3.4.2.4");
    if (digest == String("SHA-256")) return String("2.16.840.1.101.3.4.2.1");
    if (digest == String("SHA-384")) return String("2.16.840.1.101.3.4.2.2");
    if (digest == String("SHA-512")) return String("2.16.840.1.101.3.4.2.3");
    throw CryptoUnsupportedException();
}

private xbDigestSize(digest: const MessageDigestAlgorithm&) : long {
    if (digest == String("SHA-224")) return 28L;
    if (digest == String("SHA-256")) return 32L;
    if (digest == String("SHA-384")) return 48L;
    return 64L;
}

private xbEdSignatureAlgorithm(type: AsymmetricKeyType) : unsigned byte[]! throws(CryptoException) {
    if (type == AsymmetricKeyType::Ed25519) return xbSignatureAlgorithm(String("1.3.101.112"));
    if (type == AsymmetricKeyType::Ed448) return xbSignatureAlgorithm(String("1.3.101.113"));
    throw CryptoUnsupportedException();
}

private xbEcdsaSignatureAlgorithm(digest: const MessageDigestAlgorithm&) : unsigned byte[]! throws(CryptoException) {
    if (digest == String("SHA-224")) return xbSignatureAlgorithm(String("1.2.840.10045.4.3.1"));
    if (digest == String("SHA-256")) return xbSignatureAlgorithm(String("1.2.840.10045.4.3.2"));
    if (digest == String("SHA-384")) return xbSignatureAlgorithm(String("1.2.840.10045.4.3.3"));
    if (digest == String("SHA-512")) return xbSignatureAlgorithm(String("1.2.840.10045.4.3.4"));
    throw CryptoUnsupportedException();
}

/** RSASSA-PKCS1-v1_5 with SHA-2: the sha*WithRSAEncryption OID and explicit NULL parameters. */
private xbRsaPkcs1SignatureAlgorithm(digest: const MessageDigestAlgorithm&) : unsigned byte[]! throws(CryptoException) {
    oid: String = String("");
    if (digest == String("SHA-224")) oid = String("1.2.840.113549.1.1.14");
    else if (digest == String("SHA-256")) oid = String("1.2.840.113549.1.1.11");
    else if (digest == String("SHA-384")) oid = String("1.2.840.113549.1.1.12");
    else if (digest == String("SHA-512")) oid = String("1.2.840.113549.1.1.13");
    else throw CryptoUnsupportedException();
    return xbSeq(xbConcat(xbOidTlv(oid), xbTlv(5, xbEmpty())));
}

/** RSASSA-PSS parameters with explicit hash, MGF1 hash and salt length (the digest size). */
private xbRsaPssSignatureAlgorithm(digest: const MessageDigestAlgorithm&) : unsigned byte[]! throws(CryptoException) {
    hash: unsigned byte[]! = xbSeq(xbOidTlv(xbDigestOid(digest)));
    mgf: unsigned byte[]! = xbSeq(xbConcat(xbOidTlv(String("1.2.840.113549.1.1.8")), hash));
    params: unsigned byte[]! = xbTlv(0xA0, hash);
    params = xbConcat(params, xbTlv(0xA1, mgf));
    params = xbConcat(params, xbTlv(0xA2, xbInt(xbDigestSize(digest))));
    return xbSeq(xbConcat(xbOidTlv(String("1.2.840.113549.1.1.10")), xbSeq(params)));
}

private xbNameTag(oid: const String&) : int {
    if (oid == String("2.5.4.6") || oid == String("2.5.4.5") || oid == String("2.5.4.46")) return 0x13;
    if (oid == String("0.9.2342.19200300.100.1.25")) return 0x16;
    return 0x0C;
}

private xbStringTagAllowed(tag: int) : bool {
    return tag == 0x0C || tag == 0x12 || tag == 0x13 || tag == 0x14 || tag == 0x16 || tag == 0x1A ||
        tag == 0x1C || tag == 0x1E;
}

/**
 * Builds an X.509 Name. Each add starts a new relative distinguished name;
 * addToCurrentRdn extends the last one into a multi-valued RDN, which is emitted as a
 * DER SET OF (sorted by encoding). Text values use UTF8String, except countryName,
 * serialNumber and dnQualifier (PrintableString) and domainComponent (IA5String); a
 * value that its string type cannot represent throws CryptoInvalidInputException.
 * Empty values are refused.
 */
public final class X509NameBuilder {
private:
    _done: unsigned byte[]!;
    _current: unsigned byte[]!;

    X509NameBuilder(other: const X509NameBuilder&) -> delete;
    operator =(other: const X509NameBuilder&) -> delete;

    _flush() throws(CryptoException) {
        if (_current.size == 0u) return;
        num: long = 0L;
        rdn: unsigned byte[]! = xbCall(7, _current, xbEmpty(), 0L, &num);
        _done = xbConcat(_done, rdn);
        _current = xbEmpty();
    }

    _attribute(oid: const String&, value: const unsigned byte[], newRdn: bool) : X509NameBuilder& throws(CryptoException) {
        attribute: unsigned byte[]! = xbSeq(xbConcat(xbOidTlv(oid), value));
        if (newRdn) _flush();
        else if (_current.size == 0u) throw CryptoInvalidInputException();
        _current = xbConcat(_current, attribute);
        return this;
    }

    _text(oid: const String&, value: const String&, newRdn: bool) : X509NameBuilder& throws(CryptoException) {
        text: unsigned byte[]! = arcUtf8(value);
        if (oid == String("2.5.4.6") && text.size != 2u) throw CryptoInvalidInputException();
        return _attribute(oid, xbString(xbNameTag(oid), value), newRdn);
    }

    _raw(oid: const String&, tag: int, content: const unsigned byte[], newRdn: bool) : X509NameBuilder& throws(CryptoException) {
        if (!xbStringTagAllowed(tag) || content.size == 0u) throw CryptoInvalidInputException();
        return _attribute(oid, xbTlv(tag, content), newRdn);
    }
public:
    X509NameBuilder() {
        _done = xbEmpty();
        _current = xbEmpty();
    }

    /** Starts a new RDN with a text attribute of the given dotted attribute type. */
    add(oid: const String&, value: const String&) : X509NameBuilder& throws(CryptoException) {
        return _text(oid, value, true);
    }
    /** Adds a text attribute to the last RDN, making it multi-valued. */
    addToCurrentRdn(oid: const String&, value: const String&) : X509NameBuilder& throws(CryptoException) {
        return _text(oid, value, false);
    }
    /**
     * Starts a new RDN with an explicit string type and its raw content octets. The tag is one
     * of UTF8String (12), NumericString (18), PrintableString (19), TeletexString (20),
     * IA5String (22), VisibleString (26), UniversalString (28) or BMPString (30); the content
     * is not transcoded or validated beyond being non-empty.
     */
    addRaw(oid: const String&, tag: int, content: const unsigned byte[]) : X509NameBuilder& throws(CryptoException) {
        return _raw(oid, tag, content, true);
    }
    addRawToCurrentRdn(oid: const String&, tag: int, content: const unsigned byte[]) : X509NameBuilder& throws(CryptoException) {
        return _raw(oid, tag, content, false);
    }

    country(value: const String&) : X509NameBuilder& throws(CryptoException) { return add(String("2.5.4.6"), value); }
    organization(value: const String&) : X509NameBuilder& throws(CryptoException) { return add(String("2.5.4.10"), value); }
    organizationalUnit(value: const String&) : X509NameBuilder& throws(CryptoException) { return add(String("2.5.4.11"), value); }
    commonName(value: const String&) : X509NameBuilder& throws(CryptoException) { return add(String("2.5.4.3"), value); }

    /** The Name built so far; the builder stays usable. An empty builder gives the empty Name. */
    build() : X509Name! throws(CryptoException) {
        _flush();
        return X509Name::parse(xbSeq(_done));
    }
}

/** Builds a GeneralNames value for subjectAltName or issuerAltName; at least one entry is required. */
public final class X509GeneralNamesBuilder {
private:
    _items: unsigned byte[]!;
    _count: unsigned int;

    X509GeneralNamesBuilder(other: const X509GeneralNamesBuilder&) -> delete;
    operator =(other: const X509GeneralNamesBuilder&) -> delete;

    _push(entry: const unsigned byte[]) : X509GeneralNamesBuilder& throws(CryptoException) {
        if (_count >= 1024u) throw CryptoLimitException();
        _items = xbConcat(_items, entry);
        ++_count;
        return this;
    }

    _ia5(tag: int, text: const String&) : X509GeneralNamesBuilder& throws(CryptoException) {
        validated: unsigned byte[]! = xbString(0x16, text);
        return _push(xbTlv(tag, arcUtf8(text)));
    }
public:
    X509GeneralNamesBuilder() : _count(0u) { _items = xbEmpty(); }

    const size() : unsigned int { return _count; }

    /** dNSName: non-empty ASCII text, not transcoded or normalized. */
    addDns(name: const String&) : X509GeneralNamesBuilder& throws(CryptoException) { return _ia5(0x82, name); }
    addEmail(address: const String&) : X509GeneralNamesBuilder& throws(CryptoException) { return _ia5(0x81, address); }
    addUri(uri: const String&) : X509GeneralNamesBuilder& throws(CryptoException) { return _ia5(0x86, uri); }
    /** iPAddress from dotted IPv4 or colon IPv6 text. */
    addIp(address: const String&) : X509GeneralNamesBuilder& throws(CryptoException) {
        num: long = 0L;
        octets: unsigned byte[]! = xbCall(11, arcUtf8(address), xbEmpty(), 0L, &num);
        return _push(xbTlv(0x87, octets));
    }
    /** iPAddress from 4 or 16 address octets. */
    addIpOctets(octets: const unsigned byte[]) : X509GeneralNamesBuilder& throws(CryptoException) {
        if (octets.size != 4u && octets.size != 16u) throw CryptoInvalidInputException();
        return _push(xbTlv(0x87, octets));
    }
    addRegisteredId(oid: const String&) : X509GeneralNamesBuilder& throws(CryptoException) {
        return _push(xbTlv(0x88, xbOidContent(oid)));
    }
    addDirectoryName(name: const X509Name&) : X509GeneralNamesBuilder& throws(CryptoException) {
        return _push(xbTlv(0xA4, name.der()));
    }
    /** otherName with a type OID and one complete DER value. */
    addOtherName(oid: const String&, valueDer: const unsigned byte[]) : X509GeneralNamesBuilder& throws(CryptoException) {
        return _push(xbTlv(0xA0, xbConcat(xbOidTlv(oid), xbTlv(0xA0, valueDer))));
    }

    build() : X509GeneralNames! throws(CryptoException) {
        if (_count == 0u) throw CryptoInvalidInputException();
        return X509GeneralNames::parse(xbSeq(_items));
    }
}

private xbKeyUsageBits(mask: unsigned int) : unsigned byte[]! throws(CryptoException) {
    highest: int = -1;
    i: int = 0;
    while (i < 9) {
        if (((mask >> (unsigned int) i) & 1u) != 0u) highest = i;
        ++i;
    }
    if (highest < 0) throw CryptoInvalidInputException();
    count: unsigned int = (unsigned int) (highest / 8 + 1);
    octets: unsigned byte[]! = new unsigned byte[count];
    j: int = 0;
    while (j < 9) {
        if (((mask >> (unsigned int) j) & 1u) != 0u) {
            at: unsigned int = (unsigned int) (j / 8);
            octets[at] = (unsigned byte) ((unsigned int) octets[at] | (unsigned int) (128 >> (j % 8)));
        }
        ++j;
    }
    return xbBitString(octets, (int) count * 8 - 1 - highest);
}

private xbReservedExtension(oid: const String&) : bool {
    return oid == String("2.5.29.19") || oid == String("2.5.29.15") || oid == String("2.5.29.37") ||
        oid == String("2.5.29.14") || oid == String("2.5.29.35") || oid == String("2.5.29.17") ||
        oid == String("2.5.29.18");
}

/** Raised when a certificate request approval callback refuses a request. */
public class X509IssuanceDeniedException : public CryptoException {
public:
    X509IssuanceDeniedException() : CryptoException(612) {}
}

/**
 * Public data handed to an X509SerialAllocator for the certificate about to be signed.
 * Names are DER Name encodings; for a self-signed certificate the issuer equals the subject.
 * The request is a snapshot that is valid only during the allocation call.
 */
public final class X509SerialRequest {
private:
    _issuer: unsigned byte[]!;
    _subject: unsigned byte[]!;
    _selfSigned: bool;
    _ca: bool;

    X509SerialRequest(other: const X509SerialRequest&) -> delete;
    operator =(other: const X509SerialRequest&) -> delete;
public:
    X509SerialRequest(issuerDer: const unsigned byte[], subjectDer: const unsigned byte[], selfSigned: bool,
            certificateAuthority: bool) : _selfSigned(selfSigned), _ca(certificateAuthority) {
        _issuer = x509Copy(issuerDer);
        _subject = x509Copy(subjectDer);
    }

    const issuerDer() : unsigned byte[]! { return x509Copy(_issuer); }
    const subjectDer() : unsigned byte[]! { return x509Copy(_subject); }
    const isSelfSigned() : bool { return _selfSigned; }
    const isCertificateAuthority() : bool { return _ca; }
}

/**
 * Synchronous serial number source for one signing operation. It is called on the initiating
 * thread, once, after every builder and issuer policy check succeeded and immediately before
 * the certificate is encoded, so a refused certificate never consumes a serial. The returned
 * value is a big-endian magnitude of 1 to 20 octets, non-zero (leading zero octets are
 * dropped); anything else, including null, is refused with CryptoInvalidInputException.
 * An exception it throws propagates unchanged. The allocator is only borrowed for the call
 * that receives it: it is never stored by the builder or retained by the certificate.
 */
public interface X509SerialAllocator {
    allocate(request: const X509SerialRequest&) : unsigned byte[]! throws(CryptoException);
}

/**
 * Synchronous approval of a certification request, consulted by
 * X509CertificateBuilder::fromRequest only after the request signature, the key and every
 * policy check passed, and before the builder is modified. Returning false refuses the
 * request with X509IssuanceDeniedException; a thrown exception propagates unchanged. The
 * approver is only borrowed for the call and is never stored.
 */
public interface X509CertificateRequestApproval {
    approve(request: const X509CertificateRequest&) : bool throws(CryptoException);
}

// Behavior-preserving defaults used by the callback-free entry points.
private final class X509BuilderSerialAllocator : public X509SerialAllocator {
private:
    _explicit: bool;
    _serial: unsigned byte[]!;
public:
    X509BuilderSerialAllocator(hasSerial: bool, serial: const unsigned byte[]) : _explicit(hasSerial) {
        _serial = x509Copy(serial);
    }
    override allocate(request: const X509SerialRequest&) : unsigned byte[]! throws(CryptoException) {
        if (_explicit) return x509Copy(_serial);
        random: unsigned byte[]! = new unsigned byte[20u];
        try {
            generator: SecureRandom;
            generator.fill(random, 0u, 20u);
        } catch (e: k::random::RandomException&) {
            throw CryptoOperationException();
        }
        random[0u] = (unsigned byte) (((unsigned int) random[0u] & 63u) | 64u);
        return random;
    }
}

private final class X509AlwaysApproved : public X509CertificateRequestApproval {
public:
    X509AlwaysApproved() {}
    override approve(request: const X509CertificateRequest&) : bool throws(CryptoException) { return true; }
}

/**
 * Builds and signs v3 X.509 certificates. A certificate is signed either by its own
 * key (selfSign*) or directly by an issuer certificate and its private key (sign*);
 * signatures are EdDSA (Ed25519, Ed448), ECDSA (SHA-224/256/384/512, DER signature)
 * RSASSA-PSS (SHA-224/256/384/512, MGF1 with the same digest, salt length equal to
 * the digest size, parameters encoded explicitly) or RSASSA-PKCS1-v1_5 (SHA-224/256/384/512
 * only; SHA-1 and other digests throw CryptoUnsupportedException). The result is loaded back through
 * X509Certificate::load before it is returned.
 *
 * Safe defaults and checks:
 *  - a serial number is 158 random bits (20 octets, positive, never zero) unless set;
 *    explicit serials are 1 to 20 octets of non-zero magnitude;
 *  - a subjectKeyIdentifier (SHA-1 of the key bits) is included unless disabled; signed
 *    certificates carry an authorityKeyIdentifier (key id only); self-signed ones do not;
 *  - a CA certificate has a critical basicConstraints; keyUsage is critical, must contain
 *    keyCertSign exactly for CA certificates, and must not be empty;
 *  - an empty subject requires a critical subjectAltName;
 *  - the signing key must match the self-signed key, or the issuer certificate key; the
 *    issuer must have basicConstraints cA, keyCertSign when it has keyUsage, and may not
 *    forbid CA subjects through pathLenConstraint 0;
 *  - extensions are never duplicated; raw extensions cannot reuse a typed OID.
 *
 * This builds and signs only. It does not validate a chain, compare validity periods
 * with an issuer or a clock, or enforce name constraints or policies.
 */
public final class X509CertificateBuilder {
private:
    _serial: unsigned byte[]!;
    _subject: unsigned byte[]!;
    _subjectEmpty: bool;
    _hasValidity: bool;
    _notBefore: long;   // whole POSIX seconds, validated by validity()
    _notAfter: long;
    _spki: unsigned byte[]!;
    _hasBasicConstraints: bool;
    _ca: bool;
    _pathLength: long;
    _keyUsage: unsigned int;
    _eku: unsigned byte[]!;
    _ekuCount: unsigned int;
    _ski: bool;
    _san: unsigned byte[]!;
    _sanCritical: bool;
    _ian: unsigned byte[]!;
    _ianCritical: bool;
    _extras: unsigned byte[]!;

    X509CertificateBuilder(other: const X509CertificateBuilder&) -> delete;
    operator =(other: const X509CertificateBuilder&) -> delete;

    _serialDer(allocator: X509SerialAllocator&, issuerName: const unsigned byte[], selfSigned: bool)
            : unsigned byte[]! throws(CryptoException) {
        num: long = 0L;
        request: X509SerialRequest! = new X509SerialRequest(issuerName, _subject, selfSigned, _ca);
        value: unsigned byte[]! = null;
        try {
            value = allocator.allocate(request);
        } finally {
            delete request;
        }
        if (value == null) throw CryptoInvalidInputException();
        skip: unsigned int = 0u;
        while (skip < value.size && value[skip] == 0) ++skip;
        size: unsigned int = value.size - skip;
        if (size == 0u || size > 20u || (size == 20u && value[skip] >= 128)) throw CryptoInvalidInputException();
        return xbCall(1, value, xbEmpty(), 0L, &num);
    }

    _extensions(authorityKeyId: const unsigned byte[], hasAuthorityKeyId: bool, subjectSpki: const unsigned byte[])
            : unsigned byte[]! throws(CryptoException) {
        list: unsigned byte[]! = xbEmpty();
        num: long = 0L;
        if (_hasBasicConstraints) {
            value: unsigned byte[]! = xbEmpty();
            if (_ca) {
                value = xbBoolTrue();
                if (_pathLength >= 0L) value = xbConcat(value, xbInt(_pathLength));
            }
            list = xbConcat(list, xbExtension(String("2.5.29.19"), _ca, xbSeq(value)));
        }
        if (_keyUsage != 0u) {
            list = xbConcat(list, xbExtension(String("2.5.29.15"), true, xbKeyUsageBits(_keyUsage)));
        }
        if (_ekuCount != 0u) {
            list = xbConcat(list, xbExtension(String("2.5.29.37"), false, xbSeq(_eku)));
        }
        if (_ski) {
            keyId: unsigned byte[]! = xbCall(10, subjectSpki, xbEmpty(), 0L, &num);
            list = xbConcat(list, xbExtension(String("2.5.29.14"), false, xbTlv(4, keyId)));
        }
        if (hasAuthorityKeyId) {
            list = xbConcat(list, xbExtension(String("2.5.29.35"), false, xbSeq(xbTlv(0x80, authorityKeyId))));
        }
        if (_san != null) list = xbConcat(list, xbExtension(String("2.5.29.17"), _sanCritical, _san));
        if (_ian != null) list = xbConcat(list, xbExtension(String("2.5.29.18"), _ianCritical, _ian));
        return xbConcat(list, _extras);
    }

    _checkPolicy() throws(CryptoException) {
        if (_subject == null || !_hasValidity) throw CryptoInvalidInputException();
        if (_subjectEmpty && !(_san != null && _sanCritical)) throw CryptoInvalidInputException();
        if (_keyUsage != 0u) {
            certSign: bool = ((_keyUsage >> 5u) & 1u) != 0u;
            if (certSign != _ca) throw CryptoInvalidInputException();
        }
    }

    _tbs(issuerName: const unsigned byte[], subjectSpki: const unsigned byte[], signatureAlgorithm: const unsigned byte[],
            authorityKeyId: const unsigned byte[], hasAuthorityKeyId: bool, allocator: X509SerialAllocator&,
            selfSigned: bool) : unsigned byte[]! throws(CryptoException) {
        _checkPolicy();
        tbs: unsigned byte[]! = xbTlv(0xA0, xbInt(2L));
        tbs = xbConcat(tbs, _serialDer(allocator, issuerName, selfSigned));
        tbs = xbConcat(tbs, signatureAlgorithm);
        tbs = xbConcat(tbs, issuerName);
        tbs = xbConcat(tbs, xbSeq(xbConcat(xbTime(_notBefore), xbTime(_notAfter))));
        tbs = xbConcat(tbs, _subject);
        tbs = xbConcat(tbs, subjectSpki);
        extensions: unsigned byte[]! = _extensions(authorityKeyId, hasAuthorityKeyId, subjectSpki);
        if (extensions.size != 0u) tbs = xbConcat(tbs, xbTlv(0xA3, xbSeq(extensions)));
        return xbSeq(tbs);
    }

    // The subject key of a self-signed certificate is the signing key; an explicit one must match it.
    _selfSubjectSpki(keySpki: const unsigned byte[]) : unsigned byte[]! throws(CryptoException) {
        if (_spki == null) return x509Copy(keySpki);
        if (!x509Same(_spki, keySpki)) throw CryptoKeyMismatchException();
        return x509Copy(_spki);
    }

    _defaultAllocator() : X509SerialAllocator! {
        if (_serial != null) return new X509BuilderSerialAllocator(true, _serial);
        return new X509BuilderSerialAllocator(false, xbEmpty());
    }

    _selfTbsWith(keySpki: const unsigned byte[], signatureAlgorithm: const unsigned byte[],
            allocator: X509SerialAllocator&) : unsigned byte[]! throws(CryptoException) {
        subjectSpki: unsigned byte[]! = _selfSubjectSpki(keySpki);
        return _tbs(_subject, subjectSpki, signatureAlgorithm, xbEmpty(), false, allocator, true);
    }

    _selfTbs(keySpki: const unsigned byte[], signatureAlgorithm: const unsigned byte[]) : unsigned byte[]! throws(CryptoException) {
        allocator: X509SerialAllocator! = _defaultAllocator();
        try {
            return _selfTbsWith(keySpki, signatureAlgorithm, allocator);
        } finally {
            delete allocator;
        }
    }

    // A caller-supplied allocator replaces the random default, so an explicit serial would be ambiguous.
    _allocatedSelfTbs(keySpki: const unsigned byte[], signatureAlgorithm: const unsigned byte[],
            allocator: X509SerialAllocator&) : unsigned byte[]! throws(CryptoException) {
        if (_serial != null) throw CryptoInvalidInputException();
        return _selfTbsWith(keySpki, signatureAlgorithm, allocator);
    }

    _issuedTbs(issuer: const X509Certificate&, keySpki: const unsigned byte[], signatureAlgorithm: const unsigned byte[])
            : unsigned byte[]! throws(CryptoException) {
        allocator: X509SerialAllocator! = _defaultAllocator();
        try {
            return _issuedTbsWith(issuer, keySpki, signatureAlgorithm, allocator);
        } finally {
            delete allocator;
        }
    }

    _allocatedIssuedTbs(issuer: const X509Certificate&, keySpki: const unsigned byte[],
            signatureAlgorithm: const unsigned byte[], allocator: X509SerialAllocator&)
            : unsigned byte[]! throws(CryptoException) {
        if (_serial != null) throw CryptoInvalidInputException();
        return _issuedTbsWith(issuer, keySpki, signatureAlgorithm, allocator);
    }

    _issuedTbsWith(issuer: const X509Certificate&, keySpki: const unsigned byte[], signatureAlgorithm: const unsigned byte[],
            allocator: X509SerialAllocator&) : unsigned byte[]! throws(CryptoException) {
        if (_spki == null) throw CryptoInvalidInputException();
        issuerSpki: unsigned byte[]! = issuer.subjectPublicKeyInfoDer();
        if (!x509Same(issuerSpki, keySpki)) throw CryptoKeyMismatchException();
        if (!issuer.hasBasicConstraints()) throw CryptoInvalidInputException();
        constraints: X509BasicConstraints = issuer.basicConstraints();
        if (!constraints.isCa()) throw CryptoInvalidInputException();
        if (_ca && constraints.hasPathLength()) {
            // A self-issued certificate does not consume the issuer's path length budget.
            selfIssued: bool = x509NameDerCompare(_subject, issuer.subjectDer(), CryptoLoadPolicy::defaults()) == X509NameMatch::Match;
            allowed: long = (long) constraints.pathLength();
            if (!selfIssued) {
                if (allowed == 0L) throw CryptoInvalidInputException();
                allowed = allowed - 1L;
            }
            if (_pathLength < 0L || _pathLength > allowed) throw CryptoInvalidInputException();
        }
        if (issuer.hasKeyUsage() && !issuer.keyUsage().has(X509KeyUsageBit::KeyCertSign)) {
            throw CryptoInvalidInputException();
        }
        num: long = 0L;
        keyId: unsigned byte[]! = null;
        if (issuer.hasSubjectKeyIdentifier()) keyId = issuer.subjectKeyIdentifier();
        else keyId = xbCall(10, issuerSpki, xbEmpty(), 0L, &num);
        return _tbs(issuer.subjectDer(), _spki, signatureAlgorithm, keyId, true, allocator, false);
    }

    static _finish(tbs: const unsigned byte[], signatureAlgorithm: const unsigned byte[],
            signature: const unsigned byte[]) : X509Certificate! throws(CryptoException) {
        body: unsigned byte[]! = xbConcat(tbs, signatureAlgorithm);
        body = xbConcat(body, xbBitString(signature, 0));
        return X509Certificate::load(xbSeq(body), CryptoEncoding::Der, CryptoLoadPolicy::defaults());
    }

    _addExtensionRaw(oid: const String&, critical: bool, value: const unsigned byte[]) throws(CryptoException) {
        if (xbReservedExtension(oid) || xbHasExtension(_extras, oid)) throw CryptoInvalidInputException();
        _extras = xbConcat(_extras, xbExtension(oid, critical, value));
    }
public:
    X509CertificateBuilder()
        : _subjectEmpty(false), _hasValidity(false), _notBefore(0L), _notAfter(0L), _hasBasicConstraints(false),
          _ca(false), _pathLength(-1L), _keyUsage(0u), _ekuCount(0u), _ski(true), _sanCritical(false),
          _ianCritical(false) {
        _eku = xbEmpty();
        _extras = xbEmpty();
    }

    /** Explicit serial: 1 to 20 octets of big-endian magnitude, non-zero (leading zero octets are dropped). */
    serial(magnitude: const unsigned byte[]) : X509CertificateBuilder& {
        _serial = x509Copy(magnitude);
        return this;
    }
    /** Selects the default random serial again. */
    randomSerial() : X509CertificateBuilder& {
        _serial = null;
        return this;
    }

    subject(name: const X509Name&) : X509CertificateBuilder& throws(CryptoException) {
        _subject = name.der();
        _subjectEmpty = name.rdnCount() == 0u;
        return this;
    }

    /**
     * Validity period; notBefore must not be after notAfter. DER certificate times have a
     * whole-second precision, so an instant with a fraction of a second, or an inserted leap
     * second, is refused with CryptoInvalidInputException instead of being truncated or folded.
     */
    validity(notBefore: const k::time::Instant&, notAfter: const k::time::Instant&)
            : X509CertificateBuilder& throws(CryptoException) {
        first: long = x509InstantToPosix(notBefore);
        last: long = x509InstantToPosix(notAfter);
        if (notAfter < notBefore) throw CryptoInvalidInputException();
        _notBefore = first;
        _notAfter = last;
        _hasValidity = true;
        return this;
    }

    /** The certified public key; required for sign*, defaulting to the signing key for selfSign*. */
    subjectPublicKey(key: const OwnedPublicKey&) : X509CertificateBuilder& throws(CryptoException) {
        _spki = AsymmetricKeySerialization::exportPublic(key, PublicKeyExportOptions::der());
        return this;
    }

    /** CA certificate without a path length constraint (critical basicConstraints). */
    certificateAuthority() : X509CertificateBuilder& {
        _hasBasicConstraints = true;
        _ca = true;
        _pathLength = -1L;
        return this;
    }
    certificateAuthority(pathLength: unsigned int) : X509CertificateBuilder& {
        _hasBasicConstraints = true;
        _ca = true;
        _pathLength = (long) pathLength;
        return this;
    }
    /** Non-CA basicConstraints (cA false, not critical). */
    endEntity() : X509CertificateBuilder& {
        _hasBasicConstraints = true;
        _ca = false;
        _pathLength = -1L;
        return this;
    }

    /** Critical keyUsage; at least one bit. keyCertSign is required for CA certificates and refused otherwise. */
    keyUsage(usage: X509KeyUsage) : X509CertificateBuilder& throws(CryptoException) {
        if (usage.mask() == 0u || usage.mask() >= 512u) throw CryptoInvalidInputException();
        _keyUsage = usage.mask();
        return this;
    }

    /** Appends a purpose OID to extendedKeyUsage (not critical). */
    addExtendedKeyUsage(oid: const String&) : X509CertificateBuilder& throws(CryptoException) {
        if (_ekuCount >= 64u) throw CryptoLimitException();
        _eku = xbConcat(_eku, xbOidTlv(oid));
        ++_ekuCount;
        return this;
    }

    /** Includes (default) or omits the subjectKeyIdentifier. */
    subjectKeyIdentifier(include: bool) : X509CertificateBuilder& {
        _ski = include;
        return this;
    }

    /** subjectAltName; it must be critical when the subject is empty. */
    subjectAltNames(names: const X509GeneralNames&, critical: bool) : X509CertificateBuilder& throws(CryptoException) {
        _san = names.der();
        _sanCritical = critical;
        return this;
    }
    issuerAltNames(names: const X509GeneralNames&, critical: bool) : X509CertificateBuilder& throws(CryptoException) {
        _ian = names.der();
        _ianCritical = critical;
        return this;
    }

    /**
     * Adds an opaque extension; value is the extnValue content (normally a DER value). The
     * OID must not be one of the typed extensions of this builder or already be present.
     */
    addExtension(oid: const String&, critical: bool, value: const unsigned byte[]) : X509CertificateBuilder& throws(CryptoException) {
        _addExtensionRaw(oid, critical, value);
        return this;
    }

    /**
     * Takes the subject key from a certification request, after verifying its signature
     * (CryptoAuthenticationException otherwise) and loading the key (unsupported or
     * out-of-limits keys throw). The key is certified only through sign*; selfSign* then
     * fails unless the request key is the signing key.
     *
     * Nothing else is taken unless the policy authorises it: the subject (copySubject),
     * subjectAltName kinds, CA status (with a path length cap), keyUsage bits, extendedKeyUsage
     * purposes and allow-listed opaque extensions. A requested subjectKeyIdentifier,
     * authorityKeyIdentifier or issuerAltName, an unlisted extension, or anything outside the
     * policy throws CryptoInvalidInputException and leaves this builder unchanged. Other
     * request attributes are ignored. Requested extension criticality is kept; the usual
     * builder checks (CA keyUsage, empty subject, issuer) still apply when signing.
     */
    fromRequest(request: const X509CertificateRequest&, policy: const X509CertificateRequestPolicy&)
            : X509CertificateBuilder& throws(CryptoException) {
        approval: X509CertificateRequestApproval! = new X509AlwaysApproved();
        try {
            return fromRequest(request, policy, approval);
        } finally {
            delete approval;
        }
    }

    /**
     * Same as fromRequest(request, policy), with a final synchronous approval step. The approval
     * is invoked once, on this thread, only after the request signature, key and every policy
     * check passed, and before this builder is modified. A false answer throws
     * X509IssuanceDeniedException; an exception thrown by the callback propagates. In both cases,
     * as for every refusal, this builder is left unchanged. The approval is not retained.
     */
    fromRequest(request: const X509CertificateRequest&, policy: const X509CertificateRequestPolicy&,
            approval: X509CertificateRequestApproval&) : X509CertificateBuilder& throws(CryptoException) {
        if (!request.verifySignature()) throw CryptoAuthenticationException();
        key: PublicKey! = request.publicKey();
        delete key;
        spki: unsigned byte[]! = request.subjectPublicKeyInfoDer();

        subjectDer: unsigned byte[]! = null;
        subjectIsEmpty: bool = false;
        if (policy.copiesSubject()) {
            name: X509Name! = request.subject();
            subjectDer = name.der();
            subjectIsEmpty = name.rdnCount() == 0u;
        }

        hasBc: bool = false;
        ca: bool = false;
        pathLength: long = -1L;
        keyUsage: unsigned int = 0u;
        eku: unsigned byte[]! = xbEmpty();
        ekuCount: unsigned int = 0u;
        san: unsigned byte[]! = null;
        sanCritical: bool = false;
        extras: unsigned byte[]! = xbEmpty();

        count: unsigned int = request.requestedExtensionCount();
        i: unsigned int = 0u;
        while (i < count) {
            oid: String = request.requestedExtensionOid(i);
            critical: bool = request.requestedExtensionIsCritical(i);
            if (oid == String("2.5.29.19")) {
                constraints: X509BasicConstraints = request.requestedBasicConstraints();
                hasBc = true;
                if (constraints.isCa()) {
                    if (!policy.allowsCertificateAuthority()) throw CryptoInvalidInputException();
                    ca = true;
                    if (policy.hasMaximumPathLength()) {
                        if (constraints.hasPathLength()) {
                            if (constraints.pathLength() > policy.maximumPathLength()) throw CryptoInvalidInputException();
                            pathLength = (long) constraints.pathLength();
                        } else {
                            pathLength = (long) policy.maximumPathLength();
                        }
                    } else if (constraints.hasPathLength()) {
                        pathLength = (long) constraints.pathLength();
                    }
                }
            } else if (oid == String("2.5.29.15")) {
                requested: unsigned int = request.requestedKeyUsage().mask();
                if ((requested & policy.allowedKeyUsage().mask()) != requested) throw CryptoInvalidInputException();
                keyUsage = requested;
            } else if (oid == String("2.5.29.37")) {
                purposes: unsigned int = request.requestedExtendedKeyUsageCount();
                j: unsigned int = 0u;
                while (j < purposes) {
                    purpose: String = request.requestedExtendedKeyUsageOid(j);
                    if (!policy.allowsExtendedKeyUsage(purpose)) throw CryptoInvalidInputException();
                    if (ekuCount >= 64u) throw CryptoLimitException();
                    eku = xbConcat(eku, xbOidTlv(purpose));
                    ++ekuCount;
                    ++j;
                }
            } else if (oid == String("2.5.29.17")) {
                names: X509GeneralNames! = request.requestedSubjectAltNames();
                k: unsigned int = 0u;
                while (k < names.size()) {
                    if (!policy.allowsSubjectAltName(names.type(k))) throw CryptoInvalidInputException();
                    ++k;
                }
                san = names.der();
                sanCritical = critical;
            } else if (xbReservedExtension(oid) || !policy.allowsExtension(oid)) {
                throw CryptoInvalidInputException();
            } else {
                if (xbHasExtension(_extras, oid) || xbHasExtension(extras, oid)) throw CryptoInvalidInputException();
                extras = xbConcat(extras, xbExtension(oid, critical, request.requestedExtensionValue(i)));
            }
            ++i;
        }

        if (!approval.approve(request)) throw X509IssuanceDeniedException();

        _spki = spki;
        if (subjectDer != null) {
            _subject = subjectDer;
            _subjectEmpty = subjectIsEmpty;
        }
        if (hasBc) {
            _hasBasicConstraints = true;
            _ca = ca;
            _pathLength = pathLength;
        }
        if (keyUsage != 0u) _keyUsage = keyUsage;
        if (ekuCount != 0u) {
            _eku = xbConcat(_eku, eku);
            _ekuCount = _ekuCount + ekuCount;
        }
        if (san != null) {
            _san = san;
            _sanCritical = sanCritical;
        }
        _extras = xbConcat(_extras, extras);
        return this;
    }

    // ---- Signing ----

    selfSignEdDsa(key: const EdPrivateKey&) : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEdSignatureAlgorithm(key.keyType());
        tbs: unsigned byte[]! = _selfTbs(keySpki, algorithm);
        return _finish(tbs, algorithm, EdDsa::sign(key, tbs));
    }
    selfSignEcdsa(key: const EcPrivateKey&, digest: const MessageDigestAlgorithm&) : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEcdsaSignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _selfTbs(keySpki, algorithm);
        return _finish(tbs, algorithm, Ecdsa::sign(key, digest, tbs));
    }
    selfSignRsaPss(key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&) : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPssSignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _selfTbs(keySpki, algorithm);
        return _finish(tbs, algorithm, RsaPss::sign(key, digest, tbs));
    }

    selfSignRsaPkcs1(key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&) : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPkcs1SignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _selfTbs(keySpki, algorithm);
        return _finish(tbs, algorithm, RsaPkcs1::sign(key, digest, tbs));
    }

    signEdDsa(issuer: const X509Certificate&, key: const EdPrivateKey&) : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEdSignatureAlgorithm(key.keyType());
        tbs: unsigned byte[]! = _issuedTbs(issuer, keySpki, algorithm);
        return _finish(tbs, algorithm, EdDsa::sign(key, tbs));
    }
    signEcdsa(issuer: const X509Certificate&, key: const EcPrivateKey&, digest: const MessageDigestAlgorithm&)
            : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEcdsaSignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _issuedTbs(issuer, keySpki, algorithm);
        return _finish(tbs, algorithm, Ecdsa::sign(key, digest, tbs));
    }
    signRsaPss(issuer: const X509Certificate&, key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&)
            : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPssSignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _issuedTbs(issuer, keySpki, algorithm);
        return _finish(tbs, algorithm, RsaPss::sign(key, digest, tbs));
    }

    signRsaPkcs1(issuer: const X509Certificate&, key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&)
            : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPkcs1SignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _issuedTbs(issuer, keySpki, algorithm);
        return _finish(tbs, algorithm, RsaPkcs1::sign(key, digest, tbs));
    }

    // ---- Signing with a caller-supplied serial allocator ----
    // The allocator replaces the default random serial and is consulted only after all checks pass
    // (see X509SerialAllocator). Combining it with an explicit serial() is CryptoInvalidInputException.
    // The builder is never modified by signing, so a refusal or a thrown error leaves it unchanged.

    selfSignEdDsa(key: const EdPrivateKey&, allocator: X509SerialAllocator&)
            : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEdSignatureAlgorithm(key.keyType());
        tbs: unsigned byte[]! = _allocatedSelfTbs(keySpki, algorithm, allocator);
        return _finish(tbs, algorithm, EdDsa::sign(key, tbs));
    }
    selfSignEcdsa(key: const EcPrivateKey&, digest: const MessageDigestAlgorithm&, allocator: X509SerialAllocator&)
            : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEcdsaSignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _allocatedSelfTbs(keySpki, algorithm, allocator);
        return _finish(tbs, algorithm, Ecdsa::sign(key, digest, tbs));
    }
    selfSignRsaPss(key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&, allocator: X509SerialAllocator&)
            : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPssSignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _allocatedSelfTbs(keySpki, algorithm, allocator);
        return _finish(tbs, algorithm, RsaPss::sign(key, digest, tbs));
    }
    selfSignRsaPkcs1(key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&, allocator: X509SerialAllocator&)
            : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPkcs1SignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _allocatedSelfTbs(keySpki, algorithm, allocator);
        return _finish(tbs, algorithm, RsaPkcs1::sign(key, digest, tbs));
    }
    signRsaPkcs1(issuer: const X509Certificate&, key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&,
            allocator: X509SerialAllocator&) : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPkcs1SignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _allocatedIssuedTbs(issuer, keySpki, algorithm, allocator);
        return _finish(tbs, algorithm, RsaPkcs1::sign(key, digest, tbs));
    }
    signEdDsa(issuer: const X509Certificate&, key: const EdPrivateKey&, allocator: X509SerialAllocator&)
            : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEdSignatureAlgorithm(key.keyType());
        tbs: unsigned byte[]! = _allocatedIssuedTbs(issuer, keySpki, algorithm, allocator);
        return _finish(tbs, algorithm, EdDsa::sign(key, tbs));
    }
    signEcdsa(issuer: const X509Certificate&, key: const EcPrivateKey&, digest: const MessageDigestAlgorithm&, allocator: X509SerialAllocator&)
            : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEcdsaSignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _allocatedIssuedTbs(issuer, keySpki, algorithm, allocator);
        return _finish(tbs, algorithm, Ecdsa::sign(key, digest, tbs));
    }
    signRsaPss(issuer: const X509Certificate&, key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&, allocator: X509SerialAllocator&)
            : X509Certificate! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPssSignatureAlgorithm(digest);
        tbs: unsigned byte[]! = _allocatedIssuedTbs(issuer, keySpki, algorithm, allocator);
        return _finish(tbs, algorithm, RsaPss::sign(key, digest, tbs));
    }
}
