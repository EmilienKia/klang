/*
 * K Language standard library -- asymmetric key serialization (PEM/DER, PKCS#8 PBES2,
 * SPKI, PKCS#1, SEC1 and raw key encodings)
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

private struct NativeSerBuffer {}

@ffi::Extern("C") private __k_ser_buf_size(b: const NativeSerBuffer*) : unsigned long;
@ffi::Extern("C") private __k_ser_buf_copy(b: const NativeSerBuffer*, out: unsigned byte*);
@ffi::Extern("C") private __k_ser_buf_release(b: NativeSerBuffer*);
@ffi::Extern("C") private __k_ser_clear(data: unsigned byte*, length: unsigned long);
@ffi::Extern("C") private __k_ser_inspect(data: const unsigned byte*, length: unsigned long,
    encoding: int, format: int, limits: const unsigned long*, info: unsigned long*) : int;
@ffi::Extern("C") private __k_ser_load_public(data: const unsigned byte*, length: unsigned long,
    encoding: int, format: int, kind: int, curve: const unsigned byte*,
    limits: const unsigned long*, status: int*) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_ser_load_private(data: const unsigned byte*, length: unsigned long,
    encoding: int, format: int, kind: int, curve: const unsigned byte*,
    password: const unsigned byte*, passwordLength: unsigned long,
    limits: const unsigned long*, status: int*) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_ser_load_private_ex(data: const unsigned byte*, length: unsigned long,
    encoding: int, format: int, kind: int, curve: const unsigned byte*,
    password: const unsigned byte*, passwordLength: unsigned long, hasPassword: int,
    limits: const unsigned long*, status: int*) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_ser_public_of(key: NativeAsymmetricKey*, status: int*) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_ser_kind(key: NativeAsymmetricKey*) : int;
@ffi::Extern("C") private __k_ser_role(key: NativeAsymmetricKey*) : int;
@ffi::Extern("C") private __k_ser_check_export(key: NativeAsymmetricKey*, role: int,
    encoding: int, format: int, protection: int, params: const unsigned long*,
    limits: const unsigned long*) : int;
@ffi::Extern("C") private __k_ser_export_public(key: NativeAsymmetricKey*, encoding: int,
    format: int, status: int*) : NativeSerBuffer*;
@ffi::Extern("C") private __k_ser_export_private(key: NativeAsymmetricKey*, encoding: int,
    format: int, protection: int, params: const unsigned long*,
    password: const unsigned byte*, passwordLength: unsigned long,
    salt: const unsigned byte*, iv: const unsigned byte*,
    limits: const unsigned long*, status: int*) : NativeSerBuffer*;

/** The input is syntactically invalid (bad DER, PEM, base64 or raw length). */
public class CryptoMalformedInputException : public CryptoException {
public:
    CryptoMalformedInputException() : CryptoException(607) {}
}

/** A load policy limit (size, depth, KDF cost, RSA size) was exceeded. */
public class CryptoLimitException : public CryptoException {
public:
    CryptoLimitException() : CryptoException(608) {}
}

/** Family, curve, role or keypair mismatch between the request and the key material. */
public class CryptoKeyMismatchException : public CryptoException {
public:
    CryptoKeyMismatchException() : CryptoException(609) {}
}

/** A required secret input was neither supplied directly nor by the callback. */
public class CryptoMissingInputException : public CryptoException {
public:
    CryptoMissingInputException() : CryptoException(610) {}
}

/** The callback cancelled the operation. */
public class CryptoInputCancelledException : public CryptoException {
public:
    CryptoInputCancelledException() : CryptoException(611) {}
}

private serCheck(status: int) throws(CryptoException) {
    if (status == 0) return;
    if (status == 1 || status == -7) throw CryptoUnsupportedException();
    if (status == -1) throw CryptoInvalidInputException();
    if (status == -3) throw CryptoMalformedInputException();
    if (status == -4) throw CryptoAuthenticationException();
    if (status == -5) throw CryptoLimitException();
    if (status == -6) throw CryptoKeyMismatchException();
    if (status == -8) throw CryptoMissingInputException();
    throw CryptoOperationException();
}

private serWipe(data: unsigned byte[]) {
    if (data.size != 0u) __k_ser_clear(&data[0u], (unsigned long) data.size);
}

/** Copies a native buffer into a K array and releases the native buffer. */
private serTake(buffer: NativeSerBuffer*) : unsigned byte[]! throws(CryptoException) {
    try {
        size: unsigned long = __k_ser_buf_size(buffer);
        if (size > 0x7FFFFFF0uL) throw CryptoLimitException();
        result: unsigned byte[]! = new unsigned byte[(unsigned int) size];
        if (size != 0uL) __k_ser_buf_copy(buffer, &result[0u]);
        return result;
    } finally {
        __k_ser_buf_release(buffer);
    }
}

/** Container for secret bytes: wiped before release, never copied implicitly, never printed. */
public final class SecretBytes {
    friend AsymmetricKeySerialization;
    friend TraditionalPemSerialization;
    friend JsonWebKeySerialization;
    friend JsonWebKeySet;
    friend JsonWebKeySetBuilder;
    friend JweSerialization;
    friend AesKeyWrap;
    friend SecretKeySerialization;
private:
    _data: unsigned byte[]!;

    SecretBytes(other: const SecretBytes&) -> delete;
    operator =(other: const SecretBytes&) -> delete;
public:
    /** Copies the given bytes; the caller remains responsible for wiping its own copy. */
    SecretBytes(data: const unsigned byte[]) {
        _data = new unsigned byte[data.size];
        i: unsigned int = 0u;
        while (i < data.size) {
            _data[i] = data[i];
            ++i;
        }
    }

    ~SecretBytes() {
        if (_data != null) {
            serWipe(_data);
            delete _data;
            _data = null;
        }
    }

    static copyOf(data: const unsigned byte[]) : SecretBytes! { return new SecretBytes(data); }
    /** The UTF-8 encoding of text without a terminator. */
    static utf8(text: const String&) : SecretBytes! {
        encoded: unsigned byte[]! = text.toUtf8();
        try {
            count: unsigned int = encoded.size;
            if (count != 0u) --count;
            result: unsigned byte[]! = new unsigned byte[count];
            i: unsigned int = 0u;
            while (i < count) {
                result[i] = encoded[i];
                ++i;
            }
            try {
                return new SecretBytes(result);
            } finally {
                serWipe(result);
                delete result;
            }
        } finally {
            serWipe(encoded);
            delete encoded;
        }
    }
    /** An empty secret. It is a valid value, distinct from an absent one. */
    static empty() : SecretBytes! {
        none: unsigned byte[]! = new unsigned byte[0u];
        try {
            return new SecretBytes(none);
        } finally {
            delete none;
        }
    }

    const size() : unsigned int { return _data.size; }
    /** An independent wiped-on-release copy. */
    const duplicate() : SecretBytes! { return new SecretBytes(_data); }
    /** Explicit copy out; the caller must wipe it. */
    const copyBytes() : unsigned byte[]! {
        result: unsigned byte[]! = new unsigned byte[_data.size];
        i: unsigned int = 0u;
        while (i < _data.size) {
            result[i] = _data[i];
            ++i;
        }
        return result;
    }
    /** Constant-time equality for equal sizes. */
    const equals(other: const SecretBytes&) : bool {
        return Hmac::constantTimeEquals(_data, other._data);
    }
    /** Wipes the content and makes the secret empty. */
    wipe() {
        serWipe(_data);
        delete _data;
        _data = new unsigned byte[0u];
    }
}

public enum CryptoEncoding {
    Auto;
    Der;
    Pem;
    Raw;
    Json;
    Base64;
    Hex;
    SshText;
    SshBinary;
}

public enum CryptoFormat {
    Auto;
    Spki;
    Pkcs8;
    Pkcs1;
    Sec1;
    Raw;
    Jwk;
    JwkSet;
    OpensshPublic;
    OpensshPrivate;
    Pkcs12;
    SecretRecord;
    Configuration;
}

/** Protection layer a requested credential belongs to (callback metadata). */
public enum CryptoProtection {
    None;
    Pbes2;
    Jwe;
    OpensshCipher;
    Pkcs12;
    AesKeyWrap;
    AesKeyWrapPadded;
    TraditionalPem;
}

public enum Pbes2Kdf {
    Pbkdf2;
    Scrypt;
}

public enum Pbes2Prf {
    HmacSha1;
    HmacSha224;
    HmacSha256;
    HmacSha384;
    HmacSha512;
}

public enum Pbes2Cipher {
    Aes128Cbc;
    Aes192Cbc;
    Aes256Cbc;
}

private serEncodingId(e: CryptoEncoding) : int {
    if (e == CryptoEncoding::Der) return 1;
    if (e == CryptoEncoding::Pem) return 2;
    if (e == CryptoEncoding::Raw) return 3;
    if (e == CryptoEncoding::Json) return 4;
    if (e == CryptoEncoding::Base64) return 5;
    if (e == CryptoEncoding::Hex) return 6;
    if (e == CryptoEncoding::SshText) return 7;
    if (e == CryptoEncoding::SshBinary) return 8;
    return 0;
}

private serFormatId(f: CryptoFormat) : int {
    if (f == CryptoFormat::Spki) return 1;
    if (f == CryptoFormat::Pkcs8) return 2;
    if (f == CryptoFormat::Pkcs1) return 3;
    if (f == CryptoFormat::Sec1) return 4;
    if (f == CryptoFormat::Raw) return 5;
    if (f == CryptoFormat::Jwk) return 6;
    if (f == CryptoFormat::JwkSet) return 7;
    if (f == CryptoFormat::OpensshPublic) return 8;
    if (f == CryptoFormat::OpensshPrivate) return 9;
    if (f == CryptoFormat::Pkcs12) return 10;
    if (f == CryptoFormat::SecretRecord) return 11;
    if (f == CryptoFormat::Configuration) return 12;
    return 0;
}

private serKindId(t: AsymmetricKeyType) : int {
    if (t == AsymmetricKeyType::Rsa) return 1;
    if (t == AsymmetricKeyType::Ec) return 2;
    if (t == AsymmetricKeyType::X25519) return 3;
    if (t == AsymmetricKeyType::X448) return 4;
    if (t == AsymmetricKeyType::Ed25519) return 5;
    return 6;
}

private serPrfId(p: Pbes2Prf) : unsigned long {
    if (p == Pbes2Prf::HmacSha1) return 1uL;
    if (p == Pbes2Prf::HmacSha224) return 2uL;
    if (p == Pbes2Prf::HmacSha256) return 3uL;
    if (p == Pbes2Prf::HmacSha384) return 4uL;
    return 5uL;
}

private serCipherId(c: Pbes2Cipher) : unsigned long {
    if (c == Pbes2Cipher::Aes128Cbc) return 1uL;
    if (c == Pbes2Cipher::Aes192Cbc) return 2uL;
    return 3uL;
}

/**
 * PBES2 export parameters (PKCS#5 v2.1 inside PKCS#8). Construction does not validate;
 * the export does, before any secret is resolved. Default profile: PBKDF2-HMAC-SHA256,
 * 600000 iterations, 16-byte salt, AES-256-CBC with a 16-byte IV.
 * The cost is the PBKDF2 iteration count or the scrypt N; r and p apply to scrypt only.
 */
public final struct Pbes2Options {
private:
    _kdf: Pbes2Kdf;
    _prf: Pbes2Prf;
    _cipher: Pbes2Cipher;
    _cost: unsigned long;
    _r: unsigned int;
    _p: unsigned int;
    _saltSize: unsigned int;
public:
    Pbes2Options(kdf: Pbes2Kdf, prf: Pbes2Prf, cipher: Pbes2Cipher, cost: unsigned long,
                 r: unsigned int, p: unsigned int, saltSize: unsigned int)
        : _kdf(kdf), _prf(prf), _cipher(cipher), _cost(cost), _r(r), _p(p),
          _saltSize(saltSize) {}

    static profileV1() : Pbes2Options {
        return Pbes2Options(Pbes2Kdf::Pbkdf2, Pbes2Prf::HmacSha256, Pbes2Cipher::Aes256Cbc,
                            600000uL, 0u, 0u, 16u);
    }
    /** scrypt N=131072, r=8, p=1, 16-byte salt, AES-256-CBC. */
    static scryptProfileV1() : Pbes2Options {
        return Pbes2Options(Pbes2Kdf::Scrypt, Pbes2Prf::HmacSha256, Pbes2Cipher::Aes256Cbc,
                            131072uL, 8u, 1u, 16u);
    }

    const withPrf(value: Pbes2Prf) : Pbes2Options {
        return Pbes2Options(_kdf, value, _cipher, _cost, _r, _p, _saltSize);
    }
    const withCipher(value: Pbes2Cipher) : Pbes2Options {
        return Pbes2Options(_kdf, _prf, value, _cost, _r, _p, _saltSize);
    }
    const withCost(value: unsigned long) : Pbes2Options {
        return Pbes2Options(_kdf, _prf, _cipher, value, _r, _p, _saltSize);
    }
    const withScryptParameters(r: unsigned int, p: unsigned int) : Pbes2Options {
        return Pbes2Options(_kdf, _prf, _cipher, _cost, r, p, _saltSize);
    }
    const withSaltSize(value: unsigned int) : Pbes2Options {
        return Pbes2Options(_kdf, _prf, _cipher, _cost, _r, _p, value);
    }

    const kdf() : Pbes2Kdf { return _kdf; }
    const prf() : Pbes2Prf { return _prf; }
    const cipher() : Pbes2Cipher { return _cipher; }
    const cost() : unsigned long { return _cost; }
    const r() : unsigned int { return _r; }
    const p() : unsigned int { return _p; }
    const saltSize() : unsigned int { return _saltSize; }
}

/**
 * Limits applied to every load and, where relevant, to exports. A zero value selects
 * the default. Defaults: input 1 MiB, decoded 1 MiB, ASN.1 depth 16, password 1 MiB,
 * salt 1 KiB, KDF memory 256 MiB, KDF CPU 20000000 units, RSA 2048..16384 bits.
 * Legacy PBES2 HMAC-SHA-1 is accepted on load only when explicitly allowed.
 */
public final struct CryptoLoadPolicy {
private:
    _maxInput: unsigned long;
    _maxDecoded: unsigned long;
    _maxDepth: unsigned long;
    _maxPassword: unsigned long;
    _maxSalt: unsigned long;
    _maxMemory: unsigned long;
    _maxCpu: unsigned long;
    _minRsaBits: unsigned long;
    _maxRsaBits: unsigned long;
    _legacyPrf: bool;
    _maxEntries: unsigned long;
public:
    CryptoLoadPolicy(maxInput: unsigned long, maxDecoded: unsigned long, maxDepth: unsigned long,
                     maxPassword: unsigned long, maxSalt: unsigned long, maxMemory: unsigned long,
                     maxCpu: unsigned long, minRsaBits: unsigned long, maxRsaBits: unsigned long,
                     legacyPrf: bool, maxEntries: unsigned long)
        : _maxInput(maxInput), _maxDecoded(maxDecoded), _maxDepth(maxDepth),
          _maxPassword(maxPassword), _maxSalt(maxSalt), _maxMemory(maxMemory),
          _maxCpu(maxCpu), _minRsaBits(minRsaBits), _maxRsaBits(maxRsaBits),
          _legacyPrf(legacyPrf), _maxEntries(maxEntries) {}
    CryptoLoadPolicy(maxInput: unsigned long, maxDecoded: unsigned long, maxDepth: unsigned long,
                     maxPassword: unsigned long, maxSalt: unsigned long, maxMemory: unsigned long,
                     maxCpu: unsigned long, minRsaBits: unsigned long, maxRsaBits: unsigned long,
                     legacyPrf: bool)
        : _maxInput(maxInput), _maxDecoded(maxDecoded), _maxDepth(maxDepth),
          _maxPassword(maxPassword), _maxSalt(maxSalt), _maxMemory(maxMemory),
          _maxCpu(maxCpu), _minRsaBits(minRsaBits), _maxRsaBits(maxRsaBits),
          _legacyPrf(legacyPrf), _maxEntries(0uL) {}

    static defaults() : CryptoLoadPolicy {
        return CryptoLoadPolicy(0uL, 0uL, 0uL, 0uL, 0uL, 0uL, 0uL, 0uL, 0uL, false, 0uL);
    }

    const withMaxInput(v: unsigned long) : CryptoLoadPolicy {
        return CryptoLoadPolicy(v, _maxDecoded, _maxDepth, _maxPassword, _maxSalt, _maxMemory,
                                _maxCpu, _minRsaBits, _maxRsaBits, _legacyPrf, _maxEntries);
    }
    const withMaxDecoded(v: unsigned long) : CryptoLoadPolicy {
        return CryptoLoadPolicy(_maxInput, v, _maxDepth, _maxPassword, _maxSalt, _maxMemory,
                                _maxCpu, _minRsaBits, _maxRsaBits, _legacyPrf, _maxEntries);
    }
    const withMaxDepth(v: unsigned long) : CryptoLoadPolicy {
        return CryptoLoadPolicy(_maxInput, _maxDecoded, v, _maxPassword, _maxSalt, _maxMemory,
                                _maxCpu, _minRsaBits, _maxRsaBits, _legacyPrf, _maxEntries);
    }
    const withMaxPassword(v: unsigned long) : CryptoLoadPolicy {
        return CryptoLoadPolicy(_maxInput, _maxDecoded, _maxDepth, v, _maxSalt, _maxMemory,
                                _maxCpu, _minRsaBits, _maxRsaBits, _legacyPrf, _maxEntries);
    }
    const withMaxSalt(v: unsigned long) : CryptoLoadPolicy {
        return CryptoLoadPolicy(_maxInput, _maxDecoded, _maxDepth, _maxPassword, v, _maxMemory,
                                _maxCpu, _minRsaBits, _maxRsaBits, _legacyPrf, _maxEntries);
    }
    const withMaxMemory(v: unsigned long) : CryptoLoadPolicy {
        return CryptoLoadPolicy(_maxInput, _maxDecoded, _maxDepth, _maxPassword, _maxSalt, v,
                                _maxCpu, _minRsaBits, _maxRsaBits, _legacyPrf, _maxEntries);
    }
    const withMaxCpu(v: unsigned long) : CryptoLoadPolicy {
        return CryptoLoadPolicy(_maxInput, _maxDecoded, _maxDepth, _maxPassword, _maxSalt,
                                _maxMemory, v, _minRsaBits, _maxRsaBits, _legacyPrf, _maxEntries);
    }
    const withRsaBits(minBits: unsigned long, maxBits: unsigned long) : CryptoLoadPolicy {
        return CryptoLoadPolicy(_maxInput, _maxDecoded, _maxDepth, _maxPassword, _maxSalt,
                                _maxMemory, _maxCpu, minBits, maxBits, _legacyPrf, _maxEntries);
    }
    const withLegacyPrf(allow: bool) : CryptoLoadPolicy {
        return CryptoLoadPolicy(_maxInput, _maxDecoded, _maxDepth, _maxPassword, _maxSalt,
                                _maxMemory, _maxCpu, _minRsaBits, _maxRsaBits, allow, _maxEntries);
    }
    /** Maximum number of entries of an archive, JWK Set or certificate bundle; zero selects the default (64). */
    const withMaxEntries(v: unsigned long) : CryptoLoadPolicy {
        return CryptoLoadPolicy(_maxInput, _maxDecoded, _maxDepth, _maxPassword, _maxSalt,
                                _maxMemory, _maxCpu, _minRsaBits, _maxRsaBits, _legacyPrf, v);
    }

    const maxInput() : unsigned long { return _maxInput; }
    const maxDecoded() : unsigned long { return _maxDecoded; }
    const maxDepth() : unsigned long { return _maxDepth; }
    const maxPassword() : unsigned long { return _maxPassword; }
    const maxSalt() : unsigned long { return _maxSalt; }
    const maxMemory() : unsigned long { return _maxMemory; }
    const maxCpu() : unsigned long { return _maxCpu; }
    const minRsaBits() : unsigned long { return _minRsaBits; }
    const maxRsaBits() : unsigned long { return _maxRsaBits; }
    const allowLegacyPrf() : bool { return _legacyPrf; }
    const maxEntries() : unsigned long { return _maxEntries; }

    /** Layout of the native KS_LIM_* array. */
    const toArray() : unsigned long[]! {
        a: unsigned long[]! = new unsigned long[11u];
        a[0u] = _maxInput;
        a[1u] = _maxDecoded;
        a[2u] = _maxDepth;
        a[3u] = _maxEntries;
        a[4u] = _maxPassword;
        a[5u] = _maxSalt;
        a[6u] = _maxMemory;
        a[7u] = _maxCpu;
        a[8u] = _minRsaBits;
        a[9u] = _maxRsaBits;
        a[10u] = 0uL;
        if (_legacyPrf) a[10u] = 1uL;
        return a;
    }
}

/** Public key export: encoding (Pem/Der/Raw) and format (Spki/Raw). Auto selects PEM SPKI. */
public final struct PublicKeyExportOptions {
private:
    _encoding: CryptoEncoding;
    _format: CryptoFormat;
public:
    PublicKeyExportOptions(encoding: CryptoEncoding, format: CryptoFormat)
        : _encoding(encoding), _format(format) {}
    static pem() : PublicKeyExportOptions {
        return PublicKeyExportOptions(CryptoEncoding::Pem, CryptoFormat::Spki);
    }
    static der() : PublicKeyExportOptions {
        return PublicKeyExportOptions(CryptoEncoding::Der, CryptoFormat::Spki);
    }
    static raw() : PublicKeyExportOptions {
        return PublicKeyExportOptions(CryptoEncoding::Raw, CryptoFormat::Raw);
    }
    const encoding() : CryptoEncoding { return _encoding; }
    const format() : CryptoFormat { return _format; }
}

/**
 * Private key export: encoding (Pem/Der/Raw), format (Pkcs8 default, Pkcs1 RSA, Sec1 EC,
 * Raw Ed/X), PBES2 parameters (encrypted export, PKCS#8 only) and limits.
 */
public final struct PrivateKeyExportOptions {
private:
    _encoding: CryptoEncoding;
    _format: CryptoFormat;
    _pbes2: Pbes2Options;
    _policy: CryptoLoadPolicy;
public:
    PrivateKeyExportOptions(encoding: CryptoEncoding, format: CryptoFormat,
                            pbes2: Pbes2Options, policy: CryptoLoadPolicy)
        : _encoding(encoding), _format(format), _pbes2(pbes2), _policy(policy) {}
    static pem() : PrivateKeyExportOptions {
        return PrivateKeyExportOptions(CryptoEncoding::Pem, CryptoFormat::Pkcs8,
                                       Pbes2Options::profileV1(), CryptoLoadPolicy::defaults());
    }
    static der() : PrivateKeyExportOptions {
        return PrivateKeyExportOptions(CryptoEncoding::Der, CryptoFormat::Pkcs8,
                                       Pbes2Options::profileV1(), CryptoLoadPolicy::defaults());
    }
    const withEncoding(v: CryptoEncoding) : PrivateKeyExportOptions {
        return PrivateKeyExportOptions(v, _format, _pbes2, _policy);
    }
    const withFormat(v: CryptoFormat) : PrivateKeyExportOptions {
        return PrivateKeyExportOptions(_encoding, v, _pbes2, _policy);
    }
    const withPbes2(v: Pbes2Options) : PrivateKeyExportOptions {
        return PrivateKeyExportOptions(_encoding, _format, v, _policy);
    }
    const withPolicy(v: CryptoLoadPolicy) : PrivateKeyExportOptions {
        return PrivateKeyExportOptions(_encoding, _format, _pbes2, v);
    }
    const encoding() : CryptoEncoding { return _encoding; }
    const format() : CryptoFormat { return _format; }
    const pbes2() : Pbes2Options { return _pbes2; }
    const policy() : CryptoLoadPolicy { return _policy; }
}

/** Load options: encoding and format (Auto detects PEM/DER and the structure) plus limits. */
public final struct KeyLoadOptions {
private:
    _encoding: CryptoEncoding;
    _format: CryptoFormat;
    _policy: CryptoLoadPolicy;
public:
    KeyLoadOptions(encoding: CryptoEncoding, format: CryptoFormat, policy: CryptoLoadPolicy)
        : _encoding(encoding), _format(format), _policy(policy) {}
    static detect() : KeyLoadOptions {
        return KeyLoadOptions(CryptoEncoding::Auto, CryptoFormat::Auto, CryptoLoadPolicy::defaults());
    }
    const withEncoding(v: CryptoEncoding) : KeyLoadOptions {
        return KeyLoadOptions(v, _format, _policy);
    }
    const withFormat(v: CryptoFormat) : KeyLoadOptions {
        return KeyLoadOptions(_encoding, v, _policy);
    }
    const withPolicy(v: CryptoLoadPolicy) : KeyLoadOptions {
        return KeyLoadOptions(_encoding, _format, v);
    }
    const encoding() : CryptoEncoding { return _encoding; }
    const format() : CryptoFormat { return _format; }
    const policy() : CryptoLoadPolicy { return _policy; }
}

/** Result of AsymmetricKeySerialization::inspect: classification without any secret. */
public final struct KeyEncodingInfo {
private:
    _encrypted: bool;
    _private: bool;
    _kdf: Pbes2Kdf;
    _cost: unsigned long;
    _saltSize: unsigned long;
public:
    KeyEncodingInfo(encrypted: bool, isPrivate: bool, kdf: Pbes2Kdf, cost: unsigned long,
                    saltSize: unsigned long)
        : _encrypted(encrypted), _private(isPrivate), _kdf(kdf), _cost(cost),
          _saltSize(saltSize) {}
    const encrypted() : bool { return _encrypted; }
    const isPrivate() : bool { return _private; }
    /** Valid when encrypted(). */
    const kdf() : Pbes2Kdf { return _kdf; }
    const cost() : unsigned long { return _cost; }
    const saltSize() : unsigned long { return _saltSize; }
}

/**
 * Secret or protection inputs that an operation may need. Password serves PBES2 (and
 * later PKCS#12/OpenSSH/JWE-PBES2); Salt and Iv are explicit PBES2 export inputs;
 * KeyEncryptionKey and ContentKey are reserved for key-wrap and JWE formats;
 * IntegrityPassword is reserved for PKCS#12 MAC.
 */
public enum EncryptionInputKind {
    Password;
    Salt;
    Iv;
    KeyEncryptionKey;
    ContentKey;
    IntegrityPassword;
}

public enum EncryptionInputStatus {
    Provided;
    NotProvided;
    Cancelled;
}

/**
 * Direct per-input values. An absent input is distinct from a provided empty one.
 * Setters copy the value. Direct values take precedence over the callback.
 */
public final class EncryptionInputs {
private:
    _password: SecretBytes!;
    _salt: SecretBytes!;
    _iv: SecretBytes!;
    _kek: SecretBytes!;
    _contentKey: SecretBytes!;
    _integrity: SecretBytes!;

    EncryptionInputs(other: const EncryptionInputs&) -> delete;
    operator =(other: const EncryptionInputs&) -> delete;
public:
    EncryptionInputs() {}
    ~EncryptionInputs() {
        delete _password;
        delete _salt;
        delete _iv;
        delete _kek;
        delete _contentKey;
        delete _integrity;
    }

    set(kind: EncryptionInputKind, value: const SecretBytes&) : EncryptionInputs& {
        if (kind == EncryptionInputKind::Password) { delete _password; _password = value.duplicate(); }
        else if (kind == EncryptionInputKind::Salt) { delete _salt; _salt = value.duplicate(); }
        else if (kind == EncryptionInputKind::Iv) { delete _iv; _iv = value.duplicate(); }
        else if (kind == EncryptionInputKind::KeyEncryptionKey) { delete _kek; _kek = value.duplicate(); }
        else if (kind == EncryptionInputKind::ContentKey) { delete _contentKey; _contentKey = value.duplicate(); }
        else { delete _integrity; _integrity = value.duplicate(); }
        return this;
    }
    setPassword(value: const SecretBytes&) : EncryptionInputs& {
        return set(EncryptionInputKind::Password, value);
    }

    const has(kind: EncryptionInputKind) : bool {
        if (kind == EncryptionInputKind::Password) return _password != null;
        if (kind == EncryptionInputKind::Salt) return _salt != null;
        if (kind == EncryptionInputKind::Iv) return _iv != null;
        if (kind == EncryptionInputKind::KeyEncryptionKey) return _kek != null;
        if (kind == EncryptionInputKind::ContentKey) return _contentKey != null;
        return _integrity != null;
    }

    /** A new copy of the input, or null when absent. */
    const copy(kind: EncryptionInputKind) : SecretBytes! {
        if (!has(kind)) return null;
        if (kind == EncryptionInputKind::Password) return _password.duplicate();
        if (kind == EncryptionInputKind::Salt) return _salt.duplicate();
        if (kind == EncryptionInputKind::Iv) return _iv.duplicate();
        if (kind == EncryptionInputKind::KeyEncryptionKey) return _kek.duplicate();
        if (kind == EncryptionInputKind::ContentKey) return _contentKey.duplicate();
        return _integrity.duplicate();
    }
}

/**
 * What the callback is asked for. Besides the input kind, a request carries public
 * metadata only: the protection layer, the public algorithm name (for example
 * "A256KW" or "PBES2-HS512+A256KW"), the accepted size range of the value in bytes
 * (maxSize 0 means unbounded by the format), the recorded cost (PBES2 iteration
 * count, zero when not applicable) and the object label ("jwk", "jwk-set",
 * "k.crypto.secret", "aes-key-wrap"...). It never carries an existing secret.
 */
public final class EncryptionInputRequest {
private:
    _kind: EncryptionInputKind;
    _export: bool;
    _format: CryptoFormat;
    _protection: CryptoProtection;
    _algorithm: String;
    _object: String;
    _minSize: unsigned long;
    _maxSize: unsigned long;
    _cost: unsigned long;
public:
    EncryptionInputRequest(kind: EncryptionInputKind, forExport: bool, format: CryptoFormat)
        : _kind(kind), _export(forExport), _format(format), _protection(CryptoProtection::None),
          _algorithm(String("")), _object(String("")), _minSize(0uL), _maxSize(0uL), _cost(0uL) {}
    EncryptionInputRequest(kind: EncryptionInputKind, forExport: bool, format: CryptoFormat,
                           protection: CryptoProtection, algorithm: const String&,
                           object: const String&, minSize: unsigned long, maxSize: unsigned long,
                           cost: unsigned long)
        : _kind(kind), _export(forExport), _format(format), _protection(protection),
          _algorithm(algorithm), _object(object), _minSize(minSize), _maxSize(maxSize),
          _cost(cost) {}
    const kind() : EncryptionInputKind { return _kind; }
    /** True for exports, false for loads. */
    const forExport() : bool { return _export; }
    const format() : CryptoFormat { return _format; }
    const protection() : CryptoProtection { return _protection; }
    const algorithm() : String { return String(_algorithm); }
    const object() : String { return String(_object); }
    /** Smallest accepted value size in bytes. */
    const minSize() : unsigned long { return _minSize; }
    /** Largest accepted value size in bytes; zero when the format sets no bound. */
    const maxSize() : unsigned long { return _maxSize; }
    /** Recorded work factor (PBES2 iteration count) or zero. */
    const cost() : unsigned long { return _cost; }
}

/** Callback answer: Provided (value may be empty), NotProvided, or Cancelled. */
public final class EncryptionInputResult {
private:
    _status: EncryptionInputStatus;
    _value: SecretBytes!;

    EncryptionInputResult(status: EncryptionInputStatus, value: SecretBytes!)
        : _status(status), _value(value) {}
    EncryptionInputResult(other: const EncryptionInputResult&) -> delete;
    operator =(other: const EncryptionInputResult&) -> delete;
public:
    ~EncryptionInputResult() { delete _value; }

    static provided(value: const SecretBytes&) : EncryptionInputResult! {
        return new EncryptionInputResult(EncryptionInputStatus::Provided,
                                         value.duplicate());
    }
    static notProvided() : EncryptionInputResult! {
        return new EncryptionInputResult(EncryptionInputStatus::NotProvided, null);
    }
    static cancelled() : EncryptionInputResult! {
        return new EncryptionInputResult(EncryptionInputStatus::Cancelled, null);
    }
    const status() : EncryptionInputStatus { return _status; }
    /** A copy of the value, or null unless Provided. */
    const copyValue() : SecretBytes! {
        if (_value == null) return null;
        return _value.duplicate();
    }
}

/**
 * Synchronous per-input resolver, called on the initiating thread once per input that is
 * still missing after direct values were applied, and never for inputs the operation does
 * not need (an unencrypted record never triggers it). An exception it throws propagates.
 */
public interface EncryptionInputCallback {
    resolve(request: const EncryptionInputRequest&) : EncryptionInputResult! throws(CryptoException);
}

/** Callback that provides nothing; use when only direct inputs apply. */
public final class NoEncryptionInputCallback : public EncryptionInputCallback {
public:
    NoEncryptionInputCallback() {}
    override resolve(request: const EncryptionInputRequest&) : EncryptionInputResult! throws(CryptoException) {
        return EncryptionInputResult::notProvided();
    }
}

/**
 * Asymmetric key serialization: PEM/DER SPKI, PKCS#8 (plain and PBES2-encrypted), PKCS#1
 * (RSA), SEC1 (EC) and raw keys (Ed/X private and public, EC public points), for RSA,
 * EC (P-256/384/521, secp256k1, brainpool), Ed25519/448 and X25519/448.
 * Loaded keys are ordinary owners; keypairs reconstructed from a private key carry a
 * genuinely public-only public half. Encrypted export and unencrypted export are
 * different methods; there is no implicit downgrade.
 */
public final class AsymmetricKeySerialization {
    friend JsonWebKeySerialization;
    friend JsonWebKeySet;
    friend JsonWebKeySetBuilder;
    friend JweSerialization;
    friend AesKeyWrap;
    friend TraditionalPemSerialization;
    friend CryptoArchiveSerialization;
    friend CryptoKeyArchive;
private:
    /** Extension hook: borrowed native handle of an owned public key (not shared, do not free). */
    static _nativePublic(key: const OwnedPublicKey&) : NativeAsymmetricKey* { return key._native; }
    /** Extension hook: borrowed native handle of an owned private key (not shared, do not free). */
    static _nativePrivate(key: const OwnedPrivateKey&) : NativeAsymmetricKey* { return key._native; }
    static _noInputs() : EncryptionInputs! { return new EncryptionInputs(); }

    static _typeOfKind(kind: int) : AsymmetricKeyType {
        if (kind == 1) return AsymmetricKeyType::Rsa;
        if (kind == 2) return AsymmetricKeyType::Ec;
        if (kind == 3) return AsymmetricKeyType::X25519;
        if (kind == 4) return AsymmetricKeyType::X448;
        if (kind == 5) return AsymmetricKeyType::Ed25519;
        return AsymmetricKeyType::Ed448;
    }

    /** Resolves one input: direct value first, then the callback. Null means not provided. */
    static _resolve(kind: EncryptionInputKind, forExport: bool, format: CryptoFormat,
                    inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        direct: SecretBytes! = inputs.copy(kind);
        if (direct != null) return direct;
        request: EncryptionInputRequest! = new EncryptionInputRequest(kind, forExport, format);
        answer: EncryptionInputResult! = null;
        try {
            answer = callback.resolve(request);
            if (answer == null) throw CryptoInvalidInputException();
            if (answer.status() == EncryptionInputStatus::Cancelled) throw CryptoInputCancelledException();
            return answer.copyValue();
        } finally {
            delete answer;
            delete request;
        }
    }

    /**
     * Same order as _resolve, with public request metadata. A direct value wins; the
     * callback result is not size-checked here (the caller validates the bounds).
     */
    static _resolveDetailed(kind: EncryptionInputKind, forExport: bool, format: CryptoFormat,
                    protection: CryptoProtection, algorithm: const String&, object: const String&,
                    minSize: unsigned long, maxSize: unsigned long, cost: unsigned long,
                    inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        direct: SecretBytes! = inputs.copy(kind);
        if (direct != null) return direct;
        request: EncryptionInputRequest! = new EncryptionInputRequest(kind, forExport, format,
            protection, algorithm, object, minSize, maxSize, cost);
        answer: EncryptionInputResult! = null;
        try {
            answer = callback.resolve(request);
            if (answer == null) throw CryptoInvalidInputException();
            if (answer.status() == EncryptionInputStatus::Cancelled) throw CryptoInputCancelledException();
            return answer.copyValue();
        } finally {
            delete answer;
            delete request;
        }
    }

    static _curveBytes(curve: const String&) : unsigned byte[]! {
        return curve.toUtf8();
    }

    static _checkKind(native: NativeAsymmetricKey*, family: int) throws(CryptoException) {
        kind: int = __k_ser_kind(native);
        ok: bool = false;
        if (family == 0) ok = true;
        else if (family == 1) ok = kind == 1;
        else if (family == 2) ok = kind == 2;
        else if (family == 3) ok = kind == 5 || kind == 6;
        else ok = kind == 3 || kind == 4;
        if (!ok) {
            __k_asym_free(native);
            throw CryptoKeyMismatchException();
        }
    }

    // family: 0 any, 1 RSA, 2 EC, 3 Ed, 4 X; kind: explicit native kind (raw), 0 otherwise.
    static _loadPublicNative(data: const unsigned byte[], encoding: CryptoEncoding,
            format: CryptoFormat, policy: CryptoLoadPolicy, family: int, kind: int,
            curve: const String&) : NativeAsymmetricKey* throws(CryptoException) {
        limits: unsigned long[]! = policy.toArray();
        curveBytes: unsigned byte[]! = _curveBytes(curve);
        try {
            status: int = 0;
            native: NativeAsymmetricKey* = __k_ser_load_public(pwkdfData(data),
                (unsigned long) data.size, serEncodingId(encoding), serFormatId(format), kind,
                &curveBytes[0u], &limits[0u], &status);
            if (status != 0 || native == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            _checkKind(native, family);
            return native;
        } finally {
            delete limits;
            delete curveBytes;
        }
    }

    static _loadPrivateNative(data: const unsigned byte[], encoding: CryptoEncoding,
            format: CryptoFormat, policy: CryptoLoadPolicy, family: int, kind: int,
            curve: const String&, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : NativeAsymmetricKey* throws(CryptoException) {
        limits: unsigned long[]! = policy.toArray();
        curveBytes: unsigned byte[]! = _curveBytes(curve);
        password: SecretBytes! = null;
        try {
            // Raw keys carry no container structure to inspect (and are never encrypted).
            if (encoding != CryptoEncoding::Raw && format != CryptoFormat::Raw) {
                info: unsigned long[]! = new unsigned long[12u];
                try {
                    serCheck(__k_ser_inspect(pwkdfData(data), (unsigned long) data.size,
                        serEncodingId(encoding), serFormatId(format), &limits[0u], &info[0u]));
                    if (info[2u] != 0uL) {
                        password = _resolve(EncryptionInputKind::Password, false, format, inputs, callback);
                        if (password == null) throw CryptoMissingInputException();
                    }
                } finally {
                    delete info;
                }
            }
            pw: const unsigned byte* = null;
            pwLen: unsigned long = 0uL;
            if (password != null) {
                pwLen = (unsigned long) password.size();
                pw = pwkdfData(password._data);
            }
            hasPassword: int = 0;
            if (password != null) hasPassword = 1;
            status: int = 0;
            native: NativeAsymmetricKey* = __k_ser_load_private_ex(pwkdfData(data),
                (unsigned long) data.size, serEncodingId(encoding), serFormatId(format), kind,
                &curveBytes[0u], pw, pwLen, hasPassword, &limits[0u], &status);
            if (status != 0 || native == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            _checkKind(native, family);
            return native;
        } finally {
            delete password;
            delete limits;
            delete curveBytes;
        }
    }

    static _wrapPublic(native: NativeAsymmetricKey*) : PublicKey! {
        kind: int = __k_ser_kind(native);
        t: AsymmetricKeyType = _typeOfKind(kind);
        if (kind == 1) return new RsaPublicKey(native, t);
        if (kind == 2) return new EcPublicKey(native, t);
        if (kind == 5 || kind == 6) return new EdPublicKey(native, t);
        return new XPublicKey(native, t);
    }

    static _wrapPrivate(native: NativeAsymmetricKey*) : PrivateKey! {
        kind: int = __k_ser_kind(native);
        t: AsymmetricKeyType = _typeOfKind(kind);
        if (kind == 1) return new RsaPrivateKey(native, t);
        if (kind == 2) return new EcPrivateKey(native, t);
        if (kind == 5 || kind == 6) return new EdPrivateKey(native, t);
        return new XPrivateKey(native, t);
    }

    static _publicHalf(native: NativeAsymmetricKey*) : NativeAsymmetricKey* throws(CryptoException) {
        status: int = 0;
        pub: NativeAsymmetricKey* = __k_ser_public_of(native, &status);
        if (status != 0 || pub == null) {
            __k_asym_free(native);
            if (status == 0) status = -2;
            serCheck(status);
        }
        return pub;
    }

    static _exportParams(options: PrivateKeyExportOptions, saltSize: unsigned int)
            : unsigned long[]! {
        p: Pbes2Options = options.pbes2();
        a: unsigned long[]! = new unsigned long[7u];
        a[0u] = 1uL;
        if (p.kdf() == Pbes2Kdf::Scrypt) a[0u] = 2uL;
        a[1u] = serPrfId(p.prf());
        a[2u] = serCipherId(p.cipher());
        a[3u] = p.cost();
        a[4u] = (unsigned long) p.r();
        a[5u] = (unsigned long) p.p();
        a[6u] = (unsigned long) saltSize;
        if (p.kdf() == Pbes2Kdf::Scrypt) a[1u] = 0uL;
        return a;
    }

    static _exportPrivate(key: NativeAsymmetricKey*, options: PrivateKeyExportOptions,
            encrypted: bool, inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        encoding: CryptoEncoding = options.encoding();
        format: CryptoFormat = options.format();
        if (encoding == CryptoEncoding::Auto) encoding = CryptoEncoding::Pem;
        if (format == CryptoFormat::Auto) format = CryptoFormat::Pkcs8;
        limits: unsigned long[]! = options.policy().toArray();
        saltSize: unsigned int = options.pbes2().saltSize();
        if (inputs.has(EncryptionInputKind::Salt)) {
            direct: SecretBytes! = inputs.copy(EncryptionInputKind::Salt);
            saltSize = direct.size();
            delete direct;
        }
        params: unsigned long[]! = _exportParams(options, saltSize);
        protection: int = 0;
        if (encrypted) protection = 1;
        password: SecretBytes! = null;
        salt: SecretBytes! = null;
        iv: SecretBytes! = null;
        try {
            // Direct options are validated before any secret is resolved.
            serCheck(__k_ser_check_export(key, 2, serEncodingId(encoding), serFormatId(format),
                protection, &params[0u], &limits[0u]));
            if (encrypted) {
                password = _resolve(EncryptionInputKind::Password, true, format, inputs, callback);
                if (password == null) throw CryptoMissingInputException();
                salt = _resolve(EncryptionInputKind::Salt, true, format, inputs, callback);
                iv = _resolve(EncryptionInputKind::Iv, true, format, inputs, callback);
                if (salt != null) {
                    params[6u] = (unsigned long) salt.size();
                    serCheck(__k_ser_check_export(key, 2, serEncodingId(encoding),
                        serFormatId(format), protection, &params[0u], &limits[0u]));
                }
                if (iv != null && iv.size() != 16u) throw CryptoInvalidInputException();
            }
            pw: const unsigned byte* = null;
            pwLen: unsigned long = 0uL;
            if (password != null) {
                pwLen = (unsigned long) password.size();
                pw = pwkdfData(password._data);
            }
            saltPtr: const unsigned byte* = null;
            if (salt != null) saltPtr = pwkdfData(salt._data);
            ivPtr: const unsigned byte* = null;
            if (iv != null) ivPtr = pwkdfData(iv._data);
            status: int = 0;
            buffer: NativeSerBuffer* = __k_ser_export_private(key, serEncodingId(encoding),
                serFormatId(format), protection, &params[0u], pw, pwLen, saltPtr, ivPtr,
                &limits[0u], &status);
            if (status != 0 || buffer == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            return serTake(buffer);
        } finally {
            delete password;
            delete salt;
            delete iv;
            delete params;
            delete limits;
        }
    }

    static _exportPublic(key: NativeAsymmetricKey*, options: PublicKeyExportOptions)
            : unsigned byte[]! throws(CryptoException) {
        encoding: CryptoEncoding = options.encoding();
        format: CryptoFormat = options.format();
        if (encoding == CryptoEncoding::Auto) encoding = CryptoEncoding::Pem;
        if (format == CryptoFormat::Auto) format = CryptoFormat::Spki;
        status: int = 0;
        buffer: NativeSerBuffer* = __k_ser_export_public(key, serEncodingId(encoding),
            serFormatId(format), &status);
        if (status != 0 || buffer == null) {
            if (status == 0) status = -2;
            serCheck(status);
        }
        return serTake(buffer);
    }

    // The five typed constructors below exist because owner constructors are private.
    static _rsaKeyPair(native: NativeAsymmetricKey*) : RsaKeyPair! throws(CryptoException) {
        return new RsaKeyPair(native, _publicHalf(native), AsymmetricKeyType::Rsa);
    }
    static _ecKeyPair(native: NativeAsymmetricKey*) : EcKeyPair! throws(CryptoException) {
        return new EcKeyPair(native, _publicHalf(native), AsymmetricKeyType::Ec);
    }
    static _edKeyPair(native: NativeAsymmetricKey*) : EdKeyPair! throws(CryptoException) {
        t: AsymmetricKeyType = _typeOfKind(__k_ser_kind(native));
        return new EdKeyPair(native, _publicHalf(native), t);
    }
    static _xKeyPair(native: NativeAsymmetricKey*) : XKeyPair! throws(CryptoException) {
        t: AsymmetricKeyType = _typeOfKind(__k_ser_kind(native));
        return new XKeyPair(native, _publicHalf(native), t);
    }
public:
    /** Classifies without credentials; reports whether the record is encrypted and its KDF cost. */
    static inspect(data: const unsigned byte[], options: KeyLoadOptions)
            : KeyEncodingInfo throws(CryptoException) {
        limits: unsigned long[]! = options.policy().toArray();
        info: unsigned long[]! = new unsigned long[12u];
        try {
            serCheck(__k_ser_inspect(pwkdfData(data), (unsigned long) data.size,
                serEncodingId(options.encoding()), serFormatId(options.format()),
                &limits[0u], &info[0u]));
            kdf: Pbes2Kdf = Pbes2Kdf::Pbkdf2;
            if (info[3u] == 2uL) kdf = Pbes2Kdf::Scrypt;
            return KeyEncodingInfo(info[2u] != 0uL, info[10u] == 2uL, kdf, info[6u], info[9u]);
        } finally {
            delete limits;
            delete info;
        }
    }

    // ---- Public key export / load ----

    static exportPublic(key: const OwnedPublicKey&, options: PublicKeyExportOptions)
            : unsigned byte[]! throws(CryptoException) {
        return _exportPublic(key._native, options);
    }

    /** Public half of a private key, exported without extracting an owner. */
    static exportPublicOf(key: const OwnedPrivateKey&, options: PublicKeyExportOptions)
            : unsigned byte[]! throws(CryptoException) {
        return _exportPublic(key._native, options);
    }

    static loadPublic(data: const unsigned byte[], options: KeyLoadOptions)
            : PublicKey! throws(CryptoException) {
        return _wrapPublic(_loadPublicNative(data, options.encoding(), options.format(),
            options.policy(), 0, 0, String("")));
    }

    static loadRsaPublic(data: const unsigned byte[], options: KeyLoadOptions)
            : RsaPublicKey! throws(CryptoException) {
        return new RsaPublicKey(_loadPublicNative(data, options.encoding(), options.format(),
            options.policy(), 1, 0, String("")), AsymmetricKeyType::Rsa);
    }
    static loadEcPublic(data: const unsigned byte[], options: KeyLoadOptions)
            : EcPublicKey! throws(CryptoException) {
        return new EcPublicKey(_loadPublicNative(data, options.encoding(), options.format(),
            options.policy(), 2, 0, String("")), AsymmetricKeyType::Ec);
    }
    static loadEdPublic(data: const unsigned byte[], options: KeyLoadOptions)
            : EdPublicKey! throws(CryptoException) {
        native: NativeAsymmetricKey* = _loadPublicNative(data, options.encoding(),
            options.format(), options.policy(), 3, 0, String(""));
        return new EdPublicKey(native, _typeOfKind(__k_ser_kind(native)));
    }
    static loadXPublic(data: const unsigned byte[], options: KeyLoadOptions)
            : XPublicKey! throws(CryptoException) {
        native: NativeAsymmetricKey* = _loadPublicNative(data, options.encoding(),
            options.format(), options.policy(), 4, 0, String(""));
        return new XPublicKey(native, _typeOfKind(__k_ser_kind(native)));
    }

    /** Raw public key: Ed/X key bytes, or an EC point (curve required for Ec). */
    static loadRawPublic(keyType: AsymmetricKeyType, curve: const String&,
            data: const unsigned byte[], policy: CryptoLoadPolicy)
            : PublicKey! throws(CryptoException) {
        return _wrapPublic(_loadPublicNative(data, CryptoEncoding::Raw, CryptoFormat::Raw,
            policy, 0, serKindId(keyType), curve));
    }

    // ---- Private key export ----

    /** Explicit plaintext export: the result is a SecretBytes. */
    static exportPrivateUnencrypted(key: const OwnedPrivateKey&, options: PrivateKeyExportOptions)
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        plain: unsigned byte[]! = null;
        try {
            plain = _exportPrivate(key._native, options, false, inputs, callback);
            return SecretBytes::copyOf(plain);
        } finally {
            if (plain != null) {
                serWipe(plain);
                delete plain;
            }
            delete inputs;
            delete callback;
        }
    }

    /**
     * PBES2-encrypted PKCS#8 export. The password is required (direct or callback); salt
     * and IV may be supplied directly or by the callback, otherwise they are generated.
     */
    static exportPrivateEncrypted(key: const OwnedPrivateKey&, options: PrivateKeyExportOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        return _exportPrivate(key._native, options, true, inputs, callback);
    }
    static exportPrivateEncrypted(key: const OwnedPrivateKey&, options: PrivateKeyExportOptions,
            inputs: const EncryptionInputs&) : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportPrivateEncrypted(key, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static exportPrivateEncrypted(key: const OwnedPrivateKey&, options: PrivateKeyExportOptions,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return exportPrivateEncrypted(key, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Neither inputs nor callback: the required password is missing, never a plaintext export. */
    static exportPrivateEncrypted(key: const OwnedPrivateKey&, options: PrivateKeyExportOptions)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportPrivateEncrypted(key, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    // ---- Private key load ----

    static loadPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : PrivateKey! throws(CryptoException) {
        return _wrapPrivate(_loadPrivateNative(data, options.encoding(), options.format(),
            options.policy(), 0, 0, String(""), inputs, callback));
    }
    static loadPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&) : PrivateKey! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadPrivate(data, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            callback: EncryptionInputCallback&) : PrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadPrivate(data, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static loadPrivate(data: const unsigned byte[], options: KeyLoadOptions)
            : PrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadPrivate(data, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    /** Raw private key bytes (Ed/X families). */
    static loadRawPrivate(keyType: AsymmetricKeyType, data: const unsigned byte[],
            policy: CryptoLoadPolicy) : PrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return _wrapPrivate(_loadPrivateNative(data, CryptoEncoding::Raw, CryptoFormat::Raw,
                policy, 0, serKindId(keyType), String(""), inputs, callback));
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static loadRsaPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : RsaPrivateKey! throws(CryptoException) {
        return new RsaPrivateKey(_loadPrivateNative(data, options.encoding(), options.format(),
            options.policy(), 1, 0, String(""), inputs, callback), AsymmetricKeyType::Rsa);
    }
    static loadEcPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : EcPrivateKey! throws(CryptoException) {
        return new EcPrivateKey(_loadPrivateNative(data, options.encoding(), options.format(),
            options.policy(), 2, 0, String(""), inputs, callback), AsymmetricKeyType::Ec);
    }
    static loadEdPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : EdPrivateKey! throws(CryptoException) {
        native: NativeAsymmetricKey* = _loadPrivateNative(data, options.encoding(),
            options.format(), options.policy(), 3, 0, String(""), inputs, callback);
        return new EdPrivateKey(native, _typeOfKind(__k_ser_kind(native)));
    }
    static loadXPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : XPrivateKey! throws(CryptoException) {
        native: NativeAsymmetricKey* = _loadPrivateNative(data, options.encoding(),
            options.format(), options.policy(), 4, 0, String(""), inputs, callback);
        return new XPrivateKey(native, _typeOfKind(__k_ser_kind(native)));
    }

    // ---- Keypair reconstruction (public half is public-only) ----

    static loadRsaKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : RsaKeyPair! throws(CryptoException) {
        return _rsaKeyPair(_loadPrivateNative(data, options.encoding(), options.format(),
            options.policy(), 1, 0, String(""), inputs, callback));
    }
    static loadEcKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : EcKeyPair! throws(CryptoException) {
        return _ecKeyPair(_loadPrivateNative(data, options.encoding(), options.format(),
            options.policy(), 2, 0, String(""), inputs, callback));
    }
    static loadEdKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : EdKeyPair! throws(CryptoException) {
        return _edKeyPair(_loadPrivateNative(data, options.encoding(), options.format(),
            options.policy(), 3, 0, String(""), inputs, callback));
    }
    static loadXKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : XKeyPair! throws(CryptoException) {
        return _xKeyPair(_loadPrivateNative(data, options.encoding(), options.format(),
            options.policy(), 4, 0, String(""), inputs, callback));
    }

    /** Any supported private-key family, reconstructed as the matching typed keypair. */
    static loadKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : AsymmetricKeyPair! throws(CryptoException) {
        native: NativeAsymmetricKey* = _loadPrivateNative(data, options.encoding(),
            options.format(), options.policy(), 0, 0, String(""), inputs, callback);
        kind: int = __k_ser_kind(native);
        pair: AsymmetricKeyPair! = null;
        if (kind == 1) pair = _rsaKeyPair(native);
        else if (kind == 2) pair = _ecKeyPair(native);
        else if (kind == 5 || kind == 6) pair = _edKeyPair(native);
        else pair = _xKeyPair(native);
        return pair;
    }

    static loadRsaPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&) : RsaPrivateKey! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadRsaPrivate(data, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadRsaPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            callback: EncryptionInputCallback&) : RsaPrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadRsaPrivate(data, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadRsaPrivate(data: const unsigned byte[], options: KeyLoadOptions)
            : RsaPrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadRsaPrivate(data, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static loadEcPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&) : EcPrivateKey! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEcPrivate(data, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadEcPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            callback: EncryptionInputCallback&) : EcPrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadEcPrivate(data, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadEcPrivate(data: const unsigned byte[], options: KeyLoadOptions)
            : EcPrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEcPrivate(data, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static loadEdPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&) : EdPrivateKey! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEdPrivate(data, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadEdPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            callback: EncryptionInputCallback&) : EdPrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadEdPrivate(data, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadEdPrivate(data: const unsigned byte[], options: KeyLoadOptions)
            : EdPrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEdPrivate(data, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static loadXPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&) : XPrivateKey! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadXPrivate(data, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadXPrivate(data: const unsigned byte[], options: KeyLoadOptions,
            callback: EncryptionInputCallback&) : XPrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadXPrivate(data, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadXPrivate(data: const unsigned byte[], options: KeyLoadOptions)
            : XPrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadXPrivate(data, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static loadRsaKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&) : RsaKeyPair! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadRsaKeyPair(data, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadRsaKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            callback: EncryptionInputCallback&) : RsaKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadRsaKeyPair(data, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadRsaKeyPair(data: const unsigned byte[], options: KeyLoadOptions)
            : RsaKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadRsaKeyPair(data, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static loadEcKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&) : EcKeyPair! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEcKeyPair(data, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadEcKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            callback: EncryptionInputCallback&) : EcKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadEcKeyPair(data, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadEcKeyPair(data: const unsigned byte[], options: KeyLoadOptions)
            : EcKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEcKeyPair(data, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static loadEdKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&) : EdKeyPair! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEdKeyPair(data, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadEdKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            callback: EncryptionInputCallback&) : EdKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadEdKeyPair(data, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadEdKeyPair(data: const unsigned byte[], options: KeyLoadOptions)
            : EdKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEdKeyPair(data, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static loadXKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&) : XKeyPair! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadXKeyPair(data, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadXKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            callback: EncryptionInputCallback&) : XKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadXKeyPair(data, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadXKeyPair(data: const unsigned byte[], options: KeyLoadOptions)
            : XKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadXKeyPair(data, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static loadKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            inputs: const EncryptionInputs&) : AsymmetricKeyPair! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadKeyPair(data, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadKeyPair(data: const unsigned byte[], options: KeyLoadOptions,
            callback: EncryptionInputCallback&) : AsymmetricKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadKeyPair(data, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadKeyPair(data: const unsigned byte[], options: KeyLoadOptions)
            : AsymmetricKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadKeyPair(data, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
}
