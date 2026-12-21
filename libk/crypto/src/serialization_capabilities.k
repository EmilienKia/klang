/*
 * K Language standard library -- asymmetric key serialization capabilities
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

public enum SerializationRole {
    Public;
    Private;
}


private serCapHasSymmetric(capabilities: const CryptoCapabilities&, algorithm: const String&,
        mode: const String&, keyBits: unsigned int) : bool {
    configurations: Sequence<SymmetricCipherConfiguration>! = capabilities.symmetricConfigurations();
    it: ConstIterator<SymmetricCipherConfiguration>! = configurations.constIterator();
    current: OptionalConstRef<SymmetricCipherConfiguration> = it.next();
    while (current.hasValue()) {
        c: const SymmetricCipherConfiguration& = current.get();
        if (c.algorithm() == algorithm && c.mode() == mode && c.keyBits() == keyBits) return true;
        current = it.next();
    }
    return false;
}

private serCapHasPbkdf2(capabilities: const CryptoCapabilities&, digest: const String&) : bool {
    configurations: Sequence<PasswordKdfConfiguration>! = capabilities.passwordKdfConfigurations();
    it: ConstIterator<PasswordKdfConfiguration>! = configurations.constIterator();
    current: OptionalConstRef<PasswordKdfConfiguration> = it.next();
    while (current.hasValue()) {
        c: const PasswordKdfConfiguration& = current.get();
        if (c.algorithm() == PasswordKdfAlgorithm::Pbkdf2 && c.digestAlgorithm() == digest) return true;
        current = it.next();
    }
    return false;
}

private serCapHasDigest(digests: const Sequence<MessageDigestAlgorithm>&, name: const String&) : bool {
    it: ConstIterator<MessageDigestAlgorithm>! = digests.constIterator();
    current: OptionalConstRef<MessageDigestAlgorithm> = it.next();
    while (current.hasValue()) {
        if (current.get() == name) return true;
        current = it.next();
    }
    return false;
}

/**
 * One supported serialization tuple: the key family (and curve for EC/Ed/X), whether it
 * is the public or private half, the record format, its encoding and the protection layer.
 * Every catalogued tuple can be both loaded and exported.
 */
public final struct SerializationCapability {
private:
    _keyType: AsymmetricKeyType;
    _curve: String;
    _role: SerializationRole;
    _format: CryptoFormat;
    _encoding: CryptoEncoding;
    _protection: CryptoProtection;
public:
    SerializationCapability(keyType: AsymmetricKeyType, curve: const String&,
            role: SerializationRole, format: CryptoFormat, encoding: CryptoEncoding,
            protection: CryptoProtection)
        : _keyType(keyType), _curve(curve), _role(role), _format(format), _encoding(encoding),
          _protection(protection) {}
    SerializationCapability(other: const SerializationCapability&)
        : _keyType(other._keyType), _curve(other._curve), _role(other._role),
          _format(other._format), _encoding(other._encoding), _protection(other._protection) {}

    const keyType() : AsymmetricKeyType { return _keyType; }
    /** Empty for RSA; the curve name for EC, and the family name for Ed/X. */
    const curve() : EllipticCurve { return String(_curve); }
    const role() : SerializationRole { return _role; }
    const format() : CryptoFormat { return _format; }
    const encoding() : CryptoEncoding { return _encoding; }
    const protection() : CryptoProtection { return _protection; }
}

/**
 * Eager, immutable catalogue of the key serialization tuples available now: the static
 * format rules of this library filtered by the key families and curves the active providers
 * witnessed through CryptoCapabilities. It is a list of tuples, not a Cartesian product, and
 * not a promise that every key of a family can be exported (a particular key can still be
 * rejected, for example by size limits). Building it never serializes any key.
 * Format rules are static; each protection layer is advertised only when the provider
 * witnesses its primitives (Pbes2: AES-256-CBC + PBKDF2-SHA256; Jwe: A256GCM; OpensshCipher:
 * AES-256-CTR; TraditionalPem: MD5 + AES-CBC; Pkcs12: Pbes2 primitives + HMAC-SHA256).
 * Provider changes can make later operations unavailable; take a new snapshot to refresh.
 */
public final class CryptoSerializationCapabilities {
private:
    _types: Vector<AsymmetricKeyType>;
    _curves: Vector<String>;
    _roles: Vector<SerializationRole>;
    _formats: Vector<CryptoFormat>;
    _encodings: Vector<CryptoEncoding>;
    _protections: Vector<CryptoProtection>;
    // Primitive witnesses gating each protection layer (see snapshot()).
    _pbes2: bool;
    _jwe: bool;
    _opensshCipher: bool;
    _traditional: bool;
    _pkcs12: bool;

    CryptoSerializationCapabilities() -> default;
    CryptoSerializationCapabilities(other: const CryptoSerializationCapabilities&) -> delete;
    operator =(other: const CryptoSerializationCapabilities&) -> delete;

    _add(keyType: AsymmetricKeyType, curve: const String&, role: SerializationRole,
            format: CryptoFormat, encoding: CryptoEncoding, protection: CryptoProtection) {
        _types.append(keyType);
        _curves.append(curve);
        _roles.append(role);
        _formats.append(format);
        _encodings.append(encoding);
        _protections.append(protection);
    }

    // Both DER and PEM for one record format.
    _addDerPem(keyType: AsymmetricKeyType, curve: const String&, role: SerializationRole,
            format: CryptoFormat, protection: CryptoProtection) {
        _add(keyType, curve, role, format, CryptoEncoding::Der, protection);
        _add(keyType, curve, role, format, CryptoEncoding::Pem, protection);
    }

    _addFamily(keyType: AsymmetricKeyType, curve: const String&) {
        isRsa: bool = keyType == AsymmetricKeyType::Rsa;
        isEc: bool = keyType == AsymmetricKeyType::Ec;
        nist: bool = curve == String("P-256") || curve == String("P-384") || curve == String("P-521");
        jwk: bool = !isEc || nist || curve == String("secp256k1");
        ssh: bool = isRsa || (isEc && nist) || keyType == AsymmetricKeyType::Ed25519;

        // Public half.
        _addDerPem(keyType, curve, SerializationRole::Public, CryptoFormat::Spki, CryptoProtection::None);
        if (isRsa) _addDerPem(keyType, curve, SerializationRole::Public, CryptoFormat::Pkcs1,
            CryptoProtection::None);
        if (!isRsa) _add(keyType, curve, SerializationRole::Public, CryptoFormat::Raw,
            CryptoEncoding::Raw, CryptoProtection::None);
        if (jwk) _add(keyType, curve, SerializationRole::Public, CryptoFormat::Jwk,
            CryptoEncoding::Json, CryptoProtection::None);
        if (ssh) {
            _add(keyType, curve, SerializationRole::Public, CryptoFormat::OpensshPublic,
                CryptoEncoding::SshText, CryptoProtection::None);
            _add(keyType, curve, SerializationRole::Public, CryptoFormat::OpensshPublic,
                CryptoEncoding::SshBinary, CryptoProtection::None);
        }

        // Private half.
        _addDerPem(keyType, curve, SerializationRole::Private, CryptoFormat::Pkcs8, CryptoProtection::None);
        if (_pbes2) _addDerPem(keyType, curve, SerializationRole::Private, CryptoFormat::Pkcs8,
            CryptoProtection::Pbes2);
        if (isRsa) {
            _addDerPem(keyType, curve, SerializationRole::Private, CryptoFormat::Pkcs1, CryptoProtection::None);
            if (_traditional) _add(keyType, curve, SerializationRole::Private, CryptoFormat::Pkcs1,
                CryptoEncoding::Pem, CryptoProtection::TraditionalPem);
        } else if (isEc) {
            _addDerPem(keyType, curve, SerializationRole::Private, CryptoFormat::Sec1, CryptoProtection::None);
            if (_traditional) _add(keyType, curve, SerializationRole::Private, CryptoFormat::Sec1,
                CryptoEncoding::Pem, CryptoProtection::TraditionalPem);
        } else {
            _add(keyType, curve, SerializationRole::Private, CryptoFormat::Raw, CryptoEncoding::Raw,
                CryptoProtection::None);
        }
        if (jwk) {
            _add(keyType, curve, SerializationRole::Private, CryptoFormat::Jwk, CryptoEncoding::Json,
                CryptoProtection::None);
            if (_jwe) _add(keyType, curve, SerializationRole::Private, CryptoFormat::Jwk,
                CryptoEncoding::Json, CryptoProtection::Jwe);
        }
        if (ssh) {
            _add(keyType, curve, SerializationRole::Private, CryptoFormat::OpensshPrivate,
                CryptoEncoding::SshText, CryptoProtection::None);
            if (_opensshCipher) _add(keyType, curve, SerializationRole::Private,
                CryptoFormat::OpensshPrivate, CryptoEncoding::SshText, CryptoProtection::OpensshCipher);
        }
        if (_pkcs12) _add(keyType, curve, SerializationRole::Private, CryptoFormat::Pkcs12,
            CryptoEncoding::Der, CryptoProtection::Pkcs12);
    }

    const _matches(i: unsigned int, keyType: AsymmetricKeyType, curve: const String&,
            role: SerializationRole) : bool {
        return _types[i] == keyType && _curves[i] == curve && _roles[i] == role;
    }

    const _supports(keyType: AsymmetricKeyType, curve: const String&, role: SerializationRole,
            format: CryptoFormat, encoding: CryptoEncoding, protection: CryptoProtection)
            : bool {
        i: unsigned int = 0u;
        while (i < _types.size()) {
            if (_matches(i, keyType, curve, role) && _formats[i] == format &&
                    _encodings[i] == encoding && _protections[i] == protection) return true;
            ++i;
        }
        return false;
    }
public:
    /** Catalogue for an already acquired provider snapshot. */
    static snapshot(capabilities: const CryptoCapabilities&) : CryptoSerializationCapabilities! {
        result: CryptoSerializationCapabilities! = new CryptoSerializationCapabilities();
        digests: Sequence<MessageDigestAlgorithm>! = capabilities.digestAlgorithms();
        hmacs: Sequence<MessageDigestAlgorithm>! = capabilities.hmacDigestAlgorithms();
        cbc256: bool = serCapHasSymmetric(capabilities, String("AES"), String("CBC"), 256u);
        sha256Kdf: bool = serCapHasPbkdf2(capabilities, String("SHA-256"));
        // PBES2 default profile: PBKDF2-HMAC-SHA256 + AES-256-CBC.
        result._pbes2 = cbc256 && sha256Kdf;
        // JWE content encryption is A256GCM for every key-management algorithm.
        result._jwe = serCapHasSymmetric(capabilities, String("AES"), String("GCM"), 256u);
        // openssh-key-v1 encrypted keys use aes256-ctr (with a bcrypt KDF built in).
        result._opensshCipher = serCapHasSymmetric(capabilities, String("AES"), String("CTR"), 256u);
        // Traditional PEM: MD5 EVP_BytesToKey + AES-CBC.
        result._traditional = serCapHasDigest(digests, String("MD5")) && cbc256;
        // PKCS#12 export profile: PBES2 PBKDF2-SHA256/AES-256-CBC and an HMAC-SHA256 MAC.
        result._pkcs12 = cbc256 && sha256Kdf && serCapHasDigest(hmacs, String("SHA-256"));
        types: Sequence<AsymmetricKeyType>! = capabilities.asymmetricKeyTypes();
        it: ConstIterator<AsymmetricKeyType>! = types.constIterator();
        current: OptionalConstRef<AsymmetricKeyType> = it.next();
        while (current.hasValue()) {
            keyType: AsymmetricKeyType = current.get();
            if (keyType == AsymmetricKeyType::Rsa) {
                result._addFamily(keyType, String(""));
            } else {
                curves: Sequence<EllipticCurve>! = capabilities.asymmetricCurves(keyType);
                cit: ConstIterator<EllipticCurve>! = curves.constIterator();
                cur: OptionalConstRef<EllipticCurve> = cit.next();
                while (cur.hasValue()) {
                    result._addFamily(keyType, String(cur.get()));
                    cur = cit.next();
                }
            }
            current = it.next();
        }
        return result;
    }

    /** Discovers provider capabilities again, then builds the catalogue. */
    static snapshot() : CryptoSerializationCapabilities! throws(CryptoException) {
        capabilities: CryptoCapabilities! = CryptoCapabilities::snapshot();
        try {
            return snapshot(capabilities);
        } finally {
            delete capabilities;
        }
    }

    const count() : unsigned int { return _types.size(); }

    const at(index: unsigned int) : SerializationCapability {
        return SerializationCapability(_types[index], _curves[index], _roles[index],
            _formats[index], _encodings[index], _protections[index]);
    }

    /**
     * Whether the exact tuple can be loaded or exported. curve is empty for RSA, the curve
     * name for EC, and the family name ("Ed25519", "X448", ...) for Ed/X.
     */
    const supportsLoad(keyType: AsymmetricKeyType, curve: const String&, role: SerializationRole,
            format: CryptoFormat, encoding: CryptoEncoding, protection: CryptoProtection)
            : bool {
        return _supports(keyType, curve, role, format, encoding, protection);
    }
    const supportsExport(keyType: AsymmetricKeyType, curve: const String&, role: SerializationRole,
            format: CryptoFormat, encoding: CryptoEncoding, protection: CryptoProtection)
            : bool {
        return _supports(keyType, curve, role, format, encoding, protection);
    }

    /** Distinct formats available for a family/curve and role. */
    const formats(keyType: AsymmetricKeyType, curve: const String&, role: SerializationRole)
            : Vector<CryptoFormat>! {
        result: Vector<CryptoFormat>! = new Vector<CryptoFormat>();
        i: unsigned int = 0u;
        while (i < _types.size()) {
            if (_matches(i, keyType, curve, role)) {
                seen: bool = false;
                j: unsigned int = 0u;
                while (j < result.size()) {
                    if (result.get(j) == _formats[i]) seen = true;
                    ++j;
                }
                if (!seen) result.append(_formats[i]);
            }
            ++i;
        }
        return result;
    }

    /** Distinct protections available for a family/curve, role and format. */
    const protections(keyType: AsymmetricKeyType, curve: const String&, role: SerializationRole,
            format: CryptoFormat) : Vector<CryptoProtection>! {
        result: Vector<CryptoProtection>! = new Vector<CryptoProtection>();
        i: unsigned int = 0u;
        while (i < _types.size()) {
            if (_matches(i, keyType, curve, role) && _formats[i] == format) {
                seen: bool = false;
                j: unsigned int = 0u;
                while (j < result.size()) {
                    if (result.get(j) == _protections[i]) seen = true;
                    ++j;
                }
                if (!seen) result.append(_protections[i]);
            }
            ++i;
        }
        return result;
    }
}
