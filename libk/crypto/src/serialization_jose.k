/*
 * K Language standard library -- JOSE serialization: JWK, JWK Set, JWE (dir, A256KW,
 * PBES2-HS512+A256KW; compact and flattened) and AES key wrap (RFC 3394 / RFC 5649)
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

private struct NativeJoseBuf {}
private struct NativeJoseSet {}
private struct NativeJoseBuilder {}
private struct NativeJoseInfo {}

@ffi::Extern("C") private __k_jose_buf_size(b: const NativeJoseBuf*) : unsigned long;
@ffi::Extern("C") private __k_jose_buf_copy(b: const NativeJoseBuf*, out: unsigned byte*);
@ffi::Extern("C") private __k_jose_buf_copy_text(b: const NativeJoseBuf*, out: unsigned byte*);
@ffi::Extern("C") private __k_jose_buf_release(b: NativeJoseBuf*);

@ffi::Extern("C") private __k_jose_jwk_import_pkey(json: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, hasPrivate: int*, status: int*) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_jose_jwk_import_oct(json: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_jwk_export_pkey(key: NativeAsymmetricKey*, includePrivate: int,
    kid: const unsigned byte*, status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_jwk_export_oct(key: const unsigned byte*, length: unsigned long,
    kid: const unsigned byte*, status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_jwk_peek(json: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, kty: int*, status: int*) : NativeJoseBuf*;

@ffi::Extern("C") private __k_jose_set_import(json: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, status: int*) : NativeJoseSet*;
@ffi::Extern("C") private __k_jose_set_count(s: const NativeJoseSet*) : unsigned long;
@ffi::Extern("C") private __k_jose_set_kty(s: const NativeJoseSet*, index: unsigned long) : int;
@ffi::Extern("C") private __k_jose_set_private(s: const NativeJoseSet*, index: unsigned long) : int;
@ffi::Extern("C") private __k_jose_set_kid(s: const NativeJoseSet*, index: unsigned long,
    status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_set_pkey(s: const NativeJoseSet*, index: unsigned long) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_jose_set_oct(s: const NativeJoseSet*, index: unsigned long,
    status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_set_free(s: NativeJoseSet*);

@ffi::Extern("C") private __k_jose_builder_new() : NativeJoseBuilder*;
@ffi::Extern("C") private __k_jose_builder_free(b: NativeJoseBuilder*);
@ffi::Extern("C") private __k_jose_builder_count(b: const NativeJoseBuilder*) : unsigned long;
@ffi::Extern("C") private __k_jose_builder_add_pkey(b: NativeJoseBuilder*, key: NativeAsymmetricKey*,
    isPrivate: int, kid: const unsigned byte*) : int;
@ffi::Extern("C") private __k_jose_builder_add_oct(b: NativeJoseBuilder*, key: const unsigned byte*,
    length: unsigned long, kid: const unsigned byte*) : int;
@ffi::Extern("C") private __k_jose_builder_export(b: const NativeJoseBuilder*, includePrivate: int,
    limits: const unsigned long*, status: int*) : NativeJoseBuf*;

@ffi::Extern("C") private __k_jose_aes_kw(unwrap: int, padded: int, limits: const unsigned long*,
    kek: const unsigned byte*, kekLength: unsigned long, data: const unsigned byte*,
    dataLength: unsigned long, status: int*) : NativeJoseBuf*;

@ffi::Extern("C") private __k_jose_jwe_inspect(jwe: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, nums: unsigned long*, status: int*) : NativeJoseInfo*;
@ffi::Extern("C") private __k_jose_info_text(info: const NativeJoseInfo*, which: int,
    status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_info_free(info: NativeJoseInfo*);
@ffi::Extern("C") private __k_jose_jwe_encrypt(p: const unsigned long*, kid: const unsigned byte*,
    cty: const unsigned byte*, typ: const unsigned byte*, p2s: const unsigned byte*,
    iv: const unsigned byte*, cek: const unsigned byte*, key: const unsigned byte*,
    keyLength: unsigned long, plaintext: const unsigned byte*, plaintextLength: unsigned long,
    limits: const unsigned long*, status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_jwe_decrypt(jwe: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, expectedAlg: int, key: const unsigned byte*,
    keyLength: unsigned long, status: int*) : NativeJoseBuf*;

// ---- Shared helpers ----------------------------------------------------------

private joseStatus(status: int, handle: NativeJoseBuf*) throws(CryptoException) {
    if (status == 0 && handle != null) return;
    if (handle != null) __k_jose_buf_release(handle);
    code: int = status;
    if (code == 0) code = -2;
    serCheck(code);
}

/** Copies a native buffer into a K array and releases the handle. */
private joseTake(handle: NativeJoseBuf*, status: int) : unsigned byte[]! throws(CryptoException) {
    joseStatus(status, handle);
    try {
        size: unsigned long = __k_jose_buf_size(handle);
        if (size > 0x7FFFFFF0uL) throw CryptoLimitException();
        result: unsigned byte[]! = new unsigned byte[(unsigned int) size];
        if (size != 0uL) __k_jose_buf_copy(handle, &result[0u]);
        return result;
    } finally {
        __k_jose_buf_release(handle);
    }
}

/** Copies a native buffer into a SecretBytes (the intermediate copy is wiped). */
private joseTakeSecret(handle: NativeJoseBuf*, status: int) : SecretBytes! throws(CryptoException) {
    plain: unsigned byte[]! = joseTake(handle, status);
    try {
        return SecretBytes::copyOf(plain);
    } finally {
        serWipe(plain);
        delete plain;
    }
}

private joseText(handle: NativeJoseBuf*, status: int) : String throws(CryptoException) {
    joseStatus(status, handle);
    size: unsigned long = __k_jose_buf_size(handle);
    bytes: unsigned byte[]! = new unsigned byte[(unsigned int) size + 1u];
    __k_jose_buf_copy_text(handle, &bytes[0u]);
    __k_jose_buf_release(handle);
    return String(bytes);
}

private joseCopy(bytes: const unsigned byte[]) : unsigned byte[]! {
    result: unsigned byte[]! = new unsigned byte[bytes.size];
    i: unsigned int = 0u;
    while (i < bytes.size) {
        result[i] = bytes[i];
        ++i;
    }
    return result;
}

/** UTF-8 text including its terminator. */
private joseEmptyText() : unsigned byte[]! {
    result: unsigned byte[]! = new unsigned byte[1u];
    result[0u] = 0;
    return result;
}

private joseTextOf(bytes: const unsigned byte[]) : String {
    return String(joseCopy(bytes));
}

/** Pointer to a terminated text, or null when the text is empty. */
private joseTextPtr(bytes: const unsigned byte[]) : const unsigned byte* {
    if (bytes.size <= 1u) return null;
    return &bytes[0u];
}

/** Header-like text: printable ASCII, at most 256 characters. */
private joseCheckText(bytes: const unsigned byte[]) throws(CryptoException) {
    if (bytes.size == 0u) return;
    if (bytes.size > 257u) throw CryptoInvalidInputException();
    i: unsigned int = 0u;
    while (i + 1u < bytes.size) {
        if (bytes[i] < 0x20 || bytes[i] > 0x7e) throw CryptoInvalidInputException();
        ++i;
    }
}

private joseMin(a: unsigned long, b: unsigned long) : unsigned long {
    if (a == 0uL) return b;
    if (b == 0uL) return a;
    if (a < b) return a;
    return b;
}

private joseEff(value: unsigned long, fallback: unsigned long) : unsigned long {
    if (value == 0uL) return fallback;
    return value;
}

/**
 * JOSE-specific limits beyond CryptoLoadPolicy. Zero selects the native default
 * (members 4096, secret 4096 bytes, payload 1 MiB, PBES2 iteration count 1000..1000000,
 * PBES2 salt input 8..64 bytes). Where CryptoLoadPolicy sets the same bound
 * (maxDecoded = payload, maxCpu = PBES2 iteration count, maxSalt = PBES2 salt) the
 * stricter of the two applies.
 */
public final struct JoseLimits {
private:
    _maxMembers: unsigned long;
    _maxSecret: unsigned long;
    _maxPlaintext: unsigned long;
    _minP2c: unsigned long;
    _maxP2c: unsigned long;
    _minP2s: unsigned long;
    _maxP2s: unsigned long;
public:
    JoseLimits(maxMembers: unsigned long, maxSecret: unsigned long, maxPlaintext: unsigned long,
               minP2c: unsigned long, maxP2c: unsigned long, minP2s: unsigned long,
               maxP2s: unsigned long)
        : _maxMembers(maxMembers), _maxSecret(maxSecret), _maxPlaintext(maxPlaintext),
          _minP2c(minP2c), _maxP2c(maxP2c), _minP2s(minP2s), _maxP2s(maxP2s) {}
    static defaults() : JoseLimits { return JoseLimits(0uL, 0uL, 0uL, 0uL, 0uL, 0uL, 0uL); }

    const withMaxMembers(v: unsigned long) : JoseLimits {
        return JoseLimits(v, _maxSecret, _maxPlaintext, _minP2c, _maxP2c, _minP2s, _maxP2s);
    }
    const withMaxSecret(v: unsigned long) : JoseLimits {
        return JoseLimits(_maxMembers, v, _maxPlaintext, _minP2c, _maxP2c, _minP2s, _maxP2s);
    }
    const withMaxPlaintext(v: unsigned long) : JoseLimits {
        return JoseLimits(_maxMembers, _maxSecret, v, _minP2c, _maxP2c, _minP2s, _maxP2s);
    }
    const withIterations(minimum: unsigned long, maximum: unsigned long) : JoseLimits {
        return JoseLimits(_maxMembers, _maxSecret, _maxPlaintext, minimum, maximum, _minP2s, _maxP2s);
    }
    const withSaltSize(minimum: unsigned long, maximum: unsigned long) : JoseLimits {
        return JoseLimits(_maxMembers, _maxSecret, _maxPlaintext, _minP2c, _maxP2c, minimum, maximum);
    }

    const maxMembers() : unsigned long { return _maxMembers; }
    const maxSecret() : unsigned long { return _maxSecret; }
    const maxPlaintext() : unsigned long { return _maxPlaintext; }
    const minIterations() : unsigned long { return _minP2c; }
    const maxIterations() : unsigned long { return _maxP2c; }
    const minSaltSize() : unsigned long { return _minP2s; }
    const maxSaltSize() : unsigned long { return _maxP2s; }
}

/** Layout of the native unsigned long[13] limits array of serialization_json_ffi.cpp. */
private joseLimits(policy: CryptoLoadPolicy, extra: JoseLimits) : unsigned long[]! {
    a: unsigned long[]! = new unsigned long[13u];
    a[0u] = policy.maxInput();
    a[1u] = joseMin(policy.maxDecoded(), extra.maxPlaintext());
    a[2u] = policy.maxDepth();
    a[3u] = extra.maxMembers();
    a[4u] = policy.maxEntries();
    a[5u] = extra.maxSecret();
    a[6u] = policy.maxPassword();
    a[7u] = policy.minRsaBits();
    a[8u] = policy.maxRsaBits();
    a[9u] = extra.minIterations();
    a[10u] = joseMin(policy.maxCpu(), extra.maxIterations());
    a[11u] = extra.minSaltSize();
    a[12u] = joseMin(policy.maxSalt(), extra.maxSaltSize());
    return a;
}

private joseDefaultLimits(policy: CryptoLoadPolicy) : unsigned long[]! {
    return joseLimits(policy, JoseLimits::defaults());
}

private joseDirectSize(inputs: const EncryptionInputs&, kind: EncryptionInputKind) : unsigned long {
    value: SecretBytes! = inputs.copy(kind);
    if (value == null) return 0uL;
    size: unsigned long = (unsigned long) value.size();
    delete value;
    return size;
}

private joseKekSizeOk(size: unsigned long) : bool {
    return size == 16uL || size == 24uL || size == 32uL;
}

// ---- JWE ---------------------------------------------------------------------

/** JWE key management algorithms (content encryption is always A256GCM). */
public enum JweAlgorithm {
    /** Direct use of a 32-byte content key (ContentKey input). */
    Dir;
    /** AES-256 key wrap with a 32-byte key encryption key (KeyEncryptionKey input). */
    A256Kw;
    /** PBES2-HS512+A256KW with a password (Password input, any length including empty). */
    Pbes2Hs512A256Kw;
}

public enum JweForm {
    Compact;
    Flattened;
}

private joseAlgId(a: JweAlgorithm) : int {
    if (a == JweAlgorithm::Dir) return 1;
    if (a == JweAlgorithm::A256Kw) return 2;
    return 3;
}

private joseAlgOfId(id: int) : JweAlgorithm {
    if (id == 1) return JweAlgorithm::Dir;
    if (id == 2) return JweAlgorithm::A256Kw;
    return JweAlgorithm::Pbes2Hs512A256Kw;
}

private joseAlgName(id: int) : String {
    if (id == 1) return String("dir");
    if (id == 2) return String("A256KW");
    return String("PBES2-HS512+A256KW");
}

/**
 * JWE encryption options. Defaults: compact form, 600000 PBES2 iterations, 16-byte PBES2
 * salt input (generated when no Salt input is given), no kid/cty/typ.
 */
public final class JweEncryptOptions {
    friend JweSerialization;
private:
    _alg: JweAlgorithm;
    _form: JweForm;
    _iterations: unsigned long;
    _saltSize: unsigned long;
    _kid: unsigned byte[]!;
    _cty: unsigned byte[]!;
    _typ: unsigned byte[]!;
    _policy: CryptoLoadPolicy;
    _limits: JoseLimits;

    JweEncryptOptions(other: const JweEncryptOptions&) -> delete;
    operator =(other: const JweEncryptOptions&) -> delete;
public:
    JweEncryptOptions(algorithm: JweAlgorithm)
        : _alg(algorithm), _form(JweForm::Compact), _iterations(600000uL), _saltSize(16uL),
          _policy(CryptoLoadPolicy::defaults()), _limits(JoseLimits::defaults()) {
        _kid = joseEmptyText();
        _cty = joseEmptyText();
        _typ = joseEmptyText();
    }
    ~JweEncryptOptions() {
        delete _kid;
        delete _cty;
        delete _typ;
    }

    setForm(v: JweForm) : JweEncryptOptions& { _form = v; return this; }
    /** PBES2 iteration count (p2c). */
    setIterations(v: unsigned long) : JweEncryptOptions& { _iterations = v; return this; }
    /** Size of the generated PBES2 salt input. Ignored when a Salt input is supplied. */
    setSaltSize(v: unsigned long) : JweEncryptOptions& { _saltSize = v; return this; }
    setKeyId(v: const String&) : JweEncryptOptions& { delete _kid; _kid = v.toUtf8(); return this; }
    setContentType(v: const String&) : JweEncryptOptions& { delete _cty; _cty = v.toUtf8(); return this; }
    setType(v: const String&) : JweEncryptOptions& { delete _typ; _typ = v.toUtf8(); return this; }
    setPolicy(v: CryptoLoadPolicy) : JweEncryptOptions& { _policy = v; return this; }
    setLimits(v: JoseLimits) : JweEncryptOptions& { _limits = v; return this; }

    const algorithm() : JweAlgorithm { return _alg; }
    const form() : JweForm { return _form; }
    const iterations() : unsigned long { return _iterations; }
    const saltSize() : unsigned long { return _saltSize; }
    const keyId() : String { return joseTextOf(_kid); }
    const contentType() : String { return joseTextOf(_cty); }
    const type() : String { return joseTextOf(_typ); }
    const policy() : CryptoLoadPolicy { return _policy; }
    const limits() : JoseLimits { return _limits; }
}

/** JWE load options: limits and optional no-downgrade / content type requirements. */
public final class JweLoadOptions {
    friend JweSerialization;
private:
    _requireAlg: bool;
    _alg: JweAlgorithm;
    _cty: unsigned byte[]!;
    _policy: CryptoLoadPolicy;
    _limits: JoseLimits;

    JweLoadOptions(other: const JweLoadOptions&) -> delete;
    operator =(other: const JweLoadOptions&) -> delete;
public:
    JweLoadOptions()
        : _requireAlg(false), _alg(JweAlgorithm::Dir), _policy(CryptoLoadPolicy::defaults()),
          _limits(JoseLimits::defaults()) {
        _cty = joseEmptyText();
    }
    ~JweLoadOptions() { delete _cty; }

    /** Rejects any other algorithm before a credential is requested (no downgrade). */
    requireAlgorithm(v: JweAlgorithm) : JweLoadOptions& { _requireAlg = true; _alg = v; return this; }
    /** Rejects a JWE whose cty header is present and different. */
    requireContentType(v: const String&) : JweLoadOptions& { delete _cty; _cty = v.toUtf8(); return this; }
    setPolicy(v: CryptoLoadPolicy) : JweLoadOptions& { _policy = v; return this; }
    setLimits(v: JoseLimits) : JweLoadOptions& { _limits = v; return this; }

    const policy() : CryptoLoadPolicy { return _policy; }
    const limits() : JoseLimits { return _limits; }
}

/** Public protected-header metadata of a JWE, available without any credential. */
public final class JweInfo {
private:
    _alg: JweAlgorithm;
    _form: JweForm;
    _iterations: unsigned long;
    _saltSize: unsigned long;
    _kid: String;
    _cty: String;
    _typ: String;
public:
    JweInfo(algorithm: JweAlgorithm, form: JweForm, iterations: unsigned long,
            saltSize: unsigned long, kid: const String&, cty: const String&, typ: const String&)
        : _alg(algorithm), _form(form), _iterations(iterations), _saltSize(saltSize),
          _kid(kid), _cty(cty), _typ(typ) {}
    const algorithm() : JweAlgorithm { return _alg; }
    const form() : JweForm { return _form; }
    /** PBES2 iteration count, zero for other algorithms. */
    const iterations() : unsigned long { return _iterations; }
    /** PBES2 salt input size, zero for other algorithms. */
    const saltSize() : unsigned long { return _saltSize; }
    const keyId() : String { return String(_kid); }
    const contentType() : String { return String(_cty); }
    const type() : String { return String(_typ); }
}

/**
 * Generic JWE (RFC 7516) encryption and decryption of a byte payload.
 * Credentials: dir -> ContentKey (32 bytes); A256KW -> KeyEncryptionKey (32 bytes);
 * PBES2 -> Password (any length, an empty password is valid and distinct from absent).
 * Optional inputs: Iv (12 bytes) for every algorithm, Salt (PBES2 salt input) and, for
 * A256KW and PBES2, an expert direct-only ContentKey (32-byte CEK). Every public option is
 * validated before any callback runs; decryption inspects the header first so a
 * credential is only requested for a JWE that passed the bounds.
 */
public final class JweSerialization {
    friend JsonWebKeySerialization;
    friend JsonWebKeySet;
    friend JsonWebKeySetBuilder;
    friend SecretKeySerialization;
private:
    static _keyKind(alg: int) : EncryptionInputKind {
        if (alg == 1) return EncryptionInputKind::ContentKey;
        if (alg == 2) return EncryptionInputKind::KeyEncryptionKey;
        return EncryptionInputKind::Password;
    }

    static _checkKeySize(alg: int, size: unsigned long, maxPassword: unsigned long)
            throws(CryptoException) {
        if (alg == 3) {
            if (size > maxPassword) throw CryptoLimitException();
        } else if (size != 32uL) {
            throw CryptoInvalidInputException();
        }
    }

    static _encrypt(plaintext: const unsigned byte[], options: const JweEncryptOptions&,
            cty: const String&, object: const String&, format: CryptoFormat,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        algId: int = joseAlgId(options._alg);
        algName: String = joseAlgName(algId);
        limits: unsigned long[]! = joseLimits(options._policy, options._limits);
        ctyBytes: unsigned byte[]! = null;
        params: unsigned long[]! = new unsigned long[6u];
        key: SecretBytes! = null;
        cek: SecretBytes! = null;
        salt: SecretBytes! = null;
        iv: SecretBytes! = null;
        generated: unsigned byte[]! = null;
        try {
            joseCheckText(options._kid);
            joseCheckText(options._typ);
            if (cty.size() != 0u) ctyBytes = cty.toUtf8();
            else ctyBytes = joseCopy(options._cty);
            joseCheckText(ctyBytes);
            if ((unsigned long) plaintext.size > joseEff(limits[1u], 1048576uL)) throw CryptoLimitException();

            p2c: unsigned long = 0uL;
            minSalt: unsigned long = joseEff(limits[11u], 8uL);
            maxSalt: unsigned long = joseEff(limits[12u], 64uL);
            maxPassword: unsigned long = joseEff(limits[6u], 1024uL);
            if (algId == 3) {
                p2c = options._iterations;
                if (p2c < joseEff(limits[9u], 1000uL) || p2c > joseEff(limits[10u], 1000000uL))
                    throw CryptoLimitException();
                saltSize: unsigned long = options._saltSize;
                if (inputs.has(EncryptionInputKind::Salt))
                    saltSize = joseDirectSize(inputs, EncryptionInputKind::Salt);
                if (saltSize < minSalt || saltSize > maxSalt) throw CryptoLimitException();
            }
            keyKind: EncryptionInputKind = _keyKind(algId);
            if (inputs.has(keyKind))
                _checkKeySize(algId, joseDirectSize(inputs, keyKind), maxPassword);
            if (algId != 1 && inputs.has(EncryptionInputKind::ContentKey) &&
                joseDirectSize(inputs, EncryptionInputKind::ContentKey) != 32uL)
                throw CryptoInvalidInputException();
            if (inputs.has(EncryptionInputKind::Iv) &&
                joseDirectSize(inputs, EncryptionInputKind::Iv) != 12uL)
                throw CryptoInvalidInputException();

            minKey: unsigned long = 32uL;
            maxKey: unsigned long = 32uL;
            if (algId == 3) {
                minKey = 0uL;
                maxKey = maxPassword;
            }
            key = AsymmetricKeySerialization::_resolveDetailed(keyKind, true, format,
                CryptoProtection::Jwe, algName, object, minKey, maxKey, p2c, inputs, callback);
            if (key == null) throw CryptoMissingInputException();
            _checkKeySize(algId, (unsigned long) key.size(), maxPassword);

            if (algId != 1) {
                cek = inputs.copy(EncryptionInputKind::ContentKey);
                if (cek != null && cek.size() != 32u) throw CryptoInvalidInputException();
            }
            p2sLen: unsigned long = 0uL;
            saltPtr: const unsigned byte* = null;
            if (algId == 3) {
                salt = AsymmetricKeySerialization::_resolveDetailed(EncryptionInputKind::Salt, true,
                    format, CryptoProtection::Jwe, algName, object, minSalt, maxSalt, p2c,
                    inputs, callback);
                if (salt != null) {
                    if ((unsigned long) salt.size() < minSalt || (unsigned long) salt.size() > maxSalt)
                        throw CryptoLimitException();
                    p2sLen = (unsigned long) salt.size();
                    saltPtr = pwkdfData(salt._data);
                } else {
                    generated = new unsigned byte[(unsigned int) options._saltSize];
                    if (options._saltSize != 0uL)
                        serCheckRandom(&generated[0u], (unsigned int) options._saltSize);
                    p2sLen = options._saltSize;
                    saltPtr = pwkdfData(generated);
                }
            }
            iv = AsymmetricKeySerialization::_resolveDetailed(EncryptionInputKind::Iv, true, format,
                CryptoProtection::Jwe, algName, object, 12uL, 12uL, 0uL, inputs, callback);
            if (iv != null && iv.size() != 12u) throw CryptoInvalidInputException();

            params[0u] = (unsigned long) algId;
            params[1u] = 0uL;
            if (options._form == JweForm::Flattened) params[1u] = 1uL;
            params[2u] = p2c;
            params[3u] = p2sLen;
            params[4u] = 0uL;
            ivPtr: const unsigned byte* = null;
            if (iv != null) {
                params[4u] = 12uL;
                ivPtr = pwkdfData(iv._data);
            }
            params[5u] = 0uL;
            cekPtr: const unsigned byte* = null;
            if (cek != null) {
                params[5u] = 32uL;
                cekPtr = pwkdfData(cek._data);
            }
            status: int = 0;
            handle: NativeJoseBuf* = __k_jose_jwe_encrypt(&params[0u], joseTextPtr(options._kid),
                joseTextPtr(ctyBytes), joseTextPtr(options._typ), saltPtr, ivPtr, cekPtr,
                pwkdfData(key._data), (unsigned long) key.size(), pwkdfData(plaintext),
                (unsigned long) plaintext.size, &limits[0u], &status);
            return joseTake(handle, status);
        } finally {
            if (generated != null) {
                serWipe(generated);
                delete generated;
            }
            delete key;
            delete cek;
            delete salt;
            delete iv;
            delete ctyBytes;
            delete params;
            delete limits;
        }
    }

    static _decrypt(jwe: const unsigned byte[], options: const JweLoadOptions&,
            expectCty: const String&, object: const String&, format: CryptoFormat,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        limits: unsigned long[]! = joseLimits(options._policy, options._limits);
        nums: unsigned long[]! = new unsigned long[4u];
        info: NativeJoseInfo* = null;
        key: SecretBytes! = null;
        try {
            status: int = 0;
            info = __k_jose_jwe_inspect(pwkdfData(jwe), (unsigned long) jwe.size, &limits[0u],
                &nums[0u], &status);
            if (status != 0 || info == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            algId: int = (int) nums[0u];
            if (options._requireAlg && algId != joseAlgId(options._alg))
                throw CryptoKeyMismatchException();
            status = 0;
            found: String = joseText(__k_jose_info_text(info, 1, &status), status);
            if (found.size() != 0u) {
                if (expectCty.size() != 0u && !(found == expectCty)) throw CryptoKeyMismatchException();
                if (options._cty.size > 1u && !(found == joseTextOf(options._cty)))
                    throw CryptoKeyMismatchException();
            }
            maxPassword: unsigned long = joseEff(limits[6u], 1024uL);
            minKey: unsigned long = 32uL;
            maxKey: unsigned long = 32uL;
            if (algId == 3) {
                minKey = 0uL;
                maxKey = maxPassword;
            }
            keyKind: EncryptionInputKind = _keyKind(algId);
            if (inputs.has(keyKind))
                _checkKeySize(algId, joseDirectSize(inputs, keyKind), maxPassword);
            key = AsymmetricKeySerialization::_resolveDetailed(keyKind, false, format,
                CryptoProtection::Jwe, joseAlgName(algId), object, minKey, maxKey, nums[2u],
                inputs, callback);
            if (key == null) throw CryptoMissingInputException();
            _checkKeySize(algId, (unsigned long) key.size(), maxPassword);
            status = 0;
            handle: NativeJoseBuf* = __k_jose_jwe_decrypt(pwkdfData(jwe), (unsigned long) jwe.size,
                &limits[0u], algId, pwkdfData(key._data), (unsigned long) key.size(), &status);
            return joseTakeSecret(handle, status);
        } finally {
            if (info != null) __k_jose_info_free(info);
            delete key;
            delete nums;
            delete limits;
        }
    }
public:
    /** Header metadata without any credential, KDF or callback. */
    static inspect(jwe: const unsigned byte[], options: const JweLoadOptions&)
            : JweInfo! throws(CryptoException) {
        limits: unsigned long[]! = joseLimits(options._policy, options._limits);
        nums: unsigned long[]! = new unsigned long[4u];
        info: NativeJoseInfo* = null;
        try {
            status: int = 0;
            info = __k_jose_jwe_inspect(pwkdfData(jwe), (unsigned long) jwe.size, &limits[0u],
                &nums[0u], &status);
            if (status != 0 || info == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            form: JweForm = JweForm::Compact;
            if (nums[1u] != 0uL) form = JweForm::Flattened;
            status = 0;
            kid: String = joseText(__k_jose_info_text(info, 0, &status), status);
            status = 0;
            cty: String = joseText(__k_jose_info_text(info, 1, &status), status);
            status = 0;
            typ: String = joseText(__k_jose_info_text(info, 2, &status), status);
            return new JweInfo(joseAlgOfId((int) nums[0u]), form, nums[2u], nums[3u], kid, cty, typ);
        } finally {
            if (info != null) __k_jose_info_free(info);
            delete nums;
            delete limits;
        }
    }

    static encrypt(plaintext: const unsigned byte[], options: const JweEncryptOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        return _encrypt(plaintext, options, String(""), String("jwe"), CryptoFormat::Auto,
            inputs, callback);
    }
    static encrypt(plaintext: const unsigned byte[], options: const JweEncryptOptions&,
            inputs: const EncryptionInputs&) : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return encrypt(plaintext, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static encrypt(plaintext: const unsigned byte[], options: const JweEncryptOptions&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return encrypt(plaintext, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }

    static decrypt(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        return _decrypt(jwe, options, String(""), String("jwe"), CryptoFormat::Auto, inputs, callback);
    }
    static decrypt(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&) : SecretBytes! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return decrypt(jwe, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static decrypt(jwe: const unsigned byte[], options: const JweLoadOptions&,
            callback: EncryptionInputCallback&) : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return decrypt(jwe, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }

    // Consistent forms: inputs+callback, inputs-only, callback-only, neither.
    static encrypt(plaintext: const unsigned byte[], options: const JweEncryptOptions&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return encrypt(plaintext, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static decrypt(jwe: const unsigned byte[], options: const JweLoadOptions&)
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return decrypt(jwe, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
}

private serCheckRandom(out: unsigned byte*, length: unsigned int) throws(CryptoException) {
    if (__k_symmetric_random(out, length) != 0) throw CryptoOperationException();
}

// ---- AES key wrap --------------------------------------------------------------

/**
 * AES key wrap (RFC 3394) and key wrap with padding (RFC 5649). The KEK (16, 24 or 32
 * bytes) is the KeyEncryptionKey input, direct or from the callback. Shape errors of the
 * data are rejected before the callback runs. Unwrap integrity failure is an
 * authentication error.
 */
public final class AesKeyWrap {
private:
    static _run(unwrap: bool, padded: bool, data: const unsigned byte[], policy: CryptoLoadPolicy,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        limits: unsigned long[]! = joseDefaultLimits(policy);
        kek: SecretBytes! = null;
        try {
            n: unsigned int = data.size;
            if ((unsigned long) n > joseEff(limits[1u], 1048576uL)) throw CryptoLimitException();
            aligned: bool = (n / 8u) * 8u == n;
            if (!unwrap) {
                if (padded) {
                    if (n == 0u) throw CryptoInvalidInputException();
                } else if (n < 16u || !aligned) {
                    throw CryptoInvalidInputException();
                }
            } else {
                if (n < 16u || !aligned) throw CryptoInvalidInputException();
                if (!padded && n < 24u) throw CryptoInvalidInputException();
            }
            if (inputs.has(EncryptionInputKind::KeyEncryptionKey) &&
                !joseKekSizeOk(joseDirectSize(inputs, EncryptionInputKind::KeyEncryptionKey)))
                throw CryptoInvalidInputException();
            protection: CryptoProtection = CryptoProtection::AesKeyWrap;
            name: String = String("AES-KW");
            if (padded) {
                protection = CryptoProtection::AesKeyWrapPadded;
                name = String("AES-KWP");
            }
            kek = AsymmetricKeySerialization::_resolveDetailed(EncryptionInputKind::KeyEncryptionKey,
                !unwrap, CryptoFormat::Raw, protection, name, String("aes-key-wrap"), 16uL, 32uL,
                0uL, inputs, callback);
            if (kek == null) throw CryptoMissingInputException();
            if (!joseKekSizeOk((unsigned long) kek.size())) throw CryptoInvalidInputException();
            unwrapFlag: int = 0;
            if (unwrap) unwrapFlag = 1;
            paddedFlag: int = 0;
            if (padded) paddedFlag = 1;
            status: int = 0;
            handle: NativeJoseBuf* = __k_jose_aes_kw(unwrapFlag, paddedFlag, &limits[0u],
                pwkdfData(kek._data), (unsigned long) kek.size(), pwkdfData(data), (unsigned long) n,
                &status);
            return joseTake(handle, status);
        } finally {
            delete kek;
            delete limits;
        }
    }

    static _unwrapSecret(padded: bool, data: const unsigned byte[], policy: CryptoLoadPolicy,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        plain: unsigned byte[]! = _run(true, padded, data, policy, inputs, callback);
        try {
            return SecretBytes::copyOf(plain);
        } finally {
            serWipe(plain);
            delete plain;
        }
    }
public:
    static wrap(key: const SecretBytes&, policy: CryptoLoadPolicy, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        plain: unsigned byte[]! = key.copyBytes();
        try {
            return _run(false, false, plain, policy, inputs, callback);
        } finally {
            serWipe(plain);
            delete plain;
        }
    }
    static wrapPadded(key: const SecretBytes&, policy: CryptoLoadPolicy,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        plain: unsigned byte[]! = key.copyBytes();
        try {
            return _run(false, true, plain, policy, inputs, callback);
        } finally {
            serWipe(plain);
            delete plain;
        }
    }
    static unwrap(wrapped: const unsigned byte[], policy: CryptoLoadPolicy,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        return _unwrapSecret(false, wrapped, policy, inputs, callback);
    }
    static unwrapPadded(wrapped: const unsigned byte[], policy: CryptoLoadPolicy,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        return _unwrapSecret(true, wrapped, policy, inputs, callback);
    }

    /** Direct-input forms (default policy). */
    static wrap(key: const SecretBytes&, inputs: const EncryptionInputs&)
            : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return wrap(key, CryptoLoadPolicy::defaults(), inputs, callback);
        } finally {
            delete callback;
        }
    }
    static wrapPadded(key: const SecretBytes&, inputs: const EncryptionInputs&)
            : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return wrapPadded(key, CryptoLoadPolicy::defaults(), inputs, callback);
        } finally {
            delete callback;
        }
    }
    static unwrap(wrapped: const unsigned byte[], inputs: const EncryptionInputs&)
            : SecretBytes! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return unwrap(wrapped, CryptoLoadPolicy::defaults(), inputs, callback);
        } finally {
            delete callback;
        }
    }
    static unwrapPadded(wrapped: const unsigned byte[], inputs: const EncryptionInputs&)
            : SecretBytes! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return unwrapPadded(wrapped, CryptoLoadPolicy::defaults(), inputs, callback);
        } finally {
            delete callback;
        }
    }

    /** Callback-only forms (default policy). */
    static wrap(key: const SecretBytes&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return wrap(key, CryptoLoadPolicy::defaults(), inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static wrapPadded(key: const SecretBytes&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return wrapPadded(key, CryptoLoadPolicy::defaults(), inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static unwrap(wrapped: const unsigned byte[], callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return unwrap(wrapped, CryptoLoadPolicy::defaults(), inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static unwrapPadded(wrapped: const unsigned byte[], callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return unwrapPadded(wrapped, CryptoLoadPolicy::defaults(), inputs, callback);
        } finally {
            delete inputs;
        }
    }

    static wrap(key: const SecretBytes&, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        return wrap(key, CryptoLoadPolicy::defaults(), inputs, callback);
    }
    static wrapPadded(key: const SecretBytes&, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        return wrapPadded(key, CryptoLoadPolicy::defaults(), inputs, callback);
    }
    static unwrap(wrapped: const unsigned byte[], inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : SecretBytes! throws(CryptoException) {
        return unwrap(wrapped, CryptoLoadPolicy::defaults(), inputs, callback);
    }
    static unwrapPadded(wrapped: const unsigned byte[], inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : SecretBytes! throws(CryptoException) {
        return unwrapPadded(wrapped, CryptoLoadPolicy::defaults(), inputs, callback);
    }

    // Consistent forms: inputs+callback, inputs-only, callback-only, neither.
    static wrap(key: const SecretBytes&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return wrap(key, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static wrap(key: const SecretBytes&, policy: CryptoLoadPolicy, inputs: const EncryptionInputs&)
            : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return wrap(key, policy, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static wrap(key: const SecretBytes&, policy: CryptoLoadPolicy, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return wrap(key, policy, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static wrap(key: const SecretBytes&, policy: CryptoLoadPolicy)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return wrap(key, policy, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static wrapPadded(key: const SecretBytes&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return wrapPadded(key, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static wrapPadded(key: const SecretBytes&, policy: CryptoLoadPolicy, inputs: const EncryptionInputs&)
            : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return wrapPadded(key, policy, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static wrapPadded(key: const SecretBytes&, policy: CryptoLoadPolicy, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return wrapPadded(key, policy, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static wrapPadded(key: const SecretBytes&, policy: CryptoLoadPolicy)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return wrapPadded(key, policy, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static unwrap(wrapped: const unsigned byte[])
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return unwrap(wrapped, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static unwrap(wrapped: const unsigned byte[], policy: CryptoLoadPolicy, inputs: const EncryptionInputs&)
            : SecretBytes! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return unwrap(wrapped, policy, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static unwrap(wrapped: const unsigned byte[], policy: CryptoLoadPolicy, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return unwrap(wrapped, policy, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static unwrap(wrapped: const unsigned byte[], policy: CryptoLoadPolicy)
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return unwrap(wrapped, policy, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static unwrapPadded(wrapped: const unsigned byte[])
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return unwrapPadded(wrapped, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static unwrapPadded(wrapped: const unsigned byte[], policy: CryptoLoadPolicy, inputs: const EncryptionInputs&)
            : SecretBytes! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return unwrapPadded(wrapped, policy, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static unwrapPadded(wrapped: const unsigned byte[], policy: CryptoLoadPolicy, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return unwrapPadded(wrapped, policy, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static unwrapPadded(wrapped: const unsigned byte[], policy: CryptoLoadPolicy)
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return unwrapPadded(wrapped, policy, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
}

// ---- JWK -----------------------------------------------------------------------

public enum JwkKeyType {
    Rsa;
    Ec;
    Okp;
    Oct;
}

private joseKeyType(kty: int) : JwkKeyType {
    if (kty == 1) return JwkKeyType::Rsa;
    if (kty == 2) return JwkKeyType::Ec;
    if (kty == 3) return JwkKeyType::Okp;
    return JwkKeyType::Oct;
}

/**
 * JSON Web Keys (RFC 7517/7518/8037/8812): RSA, EC (P-256/384/521, secp256k1) and OKP
 * (Ed25519/448, X25519/448) public and private keys and oct secret keys, in the clear or
 * protected by a JWE (cty "jwk+json"). A public load rejects a JWK that carries private
 * members (use loadPublicOf to take the public half of a private JWK). Public inputs are
 * validated before any credential is requested.
 */
public final class JsonWebKeySerialization {
private:
    // role: 0 public only, 1 private required; family as in AsymmetricKeySerialization::_checkKind.
    static _import(json: const unsigned byte[], policy: CryptoLoadPolicy, family: int, role: int)
            : NativeAsymmetricKey* throws(CryptoException) {
        limits: unsigned long[]! = joseDefaultLimits(policy);
        try {
            hasPrivate: int = 0;
            status: int = 0;
            native: NativeAsymmetricKey* = __k_jose_jwk_import_pkey(pwkdfData(json),
                (unsigned long) json.size, &limits[0u], &hasPrivate, &status);
            if (status != 0 || native == null) {
                if (native != null) __k_asym_free(native);
                if (status == 0) status = -2;
                serCheck(status);
            }
            if ((role == 1 && hasPrivate == 0) || (role == 0 && hasPrivate != 0)) {
                __k_asym_free(native);
                throw CryptoKeyMismatchException();
            }
            AsymmetricKeySerialization::_checkKind(native, family);
            return native;
        } finally {
            delete limits;
        }
    }

    static _exportKey(native: NativeAsymmetricKey*, includePrivate: bool, kid: const String&)
            : unsigned byte[]! throws(CryptoException) {
        kidBytes: unsigned byte[]! = kid.toUtf8();
        try {
            flag: int = 0;
            if (includePrivate) flag = 1;
            status: int = 0;
            return joseTake(__k_jose_jwk_export_pkey(native, flag, joseTextPtr(kidBytes), &status), status);
        } finally {
            delete kidBytes;
        }
    }

    static _protect(document: unsigned byte[]!, options: const JweEncryptOptions&, object: const String&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        try {
            return JweSerialization::_encrypt(document, options, String("jwk+json"), object,
                CryptoFormat::Jwk, inputs, callback);
        } finally {
            serWipe(document);
            delete document;
        }
    }

    static _unprotect(jwe: const unsigned byte[], options: const JweLoadOptions&, object: const String&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        return JweSerialization::_decrypt(jwe, options, String("jwk+json"), object, CryptoFormat::Jwk,
            inputs, callback);
    }

    static _typeOf(native: NativeAsymmetricKey*) : AsymmetricKeyType {
        return AsymmetricKeySerialization::_typeOfKind(__k_ser_kind(native));
    }

    static _loadPrivateEncryptedNative(jwe: const unsigned byte[], options: const JweLoadOptions&,
            family: int, inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : NativeAsymmetricKey* throws(CryptoException) {
        plain: SecretBytes! = _unprotect(jwe, options, String("jwk"), inputs, callback);
        try {
            return _import(plain._data, options.policy(), family, 1);
        } finally {
            delete plain;
        }
    }
public:
    /** The key type and the key id (empty when absent) of a JWK, without importing a key. */
    static keyType(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : JwkKeyType throws(CryptoException) {
        limits: unsigned long[]! = joseDefaultLimits(policy);
        try {
            kty: int = 0;
            status: int = 0;
            kid: String = joseText(__k_jose_jwk_peek(pwkdfData(json), (unsigned long) json.size,
                &limits[0u], &kty, &status), status);
            return joseKeyType(kty);
        } finally {
            delete limits;
        }
    }
    static keyId(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : String throws(CryptoException) {
        limits: unsigned long[]! = joseDefaultLimits(policy);
        try {
            kty: int = 0;
            status: int = 0;
            return joseText(__k_jose_jwk_peek(pwkdfData(json), (unsigned long) json.size,
                &limits[0u], &kty, &status), status);
        } finally {
            delete limits;
        }
    }

    // ---- Public keys ----

    static exportPublic(key: const OwnedPublicKey&, kid: const String&)
            : unsigned byte[]! throws(CryptoException) {
        return _exportKey(AsymmetricKeySerialization::_nativePublic(key), false, kid);
    }
    static exportPublic(key: const OwnedPublicKey&) : unsigned byte[]! throws(CryptoException) {
        return exportPublic(key, String(""));
    }
    /** Public JWK of the public half of a private key. */
    static exportPublicOf(key: const OwnedPrivateKey&, kid: const String&)
            : unsigned byte[]! throws(CryptoException) {
        return _exportKey(AsymmetricKeySerialization::_nativePrivate(key), false, kid);
    }
    static exportPublicOf(key: const OwnedPrivateKey&) : unsigned byte[]! throws(CryptoException) {
        return exportPublicOf(key, String(""));
    }

    static loadPublic(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : PublicKey! throws(CryptoException) {
        return AsymmetricKeySerialization::_wrapPublic(_import(json, policy, 0, 0));
    }
    static loadRsaPublic(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : RsaPublicKey! throws(CryptoException) {
        return new RsaPublicKey(_import(json, policy, 1, 0), AsymmetricKeyType::Rsa);
    }
    static loadEcPublic(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : EcPublicKey! throws(CryptoException) {
        return new EcPublicKey(_import(json, policy, 2, 0), AsymmetricKeyType::Ec);
    }
    static loadEdPublic(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : EdPublicKey! throws(CryptoException) {
        native: NativeAsymmetricKey* = _import(json, policy, 3, 0);
        return new EdPublicKey(native, _typeOf(native));
    }
    static loadXPublic(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : XPublicKey! throws(CryptoException) {
        native: NativeAsymmetricKey* = _import(json, policy, 4, 0);
        return new XPublicKey(native, _typeOf(native));
    }
    /** The public half of a private JWK (a public JWK is rejected as a mismatch). */
    static loadPublicOf(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : PublicKey! throws(CryptoException) {
        native: NativeAsymmetricKey* = _import(json, policy, 0, 1);
        try {
            pub: NativeAsymmetricKey* = AsymmetricKeySerialization::_publicHalf(native);
            return AsymmetricKeySerialization::_wrapPublic(pub);
        } finally {
            __k_asym_free(native);
        }
    }

    // ---- Private keys ----

    /** Explicit plaintext JWK of a private key. */
    static exportPrivateUnencrypted(key: const OwnedPrivateKey&, kid: const String&)
            : SecretBytes! throws(CryptoException) {
        document: unsigned byte[]! = _exportKey(AsymmetricKeySerialization::_nativePrivate(key), true, kid);
        try {
            return SecretBytes::copyOf(document);
        } finally {
            serWipe(document);
            delete document;
        }
    }
    static exportPrivateUnencrypted(key: const OwnedPrivateKey&) : SecretBytes! throws(CryptoException) {
        return exportPrivateUnencrypted(key, String(""));
    }

    /** JWE-protected private JWK. */
    static exportPrivateEncrypted(key: const OwnedPrivateKey&, kid: const String&,
            options: const JweEncryptOptions&, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        return _protect(_exportKey(AsymmetricKeySerialization::_nativePrivate(key), true, kid),
            options, String("jwk"), inputs, callback);
    }
    static exportPrivateEncrypted(key: const OwnedPrivateKey&, kid: const String&,
            options: const JweEncryptOptions&, inputs: const EncryptionInputs&)
            : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportPrivateEncrypted(key, kid, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static exportPrivateEncrypted(key: const OwnedPrivateKey&, kid: const String&,
            options: const JweEncryptOptions&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return exportPrivateEncrypted(key, kid, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }

    static loadPrivate(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : PrivateKey! throws(CryptoException) {
        return AsymmetricKeySerialization::_wrapPrivate(_import(json, policy, 0, 1));
    }
    static loadRsaPrivate(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : RsaPrivateKey! throws(CryptoException) {
        return new RsaPrivateKey(_import(json, policy, 1, 1), AsymmetricKeyType::Rsa);
    }
    static loadEcPrivate(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : EcPrivateKey! throws(CryptoException) {
        return new EcPrivateKey(_import(json, policy, 2, 1), AsymmetricKeyType::Ec);
    }
    static loadEdPrivate(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : EdPrivateKey! throws(CryptoException) {
        native: NativeAsymmetricKey* = _import(json, policy, 3, 1);
        return new EdPrivateKey(native, _typeOf(native));
    }
    static loadXPrivate(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : XPrivateKey! throws(CryptoException) {
        native: NativeAsymmetricKey* = _import(json, policy, 4, 1);
        return new XPrivateKey(native, _typeOf(native));
    }
    static loadRsaKeyPair(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : RsaKeyPair! throws(CryptoException) {
        return AsymmetricKeySerialization::_rsaKeyPair(_import(json, policy, 1, 1));
    }
    static loadEcKeyPair(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : EcKeyPair! throws(CryptoException) {
        return AsymmetricKeySerialization::_ecKeyPair(_import(json, policy, 2, 1));
    }
    static loadEdKeyPair(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : EdKeyPair! throws(CryptoException) {
        return AsymmetricKeySerialization::_edKeyPair(_import(json, policy, 3, 1));
    }
    static loadXKeyPair(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : XKeyPair! throws(CryptoException) {
        return AsymmetricKeySerialization::_xKeyPair(_import(json, policy, 4, 1));
    }

    static loadPrivateEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : PrivateKey! throws(CryptoException) {
        return AsymmetricKeySerialization::_wrapPrivate(
            _loadPrivateEncryptedNative(jwe, options, 0, inputs, callback));
    }
    static loadPrivateEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&) : PrivateKey! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadPrivateEncrypted(jwe, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadPrivateEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            callback: EncryptionInputCallback&) : PrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return loadPrivateEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static loadRsaKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : RsaKeyPair! throws(CryptoException) {
        return AsymmetricKeySerialization::_rsaKeyPair(
            _loadPrivateEncryptedNative(jwe, options, 1, inputs, callback));
    }
    static loadEcKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : EcKeyPair! throws(CryptoException) {
        return AsymmetricKeySerialization::_ecKeyPair(
            _loadPrivateEncryptedNative(jwe, options, 2, inputs, callback));
    }
    static loadEdKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : EdKeyPair! throws(CryptoException) {
        return AsymmetricKeySerialization::_edKeyPair(
            _loadPrivateEncryptedNative(jwe, options, 3, inputs, callback));
    }
    static loadXKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : XKeyPair! throws(CryptoException) {
        return AsymmetricKeySerialization::_xKeyPair(
            _loadPrivateEncryptedNative(jwe, options, 4, inputs, callback));
    }

    // ---- Secret (oct) keys ----

    static exportSecretUnencrypted(secret: const SecretBytes&, kid: const String&)
            : SecretBytes! throws(CryptoException) {
        kidBytes: unsigned byte[]! = kid.toUtf8();
        try {
            status: int = 0;
            return joseTakeSecret(__k_jose_jwk_export_oct(pwkdfData(secret._data),
                (unsigned long) secret.size(), joseTextPtr(kidBytes), &status), status);
        } finally {
            delete kidBytes;
        }
    }
    static exportSecretEncrypted(secret: const SecretBytes&, kid: const String&,
            options: const JweEncryptOptions&, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        document: SecretBytes! = exportSecretUnencrypted(secret, kid);
        try {
            return _protect(document.copyBytes(), options, String("jwk"), inputs, callback);
        } finally {
            delete document;
        }
    }
    static exportSecretEncrypted(secret: const SecretBytes&, kid: const String&,
            options: const JweEncryptOptions&, inputs: const EncryptionInputs&)
            : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportSecretEncrypted(secret, kid, options, inputs, callback);
        } finally {
            delete callback;
        }
    }

    static loadSecret(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : SecretBytes! throws(CryptoException) {
        limits: unsigned long[]! = joseDefaultLimits(policy);
        try {
            status: int = 0;
            return joseTakeSecret(__k_jose_jwk_import_oct(pwkdfData(json), (unsigned long) json.size,
                &limits[0u], &status), status);
        } finally {
            delete limits;
        }
    }
    static loadSecretEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        plain: SecretBytes! = _unprotect(jwe, options, String("jwk"), inputs, callback);
        try {
            return loadSecret(plain._data, options.policy());
        } finally {
            delete plain;
        }
    }
    static loadSecretEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&) : SecretBytes! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadSecretEncrypted(jwe, options, inputs, callback);
        } finally {
            delete callback;
        }
    }

    // Consistent forms: inputs+callback, inputs-only, callback-only, neither.
    static exportPrivateEncrypted(key: const OwnedPrivateKey&, kid: const String&, options: const JweEncryptOptions&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportPrivateEncrypted(key, kid, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static loadPrivateEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&)
            : PrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadPrivateEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static loadRsaKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&, inputs: const EncryptionInputs&)
            : RsaKeyPair! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadRsaKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadRsaKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&, callback: EncryptionInputCallback&)
            : RsaKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return loadRsaKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static loadRsaKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&)
            : RsaKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadRsaKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static loadEcKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&, inputs: const EncryptionInputs&)
            : EcKeyPair! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEcKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadEcKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&, callback: EncryptionInputCallback&)
            : EcKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return loadEcKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static loadEcKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&)
            : EcKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEcKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static loadEdKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&, inputs: const EncryptionInputs&)
            : EdKeyPair! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEdKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadEdKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&, callback: EncryptionInputCallback&)
            : EdKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return loadEdKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static loadEdKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&)
            : EdKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEdKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static loadXKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&, inputs: const EncryptionInputs&)
            : XKeyPair! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadXKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadXKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&, callback: EncryptionInputCallback&)
            : XKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return loadXKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static loadXKeyPairEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&)
            : XKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadXKeyPairEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static exportSecretEncrypted(secret: const SecretBytes&, kid: const String&, options: const JweEncryptOptions&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return exportSecretEncrypted(secret, kid, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static exportSecretEncrypted(secret: const SecretBytes&, kid: const String&, options: const JweEncryptOptions&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportSecretEncrypted(secret, kid, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static loadSecretEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return loadSecretEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static loadSecretEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&)
            : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadSecretEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
}

// ---- JWK Set ---------------------------------------------------------------------

/**
 * Validated multi-key view of a JWK Set. Every entry is checked on parse. Accessors
 * return independent owners.
 */
public final class JsonWebKeySet {
    friend JsonWebKeySerialization;
private:
    _native: NativeJoseSet*;

    JsonWebKeySet(native: NativeJoseSet*) : _native(native) {}
    JsonWebKeySet(other: const JsonWebKeySet&) -> delete;
    operator =(other: const JsonWebKeySet&) -> delete;

    const _check(index: unsigned int) throws(CryptoException) {
        if (_native == null || (unsigned long) index >= __k_jose_set_count(_native))
            throw CryptoInvalidInputException();
    }

    static _parse(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : JsonWebKeySet! throws(CryptoException) {
        limits: unsigned long[]! = joseDefaultLimits(policy);
        try {
            status: int = 0;
            native: NativeJoseSet* = __k_jose_set_import(pwkdfData(json), (unsigned long) json.size,
                &limits[0u], &status);
            if (status != 0 || native == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            return new JsonWebKeySet(native);
        } finally {
            delete limits;
        }
    }
public:
    ~JsonWebKeySet() {
        if (_native != null) __k_jose_set_free(_native);
        _native = null;
    }

    static parse(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : JsonWebKeySet! throws(CryptoException) {
        return _parse(json, policy);
    }
    static parseEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : JsonWebKeySet! throws(CryptoException) {
        plain: SecretBytes! = JweSerialization::_decrypt(jwe, options, String("jwk-set+json"),
            String("jwk-set"), CryptoFormat::JwkSet, inputs, callback);
        try {
            return _parse(plain._data, options.policy());
        } finally {
            delete plain;
        }
    }
    static parseEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&) : JsonWebKeySet! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return parseEncrypted(jwe, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static parseEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            callback: EncryptionInputCallback&) : JsonWebKeySet! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return parseEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }

    const count() : unsigned int { return (unsigned int) __k_jose_set_count(_native); }

    const keyType(index: unsigned int) : JwkKeyType throws(CryptoException) {
        _check(index);
        return joseKeyType(__k_jose_set_kty(_native, (unsigned long) index));
    }
    /** True for private asymmetric keys and for oct secret keys. */
    const isPrivate(index: unsigned int) : bool throws(CryptoException) {
        _check(index);
        if (__k_jose_set_kty(_native, (unsigned long) index) == 4) return true;
        return __k_jose_set_private(_native, (unsigned long) index) != 0;
    }
    const keyId(index: unsigned int) : String throws(CryptoException) {
        _check(index);
        status: int = 0;
        return joseText(__k_jose_set_kid(_native, (unsigned long) index, &status), status);
    }

    /** The public key of an asymmetric entry (the public half for a private entry). */
    const publicKey(index: unsigned int) : PublicKey! throws(CryptoException) {
        _check(index);
        native: NativeAsymmetricKey* = __k_jose_set_pkey(_native, (unsigned long) index);
        if (native == null) throw CryptoKeyMismatchException();
        if (__k_jose_set_private(_native, (unsigned long) index) == 0)
            return AsymmetricKeySerialization::_wrapPublic(native);
        pub: NativeAsymmetricKey* = AsymmetricKeySerialization::_publicHalf(native);
        __k_asym_free(native);
        return AsymmetricKeySerialization::_wrapPublic(pub);
    }
    /** The private key of a private asymmetric entry; a public or oct entry is a mismatch. */
    const privateKey(index: unsigned int) : PrivateKey! throws(CryptoException) {
        _check(index);
        if (__k_jose_set_private(_native, (unsigned long) index) == 0) throw CryptoKeyMismatchException();
        native: NativeAsymmetricKey* = __k_jose_set_pkey(_native, (unsigned long) index);
        if (native == null) throw CryptoKeyMismatchException();
        return AsymmetricKeySerialization::_wrapPrivate(native);
    }
    /** The bytes of an oct entry; an asymmetric entry is a mismatch. */
    const secretKey(index: unsigned int) : SecretBytes! throws(CryptoException) {
        _check(index);
        if (__k_jose_set_kty(_native, (unsigned long) index) != 4) throw CryptoKeyMismatchException();
        status: int = 0;
        return joseTakeSecret(__k_jose_set_oct(_native, (unsigned long) index, &status), status);
    }

    // Consistent forms: inputs+callback, inputs-only, callback-only, neither.
    static parseEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&)
            : JsonWebKeySet! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return parseEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
}

/**
 * Builds a JWK Set from public keys, private keys and oct secrets. A public export
 * rejects a set holding an oct entry; a private export includes private members of
 * private entries and the oct entries. Keys are share-counted, not consumed.
 */
public final class JsonWebKeySetBuilder {
private:
    _native: NativeJoseBuilder*;

    JsonWebKeySetBuilder(native: NativeJoseBuilder*) : _native(native) {}
    JsonWebKeySetBuilder(other: const JsonWebKeySetBuilder&) -> delete;
    operator =(other: const JsonWebKeySetBuilder&) -> delete;

    const _export(includePrivate: bool, policy: CryptoLoadPolicy)
            : unsigned byte[]! throws(CryptoException) {
        limits: unsigned long[]! = joseDefaultLimits(policy);
        try {
            flag: int = 0;
            if (includePrivate) flag = 1;
            status: int = 0;
            return joseTake(__k_jose_builder_export(_native, flag, &limits[0u], &status), status);
        } finally {
            delete limits;
        }
    }
public:
    static create() : JsonWebKeySetBuilder! throws(CryptoException) {
        native: NativeJoseBuilder* = __k_jose_builder_new();
        if (native == null) throw CryptoOperationException();
        return new JsonWebKeySetBuilder(native);
    }
    ~JsonWebKeySetBuilder() {
        if (_native != null) __k_jose_builder_free(_native);
        _native = null;
    }

    const count() : unsigned int { return (unsigned int) __k_jose_builder_count(_native); }

    addPublic(key: const OwnedPublicKey&, kid: const String&)
            : JsonWebKeySetBuilder& throws(CryptoException) {
        kidBytes: unsigned byte[]! = kid.toUtf8();
        try {
            serCheck(__k_jose_builder_add_pkey(_native, AsymmetricKeySerialization::_nativePublic(key),
                0, joseTextPtr(kidBytes)));
        } finally {
            delete kidBytes;
        }
        return this;
    }
    addPrivate(key: const OwnedPrivateKey&, kid: const String&)
            : JsonWebKeySetBuilder& throws(CryptoException) {
        kidBytes: unsigned byte[]! = kid.toUtf8();
        try {
            serCheck(__k_jose_builder_add_pkey(_native, AsymmetricKeySerialization::_nativePrivate(key),
                1, joseTextPtr(kidBytes)));
        } finally {
            delete kidBytes;
        }
        return this;
    }
    addSecret(secret: const SecretBytes&, kid: const String&)
            : JsonWebKeySetBuilder& throws(CryptoException) {
        kidBytes: unsigned byte[]! = kid.toUtf8();
        try {
            serCheck(__k_jose_builder_add_oct(_native, pwkdfData(secret._data),
                (unsigned long) secret.size(), joseTextPtr(kidBytes)));
        } finally {
            delete kidBytes;
        }
        return this;
    }

    const exportPublic(policy: CryptoLoadPolicy) : unsigned byte[]! throws(CryptoException) {
        return _export(false, policy);
    }
    const exportPrivateUnencrypted(policy: CryptoLoadPolicy) : SecretBytes! throws(CryptoException) {
        document: unsigned byte[]! = _export(true, policy);
        try {
            return SecretBytes::copyOf(document);
        } finally {
            serWipe(document);
            delete document;
        }
    }
    const exportPrivateEncrypted(options: const JweEncryptOptions&, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        document: unsigned byte[]! = _export(true, options.policy());
        try {
            return JweSerialization::_encrypt(document, options, String("jwk-set+json"),
                String("jwk-set"), CryptoFormat::JwkSet, inputs, callback);
        } finally {
            serWipe(document);
            delete document;
        }
    }
    const exportPrivateEncrypted(options: const JweEncryptOptions&, inputs: const EncryptionInputs&)
            : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportPrivateEncrypted(options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    const exportPrivateEncrypted(options: const JweEncryptOptions&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return exportPrivateEncrypted(options, inputs, callback);
        } finally {
            delete inputs;
        }
    }

    // Consistent forms: inputs+callback, inputs-only, callback-only, neither.
    const exportPrivateEncrypted(options: const JweEncryptOptions&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportPrivateEncrypted(options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
}
