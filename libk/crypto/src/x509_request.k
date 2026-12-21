/*
 * K Language standard library -- PKCS#10 certification requests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

@ffi::Extern("C") private __k_x509_csr(op: int, data: const unsigned byte*, length: unsigned long,
    encoding: int, limits: const unsigned long*, a: unsigned long, num: long*,
    status: int*) : NativeSerBuffer*;

// Operation numbers of x509_ffi.c (KX_R_*).
// 0 load (returns the DER), 1 CertificationRequestInfo DER, 2 signature algorithm DER,
// 3 signature, 4 subject, 5 SPKI, 6 attribute count, 7 attribute OID, 8 attribute values
// (SET content), 9 PEM, 10 verify (num = 1 when the signature is valid), 11 requested
// extension count, 12 OID, 13 critical, 14 value, 15 DER, 16 signature algorithm OID.

private xrBuffer(op: int, data: const unsigned byte[], encoding: int, policy: CryptoLoadPolicy,
        a: unsigned long, num: long*) : NativeSerBuffer* throws(CryptoException) {
    limits: unsigned long[]! = policy.toArray();
    try {
        status: int = 0;
        buffer: NativeSerBuffer* = __k_x509_csr(op, pwkdfData(data), (unsigned long) data.size, encoding,
            &limits[0u], a, num, &status);
        serCheck(status);
        return buffer;
    } finally {
        delete limits;
    }
}

private xrNumber(op: int, data: const unsigned byte[], policy: CryptoLoadPolicy, a: unsigned long)
        : long throws(CryptoException) {
    num: long = 0L;
    buffer: NativeSerBuffer* = xrBuffer(op, data, 0, policy, a, &num);
    if (buffer != null) __k_ser_buf_release(buffer);
    return num;
}

private xrBytes(op: int, data: const unsigned byte[], policy: CryptoLoadPolicy, a: unsigned long)
        : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    return x509Bytes(xrBuffer(op, data, 0, policy, a, &num));
}

private xrString(op: int, data: const unsigned byte[], policy: CryptoLoadPolicy, a: unsigned long)
        : String throws(CryptoException) {
    num: long = 0L;
    return x509String(xrBuffer(op, data, 0, policy, a, &num));
}

private xrTypeIndex(type: X509GeneralNameType) : unsigned int {
    if (type == X509GeneralNameType::OtherName) return 0u;
    if (type == X509GeneralNameType::Rfc822Name) return 1u;
    if (type == X509GeneralNameType::DnsName) return 2u;
    if (type == X509GeneralNameType::X400Address) return 3u;
    if (type == X509GeneralNameType::DirectoryName) return 4u;
    if (type == X509GeneralNameType::EdiPartyName) return 5u;
    if (type == X509GeneralNameType::Uri) return 6u;
    if (type == X509GeneralNameType::IpAddress) return 7u;
    return 8u;
}

private xrSameRange(list: const unsigned byte[], at: unsigned int, tlv: const unsigned byte[]) : bool {
    if (at + tlv.size > list.size) return false;
    i: unsigned int = 0u;
    while (i < tlv.size) {
        if (list[at + i] != tlv[i]) return false;
        ++i;
    }
    return true;
}

// List of concatenated short-form OID TLVs; true when it holds exactly this one.
private xrOidListHas(list: const unsigned byte[], tlv: const unsigned byte[]) : bool {
    at: unsigned int = 0u;
    while (at + 2u <= list.size) {
        size: unsigned int = (unsigned int) list[at + 1u] + 2u;
        if (size == tlv.size && xrSameRange(list, at, tlv)) return true;
        at = at + size;
    }
    return false;
}

private xrOidTlvShort(oid: const String&) : unsigned byte[]! throws(CryptoException) {
    tlv: unsigned byte[]! = xbOidTlv(oid);
    if (tlv.size > 129u) throw CryptoInvalidInputException();
    return tlv;
}

/**
 * An immutable, parsed PKCS#10 certification request (RFC 2986). Loading accepts one
 * request as strict DER or as a single PEM "CERTIFICATE REQUEST" (or "NEW CERTIFICATE
 * REQUEST") block; trailing data, non-minimal lengths, malformed names, key info,
 * attributes or extension requests, more than one extensionRequest attribute, and
 * duplicated requested extensions are rejected. The exact DER is retained.
 *
 * verifySignature() checks the request's own signature with the key it carries. That is a
 * proof of possession only: it says nothing about who the requester is or whether any
 * requested name or extension is acceptable. Requested extensions are data, never
 * authority; a CA must authorise them through X509CertificateRequestPolicy.
 */
public final class X509CertificateRequest {
private:
    _der: unsigned byte[]!;
    _policy: CryptoLoadPolicy;

    X509CertificateRequest(der: const unsigned byte[], policy: CryptoLoadPolicy) : _policy(policy) {
        _der = x509Copy(der);
    }
    X509CertificateRequest(other: const X509CertificateRequest&) -> delete;
    operator =(other: const X509CertificateRequest&) -> delete;

    // Index of the single requested extension with this OID, -1 when absent.
    const _findExtension(oid: const String&) : int throws(CryptoException) {
        count: unsigned int = requestedExtensionCount();
        i: unsigned int = 0u;
        while (i < count) {
            if (requestedExtensionOid(i) == oid) return (int) i;
            ++i;
        }
        return -1;
    }

    const _requiredValue(oid: const String&) : unsigned byte[]! throws(CryptoException) {
        index: int = _findExtension(oid);
        if (index < 0) throw CryptoInvalidInputException();
        return requestedExtensionValue((unsigned int) index);
    }
public:
    ~X509CertificateRequest() {
        if (_der != null) {
            delete _der;
            _der = null;
        }
    }

    /** Loads one request, detecting DER or PEM, with the default limits. */
    static load(data: const unsigned byte[]) : X509CertificateRequest! throws(CryptoException) {
        return load(data, CryptoEncoding::Auto, CryptoLoadPolicy::defaults());
    }

    /**
     * Loads one request. The encoding is Auto, Der or Pem; any other value throws
     * CryptoInvalidInputException. Structural errors throw CryptoMalformedInputException,
     * exceeded limits CryptoLimitException, a PEM block with another label
     * CryptoUnsupportedException. The signature is not checked here.
     */
    static load(data: const unsigned byte[], encoding: CryptoEncoding, policy: CryptoLoadPolicy)
            : X509CertificateRequest! throws(CryptoException) {
        id: int = 0;
        if (encoding == CryptoEncoding::Der) id = 1;
        else if (encoding == CryptoEncoding::Pem) id = 2;
        else if (encoding != CryptoEncoding::Auto) throw CryptoInvalidInputException();
        num: long = 0L;
        der: unsigned byte[]! = x509Bytes(xrBuffer(0, data, id, policy, 0uL, &num));
        return new X509CertificateRequest(der, policy);
    }

    /** The exact DER encoding. */
    const der() : unsigned byte[]! { return x509Copy(_der); }
    /** PEM text ("CERTIFICATE REQUEST" label, 64-column lines) of the exact DER. */
    const pem() : unsigned byte[]! throws(CryptoException) { return xrBytes(9, _der, _policy, 0uL); }
    /** The exact DER of the signed CertificationRequestInfo. */
    const infoDer() : unsigned byte[]! throws(CryptoException) { return xrBytes(1, _der, _policy, 0uL); }
    /** Byte-for-byte DER equality. */
    const sameEncodingAs(other: const X509CertificateRequest&) : bool { return x509Same(_der, other._der); }

    /** Always 1 (the encoded version 0 is the only defined value). */
    const version() : int { return 1; }

    const subjectDer() : unsigned byte[]! throws(CryptoException) { return xrBytes(4, _der, _policy, 0uL); }
    const subject() : X509Name! throws(CryptoException) {
        bytes: unsigned byte[]! = subjectDer();
        try {
            return X509Name::parse(bytes, _policy);
        } finally {
            delete bytes;
        }
    }

    const subjectPublicKeyInfoDer() : unsigned byte[]! throws(CryptoException) { return xrBytes(5, _der, _policy, 0uL); }
    /** The request key as a new independent owner; unsupported key types throw CryptoUnsupportedException. */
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

    const signatureAlgorithmDer() : unsigned byte[]! throws(CryptoException) { return xrBytes(2, _der, _policy, 0uL); }
    const signatureAlgorithmOid() : String throws(CryptoException) { return xrString(16, _der, _policy, 0uL); }
    /** The signature BIT STRING octets (the unused-bits octet is required to be zero and is omitted). */
    const signature() : unsigned byte[]! throws(CryptoException) { return xrBytes(3, _der, _policy, 0uL); }

    /**
     * True when the signature is valid over the CertificationRequestInfo under the key the
     * request carries (and its algorithm suits that key). False for a wrong or tampered
     * signature, including a signature algorithm OpenSSL cannot verify.
     */
    const verifySignature() : bool throws(CryptoException) { return xrNumber(10, _der, _policy, 0uL) != 0L; }

    // ---- Attributes (all kinds, raw) ----

    const attributeCount() : unsigned int throws(CryptoException) { return (unsigned int) xrNumber(6, _der, _policy, 0uL); }
    const attributeOid(index: unsigned int) : String throws(CryptoException) {
        return xrString(7, _der, _policy, (unsigned long) index);
    }
    /** Content of the attribute's SET OF values: the concatenated DER values. */
    const attributeValues(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        return xrBytes(8, _der, _policy, (unsigned long) index);
    }

    // ---- Requested extensions (the extensionRequest attribute) ----

    const requestedExtensionCount() : unsigned int throws(CryptoException) {
        return (unsigned int) xrNumber(11, _der, _policy, 0uL);
    }
    const requestedExtensionOid(index: unsigned int) : String throws(CryptoException) {
        return xrString(12, _der, _policy, (unsigned long) index);
    }
    const requestedExtensionIsCritical(index: unsigned int) : bool throws(CryptoException) {
        return xrNumber(13, _der, _policy, (unsigned long) index) != 0L;
    }
    const requestedExtensionValue(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        return xrBytes(14, _der, _policy, (unsigned long) index);
    }
    const requestedExtensionDer(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        return xrBytes(15, _der, _policy, (unsigned long) index);
    }
    /** Index of the requested extension with this OID, -1 when absent. */
    const indexOfRequestedExtension(oid: const String&) : int throws(CryptoException) {
        return _findExtension(oid);
    }

    const hasRequestedBasicConstraints() : bool throws(CryptoException) { return _findExtension(String("2.5.29.19")) >= 0; }
    const requestedBasicConstraints() : X509BasicConstraints throws(CryptoException) {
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

    const hasRequestedKeyUsage() : bool throws(CryptoException) { return _findExtension(String("2.5.29.15")) >= 0; }
    const requestedKeyUsage() : X509KeyUsage throws(CryptoException) {
        value: unsigned byte[]! = _requiredValue(String("2.5.29.15"));
        try {
            return X509KeyUsage((unsigned int) x509QueryNumber(8, value, _policy, 0uL, 0uL));
        } finally {
            delete value;
        }
    }

    const hasRequestedExtendedKeyUsage() : bool throws(CryptoException) { return _findExtension(String("2.5.29.37")) >= 0; }
    const requestedExtendedKeyUsageCount() : unsigned int throws(CryptoException) {
        value: unsigned byte[]! = _requiredValue(String("2.5.29.37"));
        try {
            return (unsigned int) x509QueryNumber(9, value, _policy, 0uL, 0uL);
        } finally {
            delete value;
        }
    }
    const requestedExtendedKeyUsageOid(index: unsigned int) : String throws(CryptoException) {
        value: unsigned byte[]! = _requiredValue(String("2.5.29.37"));
        try {
            return x509QueryString(10, value, _policy, (unsigned long) index, 0uL);
        } finally {
            delete value;
        }
    }

    const hasRequestedSubjectAltNames() : bool throws(CryptoException) { return _findExtension(String("2.5.29.17")) >= 0; }
    const requestedSubjectAltNames() : X509GeneralNames! throws(CryptoException) {
        value: unsigned byte[]! = _requiredValue(String("2.5.29.17"));
        try {
            return X509GeneralNames::parse(value, _policy);
        } finally {
            delete value;
        }
    }
}

/**
 * What a CA is willing to take from a certification request. Everything is denied by
 * default: with an unconfigured policy only the request's public key is used (after its
 * signature verified) and no subject, name, usage, CA status or extension is copied.
 * Each permission below widens exactly one aspect. Requested extensions that are not
 * authorised are refused, never silently dropped, so a requester sees what it did not get.
 */
public final class X509CertificateRequestPolicy {
private:
    _copySubject: bool;
    _sanTypes: unsigned int;
    _ca: bool;
    _hasMaxPathLength: bool;
    _maxPathLength: unsigned int;
    _keyUsage: unsigned int;
    _eku: unsigned byte[]!;
    _extensions: unsigned byte[]!;

    X509CertificateRequestPolicy(other: const X509CertificateRequestPolicy&) -> delete;
    operator =(other: const X509CertificateRequestPolicy&) -> delete;
public:
    X509CertificateRequestPolicy()
        : _copySubject(false), _sanTypes(0u), _ca(false), _hasMaxPathLength(false), _maxPathLength(0u), _keyUsage(0u) {
        _eku = xbEmpty();
        _extensions = xbEmpty();
    }

    /** Allows the requested subject Name to be used as the certificate subject. */
    copySubject(allow: bool) : X509CertificateRequestPolicy& {
        _copySubject = allow;
        return this;
    }
    /** Allows requested subjectAltName entries of this kind (every entry must be of an allowed kind). */
    allowSubjectAltName(type: X509GeneralNameType) : X509CertificateRequestPolicy& {
        _sanTypes = _sanTypes | (1u << xrTypeIndex(type));
        return this;
    }
    /** Allows a CA request, with a path length of at most maxPathLength (an absent one is set to it). */
    allowCertificateAuthority(maxPathLength: unsigned int) : X509CertificateRequestPolicy& {
        _ca = true;
        _hasMaxPathLength = true;
        _maxPathLength = maxPathLength;
        return this;
    }
    /** Allows a CA request with any (or no) path length. */
    allowCertificateAuthorityWithoutPathLimit() : X509CertificateRequestPolicy& {
        _ca = true;
        _hasMaxPathLength = false;
        _maxPathLength = 0u;
        return this;
    }
    /** Allows this keyUsage bit; a requested keyUsage must be a subset of the allowed bits. */
    allowKeyUsage(bit: X509KeyUsageBit) : X509CertificateRequestPolicy& {
        _keyUsage = X509KeyUsage(_keyUsage).with(bit).mask();
        return this;
    }
    /** Allows this extendedKeyUsage purpose; every requested purpose must be allowed. */
    allowExtendedKeyUsage(oid: const String&) : X509CertificateRequestPolicy& throws(CryptoException) {
        _eku = xbConcat(_eku, xrOidTlvShort(oid));
        return this;
    }
    /**
     * Allows copying one opaque (unknown to this library) extension with this OID,
     * including its criticality and value, unmodified. The typed extensions (basic
     * constraints, key usage, extended key usage, subject/authority key identifier,
     * subject/issuer alt names) cannot be allowed this way.
     */
    allowExtension(oid: const String&) : X509CertificateRequestPolicy& throws(CryptoException) {
        if (xbReservedExtension(oid)) throw CryptoInvalidInputException();
        _extensions = xbConcat(_extensions, xrOidTlvShort(oid));
        return this;
    }

    const copiesSubject() : bool { return _copySubject; }
    const allowsSubjectAltName(type: X509GeneralNameType) : bool {
        return ((_sanTypes >> xrTypeIndex(type)) & 1u) != 0u;
    }
    const allowsCertificateAuthority() : bool { return _ca; }
    const hasMaximumPathLength() : bool { return _hasMaxPathLength; }
    const maximumPathLength() : unsigned int { return _maxPathLength; }
    const allowedKeyUsage() : X509KeyUsage { return X509KeyUsage(_keyUsage); }
    const allowsExtendedKeyUsage(oid: const String&) : bool throws(CryptoException) {
        return xrOidListHas(_eku, xrOidTlvShort(oid));
    }
    const allowsExtension(oid: const String&) : bool throws(CryptoException) {
        return xrOidListHas(_extensions, xrOidTlvShort(oid));
    }
}

/**
 * Builds and signs a PKCS#10 request. The signing key is the requested subject key, so
 * the signature is a proof of possession; signing algorithms and their encodings are those
 * of X509CertificateBuilder (EdDSA, ECDSA SHA-224..512, RSASSA-PSS and RSASSA-PKCS1-v1_5 SHA-224..512). The
 * request is loaded back and its signature verified before it is returned.
 *
 * Extensions are only requests: a CA decides through X509CertificateRequestPolicy what is
 * granted. An empty subject requires a subjectAltName.
 */
public final class X509CertificateRequestBuilder {
private:
    _subject: unsigned byte[]!;
    _subjectEmpty: bool;
    _hasBasicConstraints: bool;
    _ca: bool;
    _pathLength: long;
    _keyUsage: unsigned int;
    _eku: unsigned byte[]!;
    _ekuCount: unsigned int;
    _san: unsigned byte[]!;
    _sanCritical: bool;
    _extras: unsigned byte[]!;

    X509CertificateRequestBuilder(other: const X509CertificateRequestBuilder&) -> delete;
    operator =(other: const X509CertificateRequestBuilder&) -> delete;

    _extensionList() : unsigned byte[]! throws(CryptoException) {
        list: unsigned byte[]! = xbEmpty();
        if (_hasBasicConstraints) {
            value: unsigned byte[]! = xbEmpty();
            if (_ca) {
                value = xbBoolTrue();
                if (_pathLength >= 0L) value = xbConcat(value, xbInt(_pathLength));
            }
            list = xbConcat(list, xbExtension(String("2.5.29.19"), _ca, xbSeq(value)));
        }
        if (_keyUsage != 0u) list = xbConcat(list, xbExtension(String("2.5.29.15"), true, xbKeyUsageBits(_keyUsage)));
        if (_ekuCount != 0u) list = xbConcat(list, xbExtension(String("2.5.29.37"), false, xbSeq(_eku)));
        if (_san != null) list = xbConcat(list, xbExtension(String("2.5.29.17"), _sanCritical, _san));
        return xbConcat(list, _extras);
    }

    _info(keySpki: const unsigned byte[]) : unsigned byte[]! throws(CryptoException) {
        if (_subject == null) throw CryptoInvalidInputException();
        if (_subjectEmpty && _san == null) throw CryptoInvalidInputException();
        extensions: unsigned byte[]! = _extensionList();
        attributes: unsigned byte[]! = xbEmpty();
        if (extensions.size != 0u) {
            request: unsigned byte[]! = xbSeq(extensions);
            attributes = xbSeq(xbConcat(xbOidTlv(String("1.2.840.113549.1.9.14")), xbTlv(0x31, request)));
        }
        info: unsigned byte[]! = xbInt(0L);
        info = xbConcat(info, _subject);
        info = xbConcat(info, keySpki);
        info = xbConcat(info, xbTlv(0xA0, attributes));
        return xbSeq(info);
    }

    static _finish(info: const unsigned byte[], signatureAlgorithm: const unsigned byte[],
            signature: const unsigned byte[]) : X509CertificateRequest! throws(CryptoException) {
        body: unsigned byte[]! = xbConcat(info, signatureAlgorithm);
        body = xbConcat(body, xbBitString(signature, 0));
        request: X509CertificateRequest! = X509CertificateRequest::load(xbSeq(body), CryptoEncoding::Der,
            CryptoLoadPolicy::defaults());
        if (!request.verifySignature()) throw CryptoAuthenticationException();
        return request;
    }
public:
    X509CertificateRequestBuilder()
        : _subjectEmpty(false), _hasBasicConstraints(false), _ca(false), _pathLength(-1L), _keyUsage(0u),
          _ekuCount(0u), _sanCritical(false) {
        _eku = xbEmpty();
        _extras = xbEmpty();
    }

    subject(name: const X509Name&) : X509CertificateRequestBuilder& throws(CryptoException) {
        _subject = name.der();
        _subjectEmpty = name.rdnCount() == 0u;
        return this;
    }

    /** Requests a CA certificate (critical basicConstraints), optionally with a path length. */
    certificateAuthority() : X509CertificateRequestBuilder& {
        _hasBasicConstraints = true;
        _ca = true;
        _pathLength = -1L;
        return this;
    }
    certificateAuthority(pathLength: unsigned int) : X509CertificateRequestBuilder& {
        _hasBasicConstraints = true;
        _ca = true;
        _pathLength = (long) pathLength;
        return this;
    }
    /** Requests an end-entity certificate (basicConstraints cA false). */
    endEntity() : X509CertificateRequestBuilder& {
        _hasBasicConstraints = true;
        _ca = false;
        _pathLength = -1L;
        return this;
    }

    keyUsage(usage: X509KeyUsage) : X509CertificateRequestBuilder& throws(CryptoException) {
        if (usage.mask() == 0u || usage.mask() >= 512u) throw CryptoInvalidInputException();
        _keyUsage = usage.mask();
        return this;
    }
    addExtendedKeyUsage(oid: const String&) : X509CertificateRequestBuilder& throws(CryptoException) {
        if (_ekuCount >= 64u) throw CryptoLimitException();
        _eku = xbConcat(_eku, xbOidTlv(oid));
        ++_ekuCount;
        return this;
    }
    subjectAltNames(names: const X509GeneralNames&, critical: bool) : X509CertificateRequestBuilder& throws(CryptoException) {
        _san = names.der();
        _sanCritical = critical;
        return this;
    }
    /** Requests an opaque extension; typed OIDs of this builder and duplicates are refused. */
    addExtension(oid: const String&, critical: bool, value: const unsigned byte[]) : X509CertificateRequestBuilder& throws(CryptoException) {
        if (xbReservedExtension(oid) || xbHasExtension(_extras, oid)) throw CryptoInvalidInputException();
        _extras = xbConcat(_extras, xbExtension(oid, critical, value));
        return this;
    }

    signEdDsa(key: const EdPrivateKey&) : X509CertificateRequest! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEdSignatureAlgorithm(key.keyType());
        info: unsigned byte[]! = _info(keySpki);
        return _finish(info, algorithm, EdDsa::sign(key, info));
    }
    signEcdsa(key: const EcPrivateKey&, digest: const MessageDigestAlgorithm&) : X509CertificateRequest! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbEcdsaSignatureAlgorithm(digest);
        info: unsigned byte[]! = _info(keySpki);
        return _finish(info, algorithm, Ecdsa::sign(key, digest, info));
    }
    signRsaPss(key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&) : X509CertificateRequest! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPssSignatureAlgorithm(digest);
        info: unsigned byte[]! = _info(keySpki);
        return _finish(info, algorithm, RsaPss::sign(key, digest, info));
    }
    signRsaPkcs1(key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&) : X509CertificateRequest! throws(CryptoException) {
        keySpki: unsigned byte[]! = AsymmetricKeySerialization::exportPublicOf(key, PublicKeyExportOptions::der());
        algorithm: unsigned byte[]! = xbRsaPkcs1SignatureAlgorithm(digest);
        info: unsigned byte[]! = _info(keySpki);
        return _finish(info, algorithm, RsaPkcs1::sign(key, digest, info));
    }
}
