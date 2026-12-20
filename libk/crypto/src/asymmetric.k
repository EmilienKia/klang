/*
 * K Language standard library -- owned asymmetric keys and keypair generation
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

private struct NativeAsymmetricKey {}

/** Thrown when the active providers cannot serve a requested key family or curve. */
public class CryptoUnsupportedException : public CryptoException {
public:
    CryptoUnsupportedException() : CryptoException(606) {}
}

@ffi::Extern("C") private __k_asym_free(key: NativeAsymmetricKey*);
@ffi::Extern("C") private __k_asym_share(key: NativeAsymmetricKey*) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_asym_last_error() : unsigned long;
@ffi::Extern("C") private __k_asym_generate(kind: int, bits: unsigned int,
    curve: const unsigned byte*, status: int*) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_asym_public_new(key: NativeAsymmetricKey*, status: int*) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_asym_param_size(key: NativeAsymmetricKey*,
    name: const unsigned byte*, type: int) : long;
@ffi::Extern("C") private __k_asym_param_copy(key: NativeAsymmetricKey*,
    name: const unsigned byte*, type: int, out: unsigned byte*, size: unsigned int) : int;
@ffi::Extern("C") private __k_asym_param_integer(key: NativeAsymmetricKey*,
    name: const unsigned byte*, out: long*) : int;
@ffi::Extern("C") private __k_asym_rsa_oaep_size(key: NativeAsymmetricKey*) : unsigned int;
@ffi::Extern("C") private __k_asym_rsa_oaep(encrypt: int, key: NativeAsymmetricKey*,
    input: const unsigned byte*, inputSize: unsigned int, output: unsigned byte*,
    outputCapacity: unsigned int, status: int*) : unsigned int;
@ffi::Extern("C") private __k_asym_sig_size(mode: int, key: NativeAsymmetricKey*) : unsigned int;
@ffi::Extern("C") private __k_asym_sign(mode: int, key: NativeAsymmetricKey*,
    digest: const unsigned byte*, input: const unsigned byte*, inputSize: unsigned int,
    output: unsigned byte*, outputCapacity: unsigned int, status: int*) : unsigned int;
@ffi::Extern("C") private __k_asym_verify(mode: int, key: NativeAsymmetricKey*,
    digest: const unsigned byte*, input: const unsigned byte*, inputSize: unsigned int,
    signature: const unsigned byte*, signatureSize: unsigned int, status: int*) : int;

@ffi::Extern("C") private __k_asym_agree(key: NativeAsymmetricKey*, peer: NativeAsymmetricKey*,
    output: unsigned byte*, outputCapacity: unsigned int, status: int*) : unsigned int;
@ffi::Extern("C") private __k_asym_clear(data: unsigned byte*, length: unsigned int);

/**
 * Code of the most recent error on the calling thread's OpenSSL error queue,
 * or 0 when it is empty. The queue is not consumed. Failed key operations leave
 * their provider errors queued; successful ones leave the queue as they found it.
 */
asymmetricProviderError() : unsigned long {
    return __k_asym_last_error();
}

private asymmetricKindOf(keyType: AsymmetricKeyType) : int {
    if (keyType == AsymmetricKeyType::Rsa) return 1;
    if (keyType == AsymmetricKeyType::Ec) return 2;
    if (keyType == AsymmetricKeyType::X25519) return 3;
    if (keyType == AsymmetricKeyType::X448) return 4;
    if (keyType == AsymmetricKeyType::Ed25519) return 5;
    return 6;
}

private asymmetricHasNul(encoded: const unsigned byte[]) : bool {
    i: unsigned int = 0u;
    while (i + 1u < encoded.size) {
        if (encoded[i] == 0) return true;
        ++i;
    }
    return false;
}

/** Throws CryptoUnsupportedException when the provider cannot serve the key type or curve. */
private asymmetricGenerate(keyType: AsymmetricKeyType, bits: unsigned int, curve: const String&)
        : NativeAsymmetricKey* throws(CryptoException) {
    encoded: unsigned byte[]! = curve.toUtf8();
    native: NativeAsymmetricKey* = null;
    status: int = 0;
    try {
        if (asymmetricHasNul(encoded)) throw CryptoInvalidInputException();
        native = __k_asym_generate(asymmetricKindOf(keyType), bits, &encoded[0u], &status);
    } finally {
        delete encoded;
    }
    if (status == 1) throw CryptoUnsupportedException();
    if (status == -1) throw CryptoInvalidInputException();
    if (status != 0 || native == null) throw CryptoOperationException();
    return native;
}

private asymmetricPublicOf(native: NativeAsymmetricKey*)
        : NativeAsymmetricKey* throws(CryptoException) {
    status: int = 0;
    result: NativeAsymmetricKey* = __k_asym_public_new(native, &status);
    if (status == 1) return null;
    if (status != 0 || result == null) throw CryptoOperationException();
    return result;
}

private asymmetricIntegerParameter(native: NativeAsymmetricKey*, name: const String&)
        : long throws(CryptoException) {
    encoded: unsigned byte[]! = name.toUtf8();
    try {
        if (asymmetricHasNul(encoded)) throw CryptoInvalidInputException();
        value: long = 0;
        status: int = __k_asym_param_integer(native, &encoded[0u], &value);
        if (status == -1) throw CryptoInvalidInputException();
        if (status != 0) throw CryptoOperationException();
        return value;
    } finally {
        delete encoded;
    }
}

/** type: 2 unsigned integer, 3 UTF-8 (terminator included in the result), 4 octets. */
private asymmetricBytesParameter(native: NativeAsymmetricKey*, name: const String&, type: int)
        : unsigned byte[]! throws(CryptoException) {
    encoded: unsigned byte[]! = name.toUtf8();
    try {
        if (asymmetricHasNul(encoded)) throw CryptoInvalidInputException();
        size: long = __k_asym_param_size(native, &encoded[0u], type);
        if (size == -1) throw CryptoInvalidInputException();
        if (size < 0 || size > 0x7FFFFFF0) throw CryptoOperationException();
        count: unsigned int = (unsigned int) size;
        capacity: unsigned int = count;
        if (type == 3) capacity = count + 1u;
        result: unsigned byte[]! = new unsigned byte[capacity];
        ptr: unsigned byte* = null;
        if (capacity != 0u) ptr = &result[0u];
        if (__k_asym_param_copy(native, &encoded[0u], type, ptr, count) != 0) {
            delete result;
            throw CryptoOperationException();
        }
        return result;
    } finally {
        delete encoded;
    }
}

private asymmetricUtf8Parameter(native: NativeAsymmetricKey*, name: const String&)
        : String throws(CryptoException) {
    bytes: unsigned byte[]! = asymmetricBytesParameter(native, name, 3);
    return String(bytes);
}

private asymmetricCurveName(native: NativeAsymmetricKey*) : EllipticCurve throws(CryptoException) {
    group: String = asymmetricUtf8Parameter(native, String("group"));
    if (group == String("prime256v1") || group == String("secp256r1")) return String("P-256");
    if (group == String("secp384r1")) return String("P-384");
    if (group == String("secp521r1")) return String("P-521");
    return group;
}

/**
 * Owned public key handle. Holds a provider key; copies are not allowed.
 * Secret components are never readable through the generic parameter accessors.
 */
public class OwnedPublicKey : public PublicKey {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
    friend RsaOaep;
    friend EdDsa;
    friend Ecdsa;
    friend RsaPss;
    friend RsaPkcs1;
    friend KeyAgreement;
protected:
    _native: NativeAsymmetricKey*;
    _type: AsymmetricKeyType;

    OwnedPublicKey(native: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : _native(native), _type(keyType) {}
    OwnedPublicKey(other: const OwnedPublicKey&) -> delete;
    operator =(other: const OwnedPublicKey&) -> delete;
public:
    ~OwnedPublicKey() {
        __k_asym_free(_native);
        _native = null;
    }

    override const keyType() : AsymmetricKeyType { return _type; }
    override const integerParameter(name: const String&) : long throws(CryptoException) {
        return asymmetricIntegerParameter(_native, name);
    }
    override const unsignedIntegerParameter(name: const String&) : unsigned byte[]! throws(CryptoException) {
        return asymmetricBytesParameter(_native, name, 2);
    }
    override const utf8Parameter(name: const String&) : String throws(CryptoException) {
        return asymmetricUtf8Parameter(_native, name);
    }
    override const octetParameter(name: const String&) : unsigned byte[]! throws(CryptoException) {
        return asymmetricBytesParameter(_native, name, 4);
    }
}

/** Owned private key handle; secret material is never exposed by this API. */
public class OwnedPrivateKey : public PrivateKey {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
    friend RsaOaep;
    friend EdDsa;
    friend Ecdsa;
    friend RsaPss;
    friend RsaPkcs1;
    friend KeyAgreement;
protected:
    _native: NativeAsymmetricKey*;
    _type: AsymmetricKeyType;

    OwnedPrivateKey(native: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : _native(native), _type(keyType) {}
    OwnedPrivateKey(other: const OwnedPrivateKey&) -> delete;
    operator =(other: const OwnedPrivateKey&) -> delete;
public:
    ~OwnedPrivateKey() {
        __k_asym_free(_native);
        _native = null;
    }

    override const keyType() : AsymmetricKeyType { return _type; }
    override const integerParameter(name: const String&) : long throws(CryptoException) {
        return asymmetricIntegerParameter(_native, name);
    }
    override const unsignedIntegerParameter(name: const String&) : unsigned byte[]! throws(CryptoException) {
        return asymmetricBytesParameter(_native, name, 2);
    }
    override const utf8Parameter(name: const String&) : String throws(CryptoException) {
        return asymmetricUtf8Parameter(_native, name);
    }
    override const octetParameter(name: const String&) : unsigned byte[]! throws(CryptoException) {
        return asymmetricBytesParameter(_native, name, 4);
    }
}

/** Public part of an RSA keypair. */
public final class RsaPublicKey : public OwnedPublicKey {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
    friend RsaPrivateKey;
    friend RsaKeyPair;
private:
    RsaPublicKey(native: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : OwnedPublicKey(native, keyType) {}
public:
    /** Modulus size in bits. */
    const modulusBits() : unsigned int throws(CryptoException) {
        return (unsigned int) integerParameter(String("bits"));
    }
    /** Big-endian modulus magnitude. */
    const modulus() : unsigned byte[]! throws(CryptoException) {
        return unsignedIntegerParameter(String("n"));
    }
    /** Big-endian public exponent magnitude. */
    const publicExponent() : unsigned byte[]! throws(CryptoException) {
        return unsignedIntegerParameter(String("e"));
    }
}

/** Private key of a Rsa keypair. */
public final class RsaPrivateKey : public OwnedPrivateKey {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
    friend RsaKeyPair;
private:
    RsaPrivateKey(native: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : OwnedPrivateKey(native, keyType) {}
public:
    /** Modulus size in bits. */
    const modulusBits() : unsigned int throws(CryptoException) {
        return (unsigned int) integerParameter(String("bits"));
    }

    /** Extracts the public key; returns null when the provider does not permit it. */
    const publicKey() : RsaPublicKey! throws(CryptoException) {
        pubNative: NativeAsymmetricKey* = asymmetricPublicOf(_native);
        if (pubNative == null) return null;
        return new RsaPublicKey(pubNative, _type);
    }
}

/** A generated Rsa keypair; each accessor returns a new independent owner. */
public final class RsaKeyPair : public AsymmetricKeyPair {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
private:
    _native: NativeAsymmetricKey*;
    _public: NativeAsymmetricKey*;
    _type: AsymmetricKeyType;

    RsaKeyPair(native: NativeAsymmetricKey*, pubNative: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : _native(native), _public(pubNative), _type(keyType) {}
    RsaKeyPair(other: const RsaKeyPair&) -> delete;
    operator =(other: const RsaKeyPair&) -> delete;

    static _make(keyType: AsymmetricKeyType, bits: unsigned int, curve: const String&)
            : RsaKeyPair! throws(CryptoException) {
        native: NativeAsymmetricKey* = asymmetricGenerate(keyType, bits, curve);
        pubNative: NativeAsymmetricKey* = null;
        transferred: bool = false;
        try {
            // The public handle must be genuinely public-only; no fallback to the private one.
            pubNative = asymmetricPublicOf(native);
            if (pubNative == null) throw CryptoOperationException();
            result: RsaKeyPair! = new RsaKeyPair(native, pubNative, keyType);
            transferred = true;
            return result;
        } finally {
            if (!transferred) {
                __k_asym_free(pubNative);
                __k_asym_free(native);
            }
        }
    }
public:
    ~RsaKeyPair() {
        __k_asym_free(_public);
        _public = null;
        __k_asym_free(_native);
        _native = null;
    }

    /** Generates an RSA keypair with public exponent 65537. bits: multiple of 8 in [2048, 16384]. */
    static generate(bits: unsigned int) : RsaKeyPair! throws(CryptoException) {
        return _make(AsymmetricKeyType::Rsa, bits, String(""));
    }
    /** Generates a 3072-bit RSA keypair. */
    static generate() : RsaKeyPair! throws(CryptoException) { return generate(3072u); }

    override const keyType() : AsymmetricKeyType { return _type; }

    /** A new owner of the private key. */
    const privateKey() : RsaPrivateKey! throws(CryptoException) {
        shared: NativeAsymmetricKey* = __k_asym_share(_native);
        if (shared == null) throw CryptoOperationException();
        return new RsaPrivateKey(shared, _type);
    }

    /** A new owner of the public-only key extracted at generation time. */
    const publicKey() : RsaPublicKey! throws(CryptoException) {
        pubNative: NativeAsymmetricKey* = __k_asym_share(_public);
        if (pubNative == null) throw CryptoOperationException();
        return new RsaPublicKey(pubNative, _type);
    }

    override const asymmetricPrivateKey() : PrivateKey! throws(CryptoException) {
        return privateKey();
    }
    override const asymmetricPublicKey() : PublicKey! throws(CryptoException) {
        return publicKey();
    }
}

/**
 * RSA-OAEP encryption (EVP provider API; raw RSA and PKCS#1 v1.5 are not offered).
 * The OAEP digest and the MGF1 digest are both SHA-256 and the label is empty.
 * Encryption takes an RsaPublicKey and decryption an RsaPrivateKey, so a key
 * of the wrong role is rejected by the type system; the bridge also rejects a
 * private handle for encryption and a public-only handle for decryption.
 * Calls are stateless and the keys are only read.
 */
public final class RsaOaep {
private:
    static _run(encrypt: int, native: NativeAsymmetricKey*, data: const unsigned byte[])
            : unsigned byte[]! throws(CryptoException) {
        capacity: unsigned int = __k_asym_rsa_oaep_size(native);
        if (capacity == 0u) throw CryptoInvalidInputException();
        input: const unsigned byte* = null;
        if (data.size != 0u) input = &data[0u];
        output: unsigned byte[]! = new unsigned byte[capacity];
        status: int = 0;
        count: unsigned int = __k_asym_rsa_oaep(encrypt, native, input, data.size,
                                                &output[0u], capacity, &status);
        if (status == -1) {
            delete output;
            throw CryptoInvalidInputException();
        }
        if (status != 0) {
            delete output;
            throw CryptoOperationException();
        }
        result: unsigned byte[]! = new unsigned byte[count];
        i: unsigned int = 0u;
        while (i < count) {
            result[i] = output[i];
            ++i;
        }
        delete output;
        return result;
    }
public:
    /** Largest plaintext size for the key: modulus bytes - 66. Throws when the key cannot hold OAEP-SHA-256. */
    static maxPlaintextSize(key: const RsaPublicKey&) : unsigned int throws(CryptoException) {
        size: unsigned int = __k_asym_rsa_oaep_size(key._native);
        if (size < 67u) throw CryptoInvalidInputException();
        return size - 66u;
    }

    /**
     * Encrypts data (possibly empty, at most maxPlaintextSize bytes). Output is
     * randomized: the size is the modulus size and equal plaintexts differ.
     * Throws CryptoInvalidInputException when data is too long.
     */
    static encrypt(key: const RsaPublicKey&, data: const unsigned byte[])
            : unsigned byte[]! throws(CryptoException) {
        return _run(1, key._native, data);
    }

    /**
     * Decrypts a ciphertext of exactly the modulus size. A wrong key, corrupted
     * data or invalid padding throws CryptoOperationException without further
     * detail; a ciphertext of the wrong size throws CryptoInvalidInputException.
     */
    static decrypt(key: const RsaPrivateKey&, data: const unsigned byte[])
            : unsigned byte[]! throws(CryptoException) {
        return _run(0, key._native, data);
    }
}

/** Public part of a named-curve EC keypair. */
public final class EcPublicKey : public OwnedPublicKey {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
    friend EcPrivateKey;
    friend EcKeyPair;
private:
    EcPublicKey(native: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : OwnedPublicKey(native, keyType) {}
public:
    /** Named curve, for example "P-256", "P-384", "P-521" or "secp256k1". */
    const curve() : EllipticCurve throws(CryptoException) {
        return asymmetricCurveName(_native);
    }
    /** Encoded public point (uncompressed form). */
    const point() : unsigned byte[]! throws(CryptoException) {
        return octetParameter(String("pub"));
    }
}

/** Private key of a Ec keypair. */
public final class EcPrivateKey : public OwnedPrivateKey {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
    friend EcKeyPair;
private:
    EcPrivateKey(native: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : OwnedPrivateKey(native, keyType) {}
public:
    /** Named curve, for example "P-256", "P-384", "P-521" or "secp256k1". */
    const curve() : EllipticCurve throws(CryptoException) {
        return asymmetricCurveName(_native);
    }

    /** Extracts the public key; returns null when the provider does not permit it. */
    const publicKey() : EcPublicKey! throws(CryptoException) {
        pubNative: NativeAsymmetricKey* = asymmetricPublicOf(_native);
        if (pubNative == null) return null;
        return new EcPublicKey(pubNative, _type);
    }
}

/** A generated Ec keypair; each accessor returns a new independent owner. */
public final class EcKeyPair : public AsymmetricKeyPair {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
private:
    _native: NativeAsymmetricKey*;
    _public: NativeAsymmetricKey*;
    _type: AsymmetricKeyType;

    EcKeyPair(native: NativeAsymmetricKey*, pubNative: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : _native(native), _public(pubNative), _type(keyType) {}
    EcKeyPair(other: const EcKeyPair&) -> delete;
    operator =(other: const EcKeyPair&) -> delete;

    static _make(keyType: AsymmetricKeyType, bits: unsigned int, curve: const String&)
            : EcKeyPair! throws(CryptoException) {
        native: NativeAsymmetricKey* = asymmetricGenerate(keyType, bits, curve);
        pubNative: NativeAsymmetricKey* = null;
        transferred: bool = false;
        try {
            // The public handle must be genuinely public-only; no fallback to the private one.
            pubNative = asymmetricPublicOf(native);
            if (pubNative == null) throw CryptoOperationException();
            result: EcKeyPair! = new EcKeyPair(native, pubNative, keyType);
            transferred = true;
            return result;
        } finally {
            if (!transferred) {
                __k_asym_free(pubNative);
                __k_asym_free(native);
            }
        }
    }
public:
    ~EcKeyPair() {
        __k_asym_free(_public);
        _public = null;
        __k_asym_free(_native);
        _native = null;
    }

    /** Generates an EC keypair on a curve listed by CryptoCapabilities::ellipticCurves() (P-256, P-384, P-521, secp256k1, brainpoolP256r1/384r1/512r1); other names are rejected, and a curve the active provider lacks throws CryptoUnsupportedException. */
    static generate(curve: const EllipticCurve&) : EcKeyPair! throws(CryptoException) {
        return _make(AsymmetricKeyType::Ec, 0u, curve);
    }
    static P256() : EcKeyPair! throws(CryptoException) { return generate(String("P-256")); }
    static P384() : EcKeyPair! throws(CryptoException) { return generate(String("P-384")); }
    static P521() : EcKeyPair! throws(CryptoException) { return generate(String("P-521")); }

    override const keyType() : AsymmetricKeyType { return _type; }

    /** A new owner of the private key. */
    const privateKey() : EcPrivateKey! throws(CryptoException) {
        shared: NativeAsymmetricKey* = __k_asym_share(_native);
        if (shared == null) throw CryptoOperationException();
        return new EcPrivateKey(shared, _type);
    }

    /** A new owner of the public-only key extracted at generation time. */
    const publicKey() : EcPublicKey! throws(CryptoException) {
        pubNative: NativeAsymmetricKey* = __k_asym_share(_public);
        if (pubNative == null) throw CryptoOperationException();
        return new EcPublicKey(pubNative, _type);
    }

    override const asymmetricPrivateKey() : PrivateKey! throws(CryptoException) {
        return privateKey();
    }
    override const asymmetricPublicKey() : PublicKey! throws(CryptoException) {
        return publicKey();
    }
}

/** Public part of an Ed25519 or Ed448 keypair. */
public final class EdPublicKey : public OwnedPublicKey {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
    friend EdPrivateKey;
    friend EdKeyPair;
private:
    EdPublicKey(native: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : OwnedPublicKey(native, keyType) {}
public:
    /** Raw encoded public key bytes. */
    const encoded() : unsigned byte[]! throws(CryptoException) {
        return octetParameter(String("pub"));
    }
}

/** Private key of a Ed keypair. */
public final class EdPrivateKey : public OwnedPrivateKey {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
    friend EdKeyPair;
private:
    EdPrivateKey(native: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : OwnedPrivateKey(native, keyType) {}
public:

    /** Extracts the public key; returns null when the provider does not permit it. */
    const publicKey() : EdPublicKey! throws(CryptoException) {
        pubNative: NativeAsymmetricKey* = asymmetricPublicOf(_native);
        if (pubNative == null) return null;
        return new EdPublicKey(pubNative, _type);
    }
}

/** A generated Ed keypair; each accessor returns a new independent owner. */
public final class EdKeyPair : public AsymmetricKeyPair {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
private:
    _native: NativeAsymmetricKey*;
    _public: NativeAsymmetricKey*;
    _type: AsymmetricKeyType;

    EdKeyPair(native: NativeAsymmetricKey*, pubNative: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : _native(native), _public(pubNative), _type(keyType) {}
    EdKeyPair(other: const EdKeyPair&) -> delete;
    operator =(other: const EdKeyPair&) -> delete;

    static _make(keyType: AsymmetricKeyType, bits: unsigned int, curve: const String&)
            : EdKeyPair! throws(CryptoException) {
        native: NativeAsymmetricKey* = asymmetricGenerate(keyType, bits, curve);
        pubNative: NativeAsymmetricKey* = null;
        transferred: bool = false;
        try {
            // The public handle must be genuinely public-only; no fallback to the private one.
            pubNative = asymmetricPublicOf(native);
            if (pubNative == null) throw CryptoOperationException();
            result: EdKeyPair! = new EdKeyPair(native, pubNative, keyType);
            transferred = true;
            return result;
        } finally {
            if (!transferred) {
                __k_asym_free(pubNative);
                __k_asym_free(native);
            }
        }
    }
public:
    ~EdKeyPair() {
        __k_asym_free(_public);
        _public = null;
        __k_asym_free(_native);
        _native = null;
    }

    static ed25519() : EdKeyPair! throws(CryptoException) {
        return _make(AsymmetricKeyType::Ed25519, 0u, String(""));
    }
    static ed448() : EdKeyPair! throws(CryptoException) {
        return _make(AsymmetricKeyType::Ed448, 0u, String(""));
    }

    override const keyType() : AsymmetricKeyType { return _type; }

    /** A new owner of the private key. */
    const privateKey() : EdPrivateKey! throws(CryptoException) {
        shared: NativeAsymmetricKey* = __k_asym_share(_native);
        if (shared == null) throw CryptoOperationException();
        return new EdPrivateKey(shared, _type);
    }

    /** A new owner of the public-only key extracted at generation time. */
    const publicKey() : EdPublicKey! throws(CryptoException) {
        pubNative: NativeAsymmetricKey* = __k_asym_share(_public);
        if (pubNative == null) throw CryptoOperationException();
        return new EdPublicKey(pubNative, _type);
    }

    override const asymmetricPrivateKey() : PrivateKey! throws(CryptoException) {
        return privateKey();
    }
    override const asymmetricPublicKey() : PublicKey! throws(CryptoException) {
        return publicKey();
    }
}

/** Public part of an X25519 or X448 keypair. */
public final class XPublicKey : public OwnedPublicKey {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
    friend XPrivateKey;
    friend XKeyPair;
private:
    XPublicKey(native: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : OwnedPublicKey(native, keyType) {}
public:
    /** Raw encoded public key bytes. */
    const encoded() : unsigned byte[]! throws(CryptoException) {
        return octetParameter(String("pub"));
    }
}

/** Private key of a X keypair. */
public final class XPrivateKey : public OwnedPrivateKey {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
    friend XKeyPair;
private:
    XPrivateKey(native: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : OwnedPrivateKey(native, keyType) {}
public:

    /** Extracts the public key; returns null when the provider does not permit it. */
    const publicKey() : XPublicKey! throws(CryptoException) {
        pubNative: NativeAsymmetricKey* = asymmetricPublicOf(_native);
        if (pubNative == null) return null;
        return new XPublicKey(pubNative, _type);
    }
}

/** A generated X keypair; each accessor returns a new independent owner. */
public final class XKeyPair : public AsymmetricKeyPair {
    friend AsymmetricKeySerialization;
    friend JsonWebKeySerialization;
private:
    _native: NativeAsymmetricKey*;
    _public: NativeAsymmetricKey*;
    _type: AsymmetricKeyType;

    XKeyPair(native: NativeAsymmetricKey*, pubNative: NativeAsymmetricKey*, keyType: AsymmetricKeyType)
        : _native(native), _public(pubNative), _type(keyType) {}
    XKeyPair(other: const XKeyPair&) -> delete;
    operator =(other: const XKeyPair&) -> delete;

    static _make(keyType: AsymmetricKeyType, bits: unsigned int, curve: const String&)
            : XKeyPair! throws(CryptoException) {
        native: NativeAsymmetricKey* = asymmetricGenerate(keyType, bits, curve);
        pubNative: NativeAsymmetricKey* = null;
        transferred: bool = false;
        try {
            // The public handle must be genuinely public-only; no fallback to the private one.
            pubNative = asymmetricPublicOf(native);
            if (pubNative == null) throw CryptoOperationException();
            result: XKeyPair! = new XKeyPair(native, pubNative, keyType);
            transferred = true;
            return result;
        } finally {
            if (!transferred) {
                __k_asym_free(pubNative);
                __k_asym_free(native);
            }
        }
    }
public:
    ~XKeyPair() {
        __k_asym_free(_public);
        _public = null;
        __k_asym_free(_native);
        _native = null;
    }

    static x25519() : XKeyPair! throws(CryptoException) {
        return _make(AsymmetricKeyType::X25519, 0u, String(""));
    }
    static x448() : XKeyPair! throws(CryptoException) {
        return _make(AsymmetricKeyType::X448, 0u, String(""));
    }

    override const keyType() : AsymmetricKeyType { return _type; }

    /** A new owner of the private key. */
    const privateKey() : XPrivateKey! throws(CryptoException) {
        shared: NativeAsymmetricKey* = __k_asym_share(_native);
        if (shared == null) throw CryptoOperationException();
        return new XPrivateKey(shared, _type);
    }

    /** A new owner of the public-only key extracted at generation time. */
    const publicKey() : XPublicKey! throws(CryptoException) {
        pubNative: NativeAsymmetricKey* = __k_asym_share(_public);
        if (pubNative == null) throw CryptoOperationException();
        return new XPublicKey(pubNative, _type);
    }

    override const asymmetricPrivateKey() : PrivateKey! throws(CryptoException) {
        return privateKey();
    }
    override const asymmetricPublicKey() : PublicKey! throws(CryptoException) {
        return publicKey();
    }
}

/** Signature modes of the native bridge: 1 EdDSA, 2 ECDSA, 3 RSA-PSS, 4 RSA PKCS#1 v1.5. */
private asymmetricSign(mode: int, native: NativeAsymmetricKey*, digest: const MessageDigestAlgorithm&,
        data: const unsigned byte[]) : unsigned byte[]! throws(CryptoException) {
    capacity: unsigned int = __k_asym_sig_size(mode, native);
    if (capacity == 0u) throw CryptoInvalidInputException();
    input: const unsigned byte* = null;
    if (data.size != 0u) input = &data[0u];
    encoded: unsigned byte[]! = digest.toUtf8();
    output: unsigned byte[]! = new unsigned byte[capacity];
    status: int = 0;
    count: unsigned int = 0u;
    try {
        if (asymmetricHasNul(encoded)) throw CryptoInvalidInputException();
        if (mode == 1) {
            count = __k_asym_sign(mode, native, null, input, data.size, &output[0u], capacity, &status);
        } else {
            count = __k_asym_sign(mode, native, &encoded[0u], input, data.size, &output[0u], capacity, &status);
        }
        if (status == -1) throw CryptoInvalidInputException();
        if (status != 0) throw CryptoOperationException();
        result: unsigned byte[]! = new unsigned byte[count];
        i: unsigned int = 0u;
        while (i < count) {
            result[i] = output[i];
            ++i;
        }
        return result;
    } finally {
        delete encoded;
        delete output;
    }
}

private asymmetricVerify(mode: int, native: NativeAsymmetricKey*, digest: const MessageDigestAlgorithm&,
        data: const unsigned byte[], signature: const unsigned byte[]) : bool throws(CryptoException) {
    input: const unsigned byte* = null;
    if (data.size != 0u) input = &data[0u];
    sig: const unsigned byte* = null;
    if (signature.size != 0u) sig = &signature[0u];
    encoded: unsigned byte[]! = digest.toUtf8();
    status: int = 0;
    valid: int = 0;
    try {
        if (asymmetricHasNul(encoded)) throw CryptoInvalidInputException();
        if (mode == 1) {
            valid = __k_asym_verify(mode, native, null, input, data.size, sig, signature.size, &status);
        } else {
            valid = __k_asym_verify(mode, native, &encoded[0u], input, data.size, sig, signature.size, &status);
        }
    } finally {
        delete encoded;
    }
    if (status == -1) throw CryptoInvalidInputException();
    if (status != 0) throw CryptoOperationException();
    return valid == 1;
}

/**
 * One-shot EdDSA (Ed25519 or Ed448, pure mode, no context string) through the
 * EVP digest-sign API. The signature is the raw RFC 8032 encoding: 64 bytes for
 * Ed25519 and 114 bytes for Ed448. Signing takes an EdPrivateKey and
 * verification an EdPublicKey. verify returns false for any invalid signature
 * (wrong size, tampered signature or data, wrong key); provider failures throw
 * CryptoOperationException. Calls are stateless and the keys are only read.
 */
public final class EdDsa {
public:
    static sign(key: const EdPrivateKey&, data: const unsigned byte[])
            : unsigned byte[]! throws(CryptoException) {
        return asymmetricSign(1, key._native, String(""), data);
    }

    static verify(key: const EdPublicKey&, data: const unsigned byte[], signature: const unsigned byte[])
            : bool throws(CryptoException) {
        return asymmetricVerify(1, key._native, String(""), data, signature);
    }
}

/**
 * ECDSA over the supported named curves (those of EcKeyPair). The digest is
 * explicit (for example MessageDigestAlgorithms::SHA256) and no default is
 * chosen. The signature is the DER-encoded ECDSA-Sig-Value (SEQUENCE of r, s),
 * so its size varies; signing is randomized. An unknown digest throws
 * CryptoInvalidInputException. verify returns false for any invalid or
 * malformed signature; provider failures throw CryptoOperationException.
 */
public final class Ecdsa {
public:
    static sign(key: const EcPrivateKey&, digest: const MessageDigestAlgorithm&, data: const unsigned byte[])
            : unsigned byte[]! throws(CryptoException) {
        return asymmetricSign(2, key._native, digest, data);
    }

    static verify(key: const EcPublicKey&, digest: const MessageDigestAlgorithm&,
            data: const unsigned byte[], signature: const unsigned byte[]) : bool throws(CryptoException) {
        return asymmetricVerify(2, key._native, digest, data, signature);
    }
}

/**
 * RSASSA-PSS (EVP provider API). The digest is explicit; the MGF1 digest is
 * the same digest and the salt length equals the digest length. The signature
 * is the big-endian RFC 8017 octet string of exactly the modulus size; signing
 * is randomized. An unknown digest throws CryptoInvalidInputException. verify
 * returns false for any invalid signature, including one of the wrong size;
 * provider failures throw CryptoOperationException.
 */
public final class RsaPss {
public:
    static sign(key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&, data: const unsigned byte[])
            : unsigned byte[]! throws(CryptoException) {
        return asymmetricSign(3, key._native, digest, data);
    }

    static verify(key: const RsaPublicKey&, digest: const MessageDigestAlgorithm&,
            data: const unsigned byte[], signature: const unsigned byte[]) : bool throws(CryptoException) {
        return asymmetricVerify(3, key._native, digest, data, signature);
    }
}

/**
 * RSASSA-PKCS1-v1_5 (EVP provider API) with an explicit SHA-2 digest (SHA-224,
 * SHA-256, SHA-384 or SHA-512). The signature is the big-endian RFC 8017 octet
 * string of exactly the modulus size and is deterministic. Any other digest,
 * including SHA-1 and unknown names, throws CryptoInvalidInputException. verify
 * returns false for any invalid signature, including one of the wrong size;
 * provider failures throw CryptoOperationException.
 */
public final class RsaPkcs1 {
public:
    static sign(key: const RsaPrivateKey&, digest: const MessageDigestAlgorithm&, data: const unsigned byte[])
            : unsigned byte[]! throws(CryptoException) {
        return asymmetricSign(4, key._native, digest, data);
    }

    static verify(key: const RsaPublicKey&, digest: const MessageDigestAlgorithm&,
            data: const unsigned byte[], signature: const unsigned byte[]) : bool throws(CryptoException) {
        return asymmetricVerify(4, key._native, digest, data, signature);
    }
}

private asymmetricAgree(key: NativeAsymmetricKey*, peer: NativeAsymmetricKey*, hkdf: const Hkdf&,
        salt: const unsigned byte[], absent: bool) : HkdfPrk! throws(CryptoException) {
    status: int = 0;
    size: unsigned int = __k_asym_agree(key, peer, null, 0u, &status);
    if (status == -1) throw CryptoInvalidInputException();
    if (status != 0 || size == 0u) throw CryptoOperationException();
    secret: unsigned byte[]! = new unsigned byte[size];
    try {
        count: unsigned int = __k_asym_agree(key, peer, &secret[0u], size, &status);
        if (status == -1) throw CryptoInvalidInputException();
        if (status != 0 || count != size) throw CryptoOperationException();
        if (absent) return hkdf.extract(secret);
        return hkdf.extract(secret, salt);
    } finally {
        __k_asym_clear(&secret[0u], size);
        delete secret;
    }
}

/**
 * Key agreement (ECDH on the EcKeyPair curves, X25519, X448) via EVP_PKEY_derive
 * with explicit peer validation. The raw shared secret is never returned: it is
 * fed to the given Hkdf extract step and the caller receives an owned HkdfPrk
 * (call expand* for keys). Both parties derive equal PRKs for the same Hkdf
 * and salt. The private key and the peer public key must be of the same family
 * and, for EC, the same curve; otherwise, as for an invalid or low-order peer,
 * CryptoInvalidInputException is thrown. Provider failures throw
 * CryptoOperationException. Intermediate secret buffers are wiped.
 */
public final class KeyAgreement {
public:
    static ecdh(key: const EcPrivateKey&, peer: const EcPublicKey&, hkdf: const Hkdf&,
            salt: const unsigned byte[]) : HkdfPrk! throws(CryptoException) {
        return asymmetricAgree(key._native, peer._native, hkdf, salt, false);
    }
    static ecdh(key: const EcPrivateKey&, peer: const EcPublicKey&, hkdf: const Hkdf&)
            : HkdfPrk! throws(CryptoException) {
        empty: unsigned byte[]! = new unsigned byte[0];
        try { return asymmetricAgree(key._native, peer._native, hkdf, empty, true); }
        finally { delete empty; }
    }
    /** X25519 or X448, according to the keys; both keys must have the same type. */
    static x(key: const XPrivateKey&, peer: const XPublicKey&, hkdf: const Hkdf&,
            salt: const unsigned byte[]) : HkdfPrk! throws(CryptoException) {
        return asymmetricAgree(key._native, peer._native, hkdf, salt, false);
    }
    static x(key: const XPrivateKey&, peer: const XPublicKey&, hkdf: const Hkdf&)
            : HkdfPrk! throws(CryptoException) {
        empty: unsigned byte[]! = new unsigned byte[0];
        try { return asymmetricAgree(key._native, peer._native, hkdf, empty, true); }
        finally { delete empty; }
    }
}
