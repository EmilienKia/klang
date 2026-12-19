/*
 * K Language standard library -- crypto capabilities
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

private struct NativeDigestCapabilities {}
private struct NativeSymmetricCapabilities {}

@ffi::Extern("C") private __k_cap_digest_new(status: int*) : NativeDigestCapabilities*;
@ffi::Extern("C") private __k_cap_hmac_digest_new(status: int*) : NativeDigestCapabilities*;
@ffi::Extern("C") private __k_cap_hkdf_new(status: int*) : NativeDigestCapabilities*;
@ffi::Extern("C") private __k_cap_hkdf_hash_size(catalog: const NativeDigestCapabilities*,
    index: unsigned int) : unsigned int;
@ffi::Extern("C") private __k_cap_hkdf_modes(catalog: const NativeDigestCapabilities*,
    index: unsigned int) : unsigned int;
@ffi::Extern("C") private __k_cap_digest_count(catalog: const NativeDigestCapabilities*) : unsigned int;
@ffi::Extern("C") private __k_cap_digest_size(catalog: const NativeDigestCapabilities*,
    index: unsigned int) : unsigned int;
@ffi::Extern("C") private __k_cap_digest_copy(catalog: const NativeDigestCapabilities*,
    index: unsigned int, out: unsigned byte*);
@ffi::Extern("C") private __k_cap_digest_free(catalog: NativeDigestCapabilities*);

@ffi::Extern("C") private __k_cap_symmetric_new(status: int*) : NativeSymmetricCapabilities*;
@ffi::Extern("C") private __k_cap_symmetric_count(catalog: const NativeSymmetricCapabilities*) : unsigned int;
@ffi::Extern("C") private __k_cap_symmetric_size(catalog: const NativeSymmetricCapabilities*,
    index: unsigned int, field: int) : unsigned int;
@ffi::Extern("C") private __k_cap_symmetric_copy(catalog: const NativeSymmetricCapabilities*,
    index: unsigned int, field: int, out: unsigned byte*);
@ffi::Extern("C") private __k_cap_symmetric_value(catalog: const NativeSymmetricCapabilities*,
    index: unsigned int, field: int) : unsigned int;
@ffi::Extern("C") private __k_cap_symmetric_free(catalog: NativeSymmetricCapabilities*);

private struct NativePasswordKdfCapabilities {}

@ffi::Extern("C") private __k_cap_pwkdf_new(status: int*) : NativePasswordKdfCapabilities*;
@ffi::Extern("C") private __k_cap_pwkdf_count(catalog: const NativePasswordKdfCapabilities*) : unsigned int;
@ffi::Extern("C") private __k_cap_pwkdf_kind(catalog: const NativePasswordKdfCapabilities*,
    index: unsigned int) : int;
@ffi::Extern("C") private __k_cap_pwkdf_compatibility(catalog: const NativePasswordKdfCapabilities*,
    index: unsigned int) : int;
@ffi::Extern("C") private __k_cap_pwkdf_version(catalog: const NativePasswordKdfCapabilities*,
    index: unsigned int) : unsigned int;
@ffi::Extern("C") private __k_cap_pwkdf_digest_size(catalog: const NativePasswordKdfCapabilities*,
    index: unsigned int) : unsigned int;
@ffi::Extern("C") private __k_cap_pwkdf_digest_copy(catalog: const NativePasswordKdfCapabilities*,
    index: unsigned int, out: unsigned byte*);
@ffi::Extern("C") private __k_cap_pwkdf_free(catalog: NativePasswordKdfCapabilities*);

private struct NativeAsymmetricCapabilities {}

@ffi::Extern("C") private __k_cap_asym_new(status: int*) : NativeAsymmetricCapabilities*;
@ffi::Extern("C") private __k_cap_asym_type_count(catalog: const NativeAsymmetricCapabilities*)
    : unsigned int;
@ffi::Extern("C") private __k_cap_asym_type_kind(catalog: const NativeAsymmetricCapabilities*,
    index: unsigned int) : int;
@ffi::Extern("C") private __k_cap_asym_param_count(catalog: const NativeAsymmetricCapabilities*)
    : unsigned int;
@ffi::Extern("C") private __k_cap_asym_param_kind(catalog: const NativeAsymmetricCapabilities*,
    index: unsigned int) : int;
@ffi::Extern("C") private __k_cap_asym_param_type(catalog: const NativeAsymmetricCapabilities*,
    index: unsigned int) : int;
@ffi::Extern("C") private __k_cap_asym_param_flags(catalog: const NativeAsymmetricCapabilities*,
    index: unsigned int) : unsigned int;
@ffi::Extern("C") private __k_cap_asym_param_name_size(catalog: const NativeAsymmetricCapabilities*,
    index: unsigned int) : unsigned int;
@ffi::Extern("C") private __k_cap_asym_param_name_copy(catalog: const NativeAsymmetricCapabilities*,
    index: unsigned int, out: unsigned byte*);
@ffi::Extern("C") private __k_cap_asym_curve_count(catalog: const NativeAsymmetricCapabilities*)
    : unsigned int;
@ffi::Extern("C") private __k_cap_asym_curve_size(catalog: const NativeAsymmetricCapabilities*,
    index: unsigned int) : unsigned int;
@ffi::Extern("C") private __k_cap_asym_curve_copy(catalog: const NativeAsymmetricCapabilities*,
    index: unsigned int, out: unsigned byte*);
@ffi::Extern("C") private __k_cap_asym_free(catalog: NativeAsymmetricCapabilities*);

private capabilityDigestName(catalog: const NativeDigestCapabilities*, index: unsigned int)
        : String throws(CryptoException) {
    size: unsigned int = __k_cap_digest_size(catalog, index);
    if (size == 0xFFFFFFFFu) throw CryptoOperationException();
    bytes: unsigned byte[]! = new unsigned byte[size + 1u];
    __k_cap_digest_copy(catalog, index, &bytes[0u]);
    return String(bytes);
}

private capabilitySymmetricName(catalog: const NativeSymmetricCapabilities*,
        index: unsigned int, field: int) : String throws(CryptoException) {
    size: unsigned int = __k_cap_symmetric_size(catalog, index, field);
    if (size == 0xFFFFFFFFu) throw CryptoOperationException();
    bytes: unsigned byte[]! = new unsigned byte[size + 1u];
    __k_cap_symmetric_copy(catalog, index, field, &bytes[0u]);
    return String(bytes);
}

private capabilityAsymmetricParamName(catalog: const NativeAsymmetricCapabilities*,
        index: unsigned int) : String throws(CryptoException) {
    size: unsigned int = __k_cap_asym_param_name_size(catalog, index);
    if (size == 0xFFFFFFFFu) throw CryptoOperationException();
    bytes: unsigned byte[]! = new unsigned byte[size + 1u];
    __k_cap_asym_param_name_copy(catalog, index, &bytes[0u]);
    return String(bytes);
}

private capabilityAsymmetricCurveName(catalog: const NativeAsymmetricCapabilities*,
        index: unsigned int) : String throws(CryptoException) {
    size: unsigned int = __k_cap_asym_curve_size(catalog, index);
    if (size == 0xFFFFFFFFu) throw CryptoOperationException();
    bytes: unsigned byte[]! = new unsigned byte[size + 1u];
    __k_cap_asym_curve_copy(catalog, index, &bytes[0u]);
    return String(bytes);
}

private capabilityAsymmetricKeyType(kind: int) : AsymmetricKeyType throws(CryptoException) {
    if (kind == 1) return AsymmetricKeyType::Rsa;
    if (kind == 2) return AsymmetricKeyType::Ec;
    if (kind == 3) return AsymmetricKeyType::X25519;
    if (kind == 4) return AsymmetricKeyType::X448;
    if (kind == 5) return AsymmetricKeyType::Ed25519;
    if (kind == 6) return AsymmetricKeyType::Ed448;
    throw CryptoOperationException();
}

private capabilityAsymmetricParamType(kind: int) : AsymmetricKeyParameterType throws(CryptoException) {
    if (kind == 1) return AsymmetricKeyParameterType::Integer;
    if (kind == 2) return AsymmetricKeyParameterType::UnsignedInteger;
    if (kind == 3) return AsymmetricKeyParameterType::Utf8String;
    if (kind == 4) return AsymmetricKeyParameterType::OctetString;
    throw CryptoOperationException();
}

private capabilityHasKeyType(types: const Vector<AsymmetricKeyType>&,
        keyType: AsymmetricKeyType) : bool {
    i: unsigned int = 0u;
    while (i < types.size()) {
        if (types[i] == keyType) return true;
        ++i;
    }
    return false;
}

private capabilityAsymmetricKeyTypeName(keyType: AsymmetricKeyType) : String {
    if (keyType == AsymmetricKeyType::X25519) return String("X25519");
    if (keyType == AsymmetricKeyType::X448) return String("X448");
    if (keyType == AsymmetricKeyType::Ed25519) return String("Ed25519");
    if (keyType == AsymmetricKeyType::Ed448) return String("Ed448");
    return String("RSA");
}

private capabilityAppendUnique(values: Vector<String>&, value: const String&) {
    i: unsigned int = 0u;
    while (i < values.size()) {
        if (values[i] == value) return;
        ++i;
    }
    values.append(value);
}

/**
 * HKDF modes witnessed for one fixed-output digest with non-secret inputs.
 * Provider changes or different inputs can make later operations unavailable.
 */
public final struct HkdfConfiguration {
    friend CryptoCapabilities;
private:
    _algorithm: MessageDigestAlgorithm;
    _hashSize: unsigned int;
    _extract: bool;
    _expand: bool;
    _derive: bool;

    HkdfConfiguration(algorithm: const MessageDigestAlgorithm&, hashSize: unsigned int,
            extract: bool, expand: bool, derive: bool)
        : _algorithm(algorithm), _hashSize(hashSize), _extract(extract),
          _expand(expand), _derive(derive) {}
public:
    HkdfConfiguration(other: const HkdfConfiguration&)
        : _algorithm(other._algorithm), _hashSize(other._hashSize),
          _extract(other._extract), _expand(other._expand), _derive(other._derive) {}

    const algorithm() : MessageDigestAlgorithm { return String(_algorithm); }
    const hashSize() : unsigned int { return _hashSize; }
    const supportsExtract() : bool { return _extract; }
    const supportsExpand() : bool { return _expand; }
    const supportsDerive() : bool { return _derive; }
}

/**
 * A password KDF configuration witnessed with a tiny, low-cost derivation of
 * non-secret inputs; it is never a production cost. digestAlgorithm() is the
 * PBKDF2 digest and empty for other algorithms. version() is 0x13 for Argon2id
 * and 0 otherwise. validation() is meaningful for PBKDF2 only (Standard
 * elsewhere). Provider changes can make later operations unavailable.
 */
public final struct PasswordKdfConfiguration {
    friend CryptoCapabilities;
private:
    _algorithm: PasswordKdfAlgorithm;
    _digest: MessageDigestAlgorithm;
    _version: unsigned int;
    _validation: Pbkdf2Validation;

    PasswordKdfConfiguration(algorithm: PasswordKdfAlgorithm,
            digest: const MessageDigestAlgorithm&, version: unsigned int,
            validation: Pbkdf2Validation)
        : _algorithm(algorithm), _digest(digest), _version(version), _validation(validation) {}
public:
    PasswordKdfConfiguration(other: const PasswordKdfConfiguration&)
        : _algorithm(other._algorithm), _digest(other._digest), _version(other._version),
          _validation(other._validation) {}

    const algorithm() : PasswordKdfAlgorithm { return _algorithm; }
    const digestAlgorithm() : MessageDigestAlgorithm { return String(_digest); }
    const version() : unsigned int { return _version; }
    const validation() : Pbkdf2Validation { return _validation; }
}

private struct PasswordKdfCapabilityNode {
public:
    value: PasswordKdfConfiguration;
    next: PasswordKdfCapabilityNode! = null;
    PasswordKdfCapabilityNode(configuration: const PasswordKdfConfiguration&)
        : value(configuration) {}
}

private class PasswordKdfCapabilityIterator : public ConstIterator<PasswordKdfConfiguration> {
    current: const PasswordKdfCapabilityNode*;
public:
    PasswordKdfCapabilityIterator(first: const PasswordKdfCapabilityNode*) : current(first) {}
    override next() : OptionalConstRef<PasswordKdfConfiguration> {
        result: OptionalConstRef<PasswordKdfConfiguration>;
        if (current != null) {
            result.set(current->value);
            current = current->next;
        }
        return result;
    }
}

private class PasswordKdfCapabilitySequence : public Sequence<PasswordKdfConfiguration> {
    head: PasswordKdfCapabilityNode! = null;
    tail: PasswordKdfCapabilityNode* = null;
public:
    PasswordKdfCapabilitySequence() -> default;
    PasswordKdfCapabilitySequence(other: const PasswordKdfCapabilitySequence&) -> delete;
    operator =(other: const PasswordKdfCapabilitySequence&) -> delete;
    ~PasswordKdfCapabilitySequence() {
        while (head != null) {
            next: PasswordKdfCapabilityNode! = head.next;
            head = next;
        }
        tail = null;
    }
    append(configuration: const PasswordKdfConfiguration&) {
        node: PasswordKdfCapabilityNode! = new PasswordKdfCapabilityNode(configuration);
        if (tail == null) {
            tail = node;
            head = node;
        } else {
            tail->next = node;
            tail = tail->next;
        }
    }
    override const constIterator() : ConstIterator<PasswordKdfConfiguration>! {
        return new PasswordKdfCapabilityIterator(head);
    }
}

private struct HkdfCapabilityNode {
public:
    value: HkdfConfiguration;
    next: HkdfCapabilityNode! = null;
    HkdfCapabilityNode(configuration: const HkdfConfiguration&) : value(configuration) {}
}

private class HkdfCapabilityIterator : public ConstIterator<HkdfConfiguration> {
    current: const HkdfCapabilityNode*;
public:
    HkdfCapabilityIterator(first: const HkdfCapabilityNode*) : current(first) {}
    override next() : OptionalConstRef<HkdfConfiguration> {
        result: OptionalConstRef<HkdfConfiguration>;
        if (current != null) {
            result.set(current->value);
            current = current->next;
        }
        return result;
    }
}

private class HkdfCapabilitySequence : public Sequence<HkdfConfiguration> {
    head: HkdfCapabilityNode! = null;
    tail: HkdfCapabilityNode* = null;
public:
    HkdfCapabilitySequence() -> default;
    HkdfCapabilitySequence(other: const HkdfCapabilitySequence&) -> delete;
    operator =(other: const HkdfCapabilitySequence&) -> delete;
    ~HkdfCapabilitySequence() {
        while (head != null) {
            next: HkdfCapabilityNode! = head.next;
            head = next;
        }
        tail = null;
    }
    append(configuration: const HkdfConfiguration&) {
        node: HkdfCapabilityNode! = new HkdfCapabilityNode(configuration);
        if (tail == null) {
            tail = node;
            head = node;
        } else {
            tail->next = node;
            tail = tail->next;
        }
    }
    override const constIterator() : ConstIterator<HkdfConfiguration>! {
        return new HkdfCapabilityIterator(head);
    }
}

/**
 * An exact, available configuration for the full SymmetricCipher.create
 * overload. XTS keyBits is the size of one component key; sizes are in bytes.
 */
public final struct SymmetricCipherConfiguration {
    friend CryptoCapabilities;
private:
    _algorithm: SymmetricAlgorithm;
    _mode: SymmetricMode;
    _padding: SymmetricPadding;
    _keyBits: unsigned int;
    _nonceSize: unsigned int;
    _tagSize: unsigned int;

    SymmetricCipherConfiguration(algorithm: const SymmetricAlgorithm&, keyBits: unsigned int,
            mode: const SymmetricMode&, nonceSize: unsigned int, tagSize: unsigned int,
            padding: const SymmetricPadding&)
        : _algorithm(algorithm), _mode(mode), _padding(padding), _keyBits(keyBits),
          _nonceSize(nonceSize), _tagSize(tagSize) {}
public:
    SymmetricCipherConfiguration(other: const SymmetricCipherConfiguration&)
        : _algorithm(other._algorithm), _mode(other._mode), _padding(other._padding),
          _keyBits(other._keyBits), _nonceSize(other._nonceSize), _tagSize(other._tagSize) {}

    const algorithm() : SymmetricAlgorithm { return String(_algorithm); }
    const mode() : SymmetricMode { return String(_mode); }
    const padding() : SymmetricPadding { return String(_padding); }
    const keyBits() : unsigned int { return _keyBits; }
    const nonceSize() : unsigned int { return _nonceSize; }
    const tagSize() : unsigned int { return _tagSize; }
}

private struct CapabilityConfigurationNode {
public:
    value: SymmetricCipherConfiguration;
    next: CapabilityConfigurationNode! = null;

    CapabilityConfigurationNode(configuration: const SymmetricCipherConfiguration&)
        : value(configuration) {}
}

private class CapabilityConfigurationIterator : public ConstIterator<SymmetricCipherConfiguration> {
    current: const CapabilityConfigurationNode*;
public:
    CapabilityConfigurationIterator(first: const CapabilityConfigurationNode*) : current(first) {}

    override next() : OptionalConstRef<SymmetricCipherConfiguration> {
        result: OptionalConstRef<SymmetricCipherConfiguration>;
        if (current != null) {
            result.set(current->value);
            current = current->next;
        }
        return result;
    }
}

private class CapabilityConfigurationSequence : public Sequence<SymmetricCipherConfiguration> {
    head: CapabilityConfigurationNode! = null;
    tail: CapabilityConfigurationNode* = null;
public:
    CapabilityConfigurationSequence() -> default;
    CapabilityConfigurationSequence(other: const CapabilityConfigurationSequence&) -> delete;
    operator =(other: const CapabilityConfigurationSequence&) -> delete;

    ~CapabilityConfigurationSequence() {
        while (head != null) {
            next: CapabilityConfigurationNode! = head.next;
            head = next;
        }
        tail = null;
    }

    append(configuration: const SymmetricCipherConfiguration&) {
        node: CapabilityConfigurationNode! = new CapabilityConfigurationNode(configuration);
        if (tail == null) {
            tail = node;
            head = node;
        } else {
            tail->next = node;
            tail = tail->next;
        }
    }

    override const constIterator() : ConstIterator<SymmetricCipherConfiguration>! {
        return new CapabilityConfigurationIterator(head);
    }
}

/**
 * A key parameter descriptor witnessed for one asymmetric key family with
 * provider metadata only; no key is created. isGettable() and isSettable()
 * report whether the provider lists the parameter for reads or writes.
 */
public final struct AsymmetricKeyParameter {
    friend CryptoCapabilities;
private:
    _keyType: AsymmetricKeyType;
    _name: String;
    _type: AsymmetricKeyParameterType;
    _gettable: bool;
    _settable: bool;
    _sensitive: bool;

    AsymmetricKeyParameter(keyType: AsymmetricKeyType, name: const String&,
            valueType: AsymmetricKeyParameterType, gettable: bool, settable: bool,
            sensitive: bool)
        : _keyType(keyType), _name(name), _type(valueType), _gettable(gettable),
          _settable(settable), _sensitive(sensitive) {}
public:
    AsymmetricKeyParameter(other: const AsymmetricKeyParameter&)
        : _keyType(other._keyType), _name(other._name), _type(other._type),
          _gettable(other._gettable), _settable(other._settable),
          _sensitive(other._sensitive) {}

    const keyType() : AsymmetricKeyType { return _keyType; }
    const name() : String { return String(_name); }
    const parameterType() : AsymmetricKeyParameterType { return _type; }
    const isGettable() : bool { return _gettable; }
    const isSettable() : bool { return _settable; }
    /** True for secret key components (private exponents, primes, private scalars). */
    const isSensitive() : bool { return _sensitive; }
    /**
     * True when AsymmetricKey accessors can read the parameter: the provider lists it
     * as gettable and it is not sensitive. Sensitive parameters stay unreadable even
     * though the provider may report them as gettable.
     */
    const isReadable() : bool { return _gettable && !_sensitive; }
}

// Node-based storage: Vector<T> default-constructs then assigns elements, which is
// unsafe for this struct (no default constructor, owning String members).
private struct AsymmetricParameterNode {
public:
    value: AsymmetricKeyParameter;
    next: AsymmetricParameterNode! = null;

    AsymmetricParameterNode(parameter: const AsymmetricKeyParameter&) : value(parameter) {}
}

private class AsymmetricParameterIterator : public ConstIterator<AsymmetricKeyParameter> {
    current: const AsymmetricParameterNode*;
public:
    AsymmetricParameterIterator(first: const AsymmetricParameterNode*) : current(first) {}
    override next() : OptionalConstRef<AsymmetricKeyParameter> {
        result: OptionalConstRef<AsymmetricKeyParameter>;
        if (current != null) {
            result.set(current->value);
            current = current->next;
        }
        return result;
    }
}

private class AsymmetricParameterSequence : public Sequence<AsymmetricKeyParameter> {
    head: AsymmetricParameterNode! = null;
    tail: AsymmetricParameterNode* = null;
public:
    AsymmetricParameterSequence() -> default;
    AsymmetricParameterSequence(other: const AsymmetricParameterSequence&) -> delete;
    operator =(other: const AsymmetricParameterSequence&) -> delete;
    ~AsymmetricParameterSequence() {
        while (head != null) {
            next: AsymmetricParameterNode! = head.next;
            head = next;
        }
        tail = null;
    }
    append(parameter: const AsymmetricKeyParameter&) {
        node: AsymmetricParameterNode! = new AsymmetricParameterNode(parameter);
        if (tail == null) {
            tail = node;
            head = node;
        } else {
            tail->next = node;
            tail = tail->next;
        }
    }
    override const constIterator() : ConstIterator<AsymmetricKeyParameter>! {
        return new AsymmetricParameterIterator(head);
    }
}

/**
 * Eager, immutable snapshot of the digest and symmetric capabilities visible
 * at acquisition time. Each returned sequence owns its values independently.
 */
public final class CryptoCapabilities {
private:
    _digests: Vector<String>;
    _hmacDigests: Vector<String>;
    _hkdfConfigurations: HkdfCapabilitySequence;
    _configurations: CapabilityConfigurationSequence;
    _passwordKdfConfigurations: PasswordKdfCapabilitySequence;
    _asymmetricKeyTypes: Vector<AsymmetricKeyType>;
    _asymmetricParameters: AsymmetricParameterSequence;
    _ellipticCurves: Vector<String>;

    CryptoCapabilities() -> default;
    CryptoCapabilities(other: const CryptoCapabilities&) -> delete;
    operator =(other: const CryptoCapabilities&) -> delete;

public:
    static snapshot() : CryptoCapabilities! throws(CryptoException) {
        result: CryptoCapabilities! = new CryptoCapabilities();
        digests: NativeDigestCapabilities* = null;
        hmacDigests: NativeDigestCapabilities* = null;
        hkdf: NativeDigestCapabilities* = null;
        symmetric: NativeSymmetricCapabilities* = null;
        passwordKdf: NativePasswordKdfCapabilities* = null;
        asymmetric: NativeAsymmetricCapabilities* = null;
        try {
            status: int = 0;
            digests = __k_cap_digest_new(&status);
            if (status != 0 || digests == null) throw CryptoOperationException();
            status = 0;
            hmacDigests = __k_cap_hmac_digest_new(&status);
            if (status != 0 || hmacDigests == null) throw CryptoOperationException();
            status = 0;
            hkdf = __k_cap_hkdf_new(&status);
            if (status != 0 || hkdf == null) throw CryptoOperationException();
            status = 0;
            symmetric = __k_cap_symmetric_new(&status);
            if (status != 0 || symmetric == null) throw CryptoOperationException();
            status = 0;
            passwordKdf = __k_cap_pwkdf_new(&status);
            if (status != 0 || passwordKdf == null) throw CryptoOperationException();
            status = 0;
            asymmetric = __k_cap_asym_new(&status);
            if (status != 0 || asymmetric == null) throw CryptoOperationException();

            count: unsigned int = __k_cap_digest_count(digests);
            i: unsigned int = 0u;
            while (i < count) {
                name: String = capabilityDigestName(digests, i);
                capabilityAppendUnique(result._digests, name);
                ++i;
            }

            count = __k_cap_digest_count(hmacDigests);
            i = 0u;
            while (i < count) {
                name: String = capabilityDigestName(hmacDigests, i);
                capabilityAppendUnique(result._hmacDigests, name);
                ++i;
            }

            count = __k_cap_digest_count(hkdf);
            i = 0u;
            while (i < count) {
                name: String = capabilityDigestName(hkdf, i);
                size: unsigned int = __k_cap_hkdf_hash_size(hkdf, i);
                modes: unsigned int = __k_cap_hkdf_modes(hkdf, i);
                configuration: HkdfConfiguration = HkdfConfiguration(name, size,
                    (modes & 1u) != 0u, (modes & 2u) != 0u, (modes & 4u) != 0u);
                result._hkdfConfigurations.append(configuration);
                ++i;
            }

            count = __k_cap_symmetric_count(symmetric);
            i = 0u;
            while (i < count) {
                algorithm: String = capabilitySymmetricName(symmetric, i, 0);
                mode: String = capabilitySymmetricName(symmetric, i, 1);
                padding: String = capabilitySymmetricName(symmetric, i, 2);
                keyBits: unsigned int = __k_cap_symmetric_value(symmetric, i, 0);
                nonceSize: unsigned int = __k_cap_symmetric_value(symmetric, i, 1);
                tagSize: unsigned int = __k_cap_symmetric_value(symmetric, i, 2);
                configuration: SymmetricCipherConfiguration = SymmetricCipherConfiguration(
                    algorithm, keyBits, mode, nonceSize, tagSize, padding);
                result._configurations.append(configuration);
                ++i;
            }

            count = __k_cap_pwkdf_count(passwordKdf);
            i = 0u;
            while (i < count) {
                kind: int = __k_cap_pwkdf_kind(passwordKdf, i);
                algorithm: PasswordKdfAlgorithm = PasswordKdfAlgorithm::Pbkdf2;
                if (kind == 1) algorithm = PasswordKdfAlgorithm::Argon2id;
                else if (kind == 2) algorithm = PasswordKdfAlgorithm::Scrypt;
                validation: Pbkdf2Validation = Pbkdf2Validation::Standard;
                if (__k_cap_pwkdf_compatibility(passwordKdf, i) != 0)
                    validation = Pbkdf2Validation::Compatibility;
                digestSize: unsigned int = __k_cap_pwkdf_digest_size(passwordKdf, i);
                digestBytes: unsigned byte[]! = new unsigned byte[digestSize + 1u];
                __k_cap_pwkdf_digest_copy(passwordKdf, i, &digestBytes[0u]);
                digest: String = String(digestBytes);
                configuration: PasswordKdfConfiguration = PasswordKdfConfiguration(
                    algorithm, digest, __k_cap_pwkdf_version(passwordKdf, i), validation);
                result._passwordKdfConfigurations.append(configuration);
                ++i;
            }

            count = __k_cap_asym_type_count(asymmetric);
            i = 0u;
            while (i < count) {
                keyType: AsymmetricKeyType = capabilityAsymmetricKeyType(
                    __k_cap_asym_type_kind(asymmetric, i));
                result._asymmetricKeyTypes.append(keyType);
                ++i;
            }

            count = __k_cap_asym_param_count(asymmetric);
            i = 0u;
            while (i < count) {
                keyType: AsymmetricKeyType = capabilityAsymmetricKeyType(
                    __k_cap_asym_param_kind(asymmetric, i));
                name: String = capabilityAsymmetricParamName(asymmetric, i);
                valueType: AsymmetricKeyParameterType = capabilityAsymmetricParamType(
                    __k_cap_asym_param_type(asymmetric, i));
                flags: unsigned int = __k_cap_asym_param_flags(asymmetric, i);
                descriptor: AsymmetricKeyParameter = AsymmetricKeyParameter(keyType, name,
                    valueType, (flags & 1u) != 0u, (flags & 2u) != 0u, (flags & 4u) != 0u);
                result._asymmetricParameters.append(descriptor);
                ++i;
            }

            count = __k_cap_asym_curve_count(asymmetric);
            i = 0u;
            while (i < count) {
                name: String = capabilityAsymmetricCurveName(asymmetric, i);
                capabilityAppendUnique(result._ellipticCurves, name);
                ++i;
            }
            return result;
        } finally {
            if (asymmetric != null) __k_cap_asym_free(asymmetric);
            if (passwordKdf != null) __k_cap_pwkdf_free(passwordKdf);
            if (symmetric != null) __k_cap_symmetric_free(symmetric);
            if (hkdf != null) __k_cap_digest_free(hkdf);
            if (hmacDigests != null) __k_cap_digest_free(hmacDigests);
            if (digests != null) __k_cap_digest_free(digests);
        }
    }

    const digestAlgorithms() : Sequence<MessageDigestAlgorithm>! {
        result: Vector<String>! = new Vector<String>();
        i: unsigned int = 0u;
        while (i < _digests.size()) {
            result.append(_digests[i]);
            ++i;
        }
        return result;
    }

    /**
     * Digest names witnessed with HMAC and a fixed 32-byte non-secret key.
     * Provider settings can change, and other keys may have different limits.
     * The returned sequence owns its values independently of this snapshot.
     */
    const hmacDigestAlgorithms() : Sequence<MessageDigestAlgorithm>! {
        result: Vector<String>! = new Vector<String>();
        i: unsigned int = 0u;
        while (i < _hmacDigests.size()) {
            result.append(_hmacDigests[i]);
            ++i;
        }
        return result;
    }

    /**
     * Fixed-output digest names with at least one witnessed HKDF mode.
     * Returned values are independent of this snapshot.
     */
    const hkdfDigestAlgorithms() : Sequence<MessageDigestAlgorithm>! {
        result: Vector<String>! = new Vector<String>();
        it: ConstIterator<HkdfConfiguration>! = _hkdfConfigurations.constIterator();
        current: OptionalConstRef<HkdfConfiguration> = it.next();
        while (current.hasValue()) {
            name: String = current.get().algorithm();
            capabilityAppendUnique(result, name);
            current = it.next();
        }
        return result;
    }

    /** Independently owned configurations witnessed at snapshot acquisition. */
    const hkdfConfigurations() : Sequence<HkdfConfiguration>! {
        result: HkdfCapabilitySequence! = new HkdfCapabilitySequence();
        it: ConstIterator<HkdfConfiguration>! = _hkdfConfigurations.constIterator();
        current: OptionalConstRef<HkdfConfiguration> = it.next();
        while (current.hasValue()) {
            result.append(current.get());
            current = it.next();
        }
        return result;
    }

    /**
     * Independently owned password KDF configurations witnessed at snapshot
     * acquisition with low-cost probes (PBKDF2 SHA-256 and SHA-512 Standard,
     * PBKDF2 SHA-1 Compatibility, scrypt, and Argon2id when available).
     */
    const passwordKdfConfigurations() : Sequence<PasswordKdfConfiguration>! {
        result: PasswordKdfCapabilitySequence! = new PasswordKdfCapabilitySequence();
        it: ConstIterator<PasswordKdfConfiguration>! = _passwordKdfConfigurations.constIterator();
        current: OptionalConstRef<PasswordKdfConfiguration> = it.next();
        while (current.hasValue()) {
            result.append(current.get());
            current = it.next();
        }
        return result;
    }

    const symmetricAlgorithms() : Sequence<SymmetricAlgorithm>! {
        result: Vector<String>! = new Vector<String>();
        it: ConstIterator<SymmetricCipherConfiguration>! = _configurations.constIterator();
        current: OptionalConstRef<SymmetricCipherConfiguration> = it.next();
        while (current.hasValue()) {
            name: String = current.get().algorithm();
            capabilityAppendUnique(result, name);
            current = it.next();
        }
        return result;
    }

    const symmetricModes() : Sequence<SymmetricMode>! {
        result: Vector<String>! = new Vector<String>();
        it: ConstIterator<SymmetricCipherConfiguration>! = _configurations.constIterator();
        current: OptionalConstRef<SymmetricCipherConfiguration> = it.next();
        while (current.hasValue()) {
            name: String = current.get().mode();
            capabilityAppendUnique(result, name);
            current = it.next();
        }
        return result;
    }

    const symmetricModes(algorithm: const SymmetricAlgorithm&, keyBits: unsigned int)
            : Sequence<SymmetricMode>! {
        result: Vector<String>! = new Vector<String>();
        it: ConstIterator<SymmetricCipherConfiguration>! = _configurations.constIterator();
        current: OptionalConstRef<SymmetricCipherConfiguration> = it.next();
        while (current.hasValue()) {
            configuration: const SymmetricCipherConfiguration& = current.get();
            if (configuration.algorithm() == algorithm && configuration.keyBits() == keyBits) {
                name: String = configuration.mode();
                capabilityAppendUnique(result, name);
            }
            current = it.next();
        }
        return result;
    }

    const symmetricPaddings() : Sequence<SymmetricPadding>! {
        result: Vector<String>! = new Vector<String>();
        it: ConstIterator<SymmetricCipherConfiguration>! = _configurations.constIterator();
        current: OptionalConstRef<SymmetricCipherConfiguration> = it.next();
        while (current.hasValue()) {
            name: String = current.get().padding();
            capabilityAppendUnique(result, name);
            current = it.next();
        }
        return result;
    }

    const symmetricPaddings(algorithm: const SymmetricAlgorithm&, keyBits: unsigned int,
            mode: const SymmetricMode&) : Sequence<SymmetricPadding>! {
        result: Vector<String>! = new Vector<String>();
        it: ConstIterator<SymmetricCipherConfiguration>! = _configurations.constIterator();
        current: OptionalConstRef<SymmetricCipherConfiguration> = it.next();
        while (current.hasValue()) {
            configuration: const SymmetricCipherConfiguration& = current.get();
            if (configuration.algorithm() == algorithm && configuration.keyBits() == keyBits &&
                    configuration.mode() == mode) {
                name: String = configuration.padding();
                capabilityAppendUnique(result, name);
            }
            current = it.next();
        }
        return result;
    }

    /** Asymmetric key families whose providers were witnessed by discovery. */
    const asymmetricKeyTypes() : Sequence<AsymmetricKeyType>! {
        result: Vector<AsymmetricKeyType>! = new Vector<AsymmetricKeyType>();
        i: unsigned int = 0u;
        while (i < _asymmetricKeyTypes.size()) {
            result.append(_asymmetricKeyTypes[i]);
            ++i;
        }
        return result;
    }

    /**
     * Parameter descriptors reported by the provider for one asymmetric key
     * family, in provider order. Empty when the family is unavailable. The
     * returned sequence owns its descriptors independently of this snapshot.
     */
    const asymmetricKeyParameters(keyType: AsymmetricKeyType)
            : Sequence<AsymmetricKeyParameter>! {
        result: AsymmetricParameterSequence! = new AsymmetricParameterSequence();
        it: ConstIterator<AsymmetricKeyParameter>! = _asymmetricParameters.constIterator();
        current: OptionalConstRef<AsymmetricKeyParameter> = it.next();
        while (current.hasValue()) {
            if (current.get().keyType() == keyType) result.append(current.get());
            current = it.next();
        }
        return result;
    }

    /**
     * Named elliptic curves witnessed for EC keys with parameter-only probes. These
     * are exactly the curves EcKeyPair::generate() accepts, from the curated list
     * P-256, P-384, P-521, secp256k1, brainpoolP256r1, brainpoolP384r1 and
     * brainpoolP512r1 that the active providers serve.
     */
    const ellipticCurves() : Sequence<EllipticCurve>! {
        result: Vector<String>! = new Vector<String>();
        i: unsigned int = 0u;
        while (i < _ellipticCurves.size()) {
            result.append(_ellipticCurves[i]);
            ++i;
        }
        return result;
    }

    /**
     * Curves usable with one asymmetric key family. EC returns ellipticCurves().
     * X25519, X448, Ed25519 and Ed448 return their own name when available.
     * RSA and unavailable families return an empty sequence.
     */
    const asymmetricCurves(keyType: AsymmetricKeyType) : Sequence<EllipticCurve>! {
        result: Vector<String>! = new Vector<String>();
        if (keyType == AsymmetricKeyType::Ec) {
            i: unsigned int = 0u;
            while (i < _ellipticCurves.size()) {
                result.append(_ellipticCurves[i]);
                ++i;
            }
        } else if (keyType != AsymmetricKeyType::Rsa &&
                capabilityHasKeyType(_asymmetricKeyTypes, keyType)) {
            result.append(capabilityAsymmetricKeyTypeName(keyType));
        }
        return result;
    }

    const symmetricConfigurations() : Sequence<SymmetricCipherConfiguration>! {
        result: CapabilityConfigurationSequence! = new CapabilityConfigurationSequence();
        it: ConstIterator<SymmetricCipherConfiguration>! = _configurations.constIterator();
        current: OptionalConstRef<SymmetricCipherConfiguration> = it.next();
        while (current.hasValue()) {
            result.append(current.get());
            current = it.next();
        }
        return result;
    }
}
