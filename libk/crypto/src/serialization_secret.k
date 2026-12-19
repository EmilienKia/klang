/*
 * K Language standard library -- secret key records and cryptographic configuration
 * descriptors serialization
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

private struct NativeJoseParams {}

@ffi::Extern("C") private __k_hmac_key_export(key: const NativeHmacKey*, out: unsigned byte*, length: unsigned int);
@ffi::Extern("C") private __k_symmetric_key_export(key: const NativeSymmetricKey*, out: unsigned byte*,
    length: unsigned int);

@ffi::Extern("C") private __k_jose_params_new() : NativeJoseParams*;
@ffi::Extern("C") private __k_jose_params_free(p: NativeJoseParams*);
@ffi::Extern("C") private __k_jose_params_set_string(p: NativeJoseParams*, path: const unsigned byte*,
    value: const unsigned byte*) : int;
@ffi::Extern("C") private __k_jose_params_set_uint(p: NativeJoseParams*, path: const unsigned byte*,
    value: unsigned long) : int;
@ffi::Extern("C") private __k_jose_params_kind(p: const NativeJoseParams*, path: const unsigned byte*) : int;
@ffi::Extern("C") private __k_jose_params_string(p: const NativeJoseParams*, path: const unsigned byte*,
    status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_params_uint(p: const NativeJoseParams*, path: const unsigned byte*) : unsigned long;
@ffi::Extern("C") private __k_jose_params_only(p: const NativeJoseParams*, list: const unsigned byte*) : int;
@ffi::Extern("C") private __k_jose_params_record_kind(p: const NativeJoseParams*, status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_params_material(p: const NativeJoseParams*, status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_secret_encode(kind: const unsigned byte*, params: const NativeJoseParams*,
    material: const unsigned byte*, length: unsigned long, limits: const unsigned long*,
    status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_secret_decode(json: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, status: int*) : NativeJoseParams*;
@ffi::Extern("C") private __k_jose_config_encode(kind: const unsigned byte*, params: const NativeJoseParams*,
    limits: const unsigned long*, status: int*) : NativeJoseBuf*;
@ffi::Extern("C") private __k_jose_config_decode(json: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, status: int*) : NativeJoseParams*;

// ---- Parameter set helper --------------------------------------------------------

/** Owns a native parameter set (flat member names or "outer.inner"). */
private final class SecParams {
private:
    _native: NativeJoseParams*;

    SecParams(native: NativeJoseParams*) : _native(native) {}
    SecParams(other: const SecParams&) -> delete;
    operator =(other: const SecParams&) -> delete;
public:
    ~SecParams() {
        if (_native != null) __k_jose_params_free(_native);
        _native = null;
    }

    static create() : SecParams! throws(CryptoException) {
        native: NativeJoseParams* = __k_jose_params_new();
        if (native == null) throw CryptoOperationException();
        return new SecParams(native);
    }
    /** Takes ownership of a decoded native parameter set. */
    static adopt(native: NativeJoseParams*, status: int) : SecParams! throws(CryptoException) {
        if (status != 0 || native == null) {
            if (native != null) __k_jose_params_free(native);
            if (status == 0) status = -2;
            serCheck(status);
        }
        return new SecParams(native);
    }

    const native() : NativeJoseParams* { return _native; }

    setString(path: const String&, value: const String&) : SecParams& throws(CryptoException) {
        p: unsigned byte[]! = path.toUtf8();
        v: unsigned byte[]! = value.toUtf8();
        try {
            serCheck(__k_jose_params_set_string(_native, &p[0u], &v[0u]));
        } finally {
            delete p;
            delete v;
        }
        return this;
    }
    setUint(path: const String&, value: unsigned long) : SecParams& throws(CryptoException) {
        p: unsigned byte[]! = path.toUtf8();
        try {
            serCheck(__k_jose_params_set_uint(_native, &p[0u], value));
        } finally {
            delete p;
        }
        return this;
    }

    /** 0 absent, 1 string, 2 unsigned integer, 3 boolean. */
    const kind(path: const String&) : int {
        p: unsigned byte[]! = path.toUtf8();
        try {
            return __k_jose_params_kind(_native, &p[0u]);
        } finally {
            delete p;
        }
    }
    const has(path: const String&) : bool { return kind(path) != 0; }

    const text(path: const String&) : String throws(CryptoException) {
        if (kind(path) != 1) throw CryptoMalformedInputException();
        p: unsigned byte[]! = path.toUtf8();
        try {
            status: int = 0;
            return joseText(__k_jose_params_string(_native, &p[0u], &status), status);
        } finally {
            delete p;
        }
    }
    const number(path: const String&) : unsigned long throws(CryptoException) {
        if (kind(path) != 2) throw CryptoMalformedInputException();
        p: unsigned byte[]! = path.toUtf8();
        try {
            return __k_jose_params_uint(_native, &p[0u]);
        } finally {
            delete p;
        }
    }
    const number32(path: const String&) : unsigned int throws(CryptoException) {
        v: unsigned long = number(path);
        if (v > 0xFFFFFFFFuL) throw CryptoMalformedInputException();
        return (unsigned int) v;
    }
    /** True when every member is in the comma separated allow list. */
    const only(list: const String&) : bool {
        p: unsigned byte[]! = list.toUtf8();
        try {
            return __k_jose_params_only(_native, &p[0u]) != 0;
        } finally {
            delete p;
        }
    }
    const recordKind() : String throws(CryptoException) {
        status: int = 0;
        return joseText(__k_jose_params_record_kind(_native, &status), status);
    }
    const material() : SecretBytes! throws(CryptoException) {
        status: int = 0;
        return joseTakeSecret(__k_jose_params_material(_native, &status), status);
    }
}

private secRequireOnly(p: const SecParams&, list: const String&) throws(CryptoException) {
    if (!p.only(list)) throw CryptoMalformedInputException();
}

private secKindText(kind: const String&) : unsigned byte[]! { return kind.toUtf8(); }

/** Descriptor members of a cipher, flat ("algorithm") or nested ("cipher.algorithm"). */
private secPutCipher(p: SecParams&, nested: bool, cipher: const SymmetricCipher&) throws(CryptoException) {
    algorithm: String = cipher.algorithm();
    mode: String = cipher.mode();
    padding: String = cipher.padding();
    if (nested) {
        p.setString(String("cipher.algorithm"), algorithm);
        p.setUint(String("cipher.keyBits"), (unsigned long) cipher.keyBits());
        p.setString(String("cipher.mode"), mode);
        p.setUint(String("cipher.nonceSize"), (unsigned long) cipher.nonceSize());
        p.setUint(String("cipher.tagSize"), (unsigned long) cipher.tagSize());
        p.setString(String("cipher.padding"), padding);
    } else {
        p.setString(String("algorithm"), algorithm);
        p.setUint(String("keyBits"), (unsigned long) cipher.keyBits());
        p.setString(String("mode"), mode);
        p.setUint(String("nonceSize"), (unsigned long) cipher.nonceSize());
        p.setUint(String("tagSize"), (unsigned long) cipher.tagSize());
        p.setString(String("padding"), padding);
    }
}

private secBuildCipher(p: const SecParams&, nested: bool) : SymmetricCipher! throws(CryptoException) {
    cipher: SymmetricCipher! = null;
    if (nested) {
        cipher = SymmetricCipher::create(p.text(String("cipher.algorithm")), p.number32(String("cipher.keyBits")),
            p.text(String("cipher.mode")), p.number32(String("cipher.nonceSize")),
            p.number32(String("cipher.tagSize")), p.text(String("cipher.padding")));
    } else {
        cipher = SymmetricCipher::create(p.text(String("algorithm")), p.number32(String("keyBits")),
            p.text(String("mode")), p.number32(String("nonceSize")),
            p.number32(String("tagSize")), p.text(String("padding")));
    }
    if (cipher == null) throw CryptoUnsupportedException();
    return cipher;
}

/** Checks that cipher metadata held by a record matches the trusted cipher. */
private secCheckCipher(p: const SecParams&, nested: bool, cipher: const SymmetricCipher&)
        throws(CryptoException) {
    built: SymmetricCipher! = secBuildCipher(p, nested);
    try {
        builtAlgorithm: String = built.algorithm();
        builtMode: String = built.mode();
        builtPadding: String = built.padding();
        expectedAlgorithm: String = cipher.algorithm();
        expectedMode: String = cipher.mode();
        expectedPadding: String = cipher.padding();
        if (!(builtAlgorithm == expectedAlgorithm) ||
            !(builtMode == expectedMode) ||
            !(builtPadding == expectedPadding) || built.keyBits() != cipher.keyBits() ||
            built.nonceSize() != cipher.nonceSize() || built.tagSize() != cipher.tagSize())
            throw CryptoKeyMismatchException();
    } finally {
        delete built;
    }
}

private secEncodeRecord(kind: const String&, p: const SecParams&, material: const unsigned byte[],
        policy: CryptoLoadPolicy) : SecretBytes! throws(CryptoException) {
    limits: unsigned long[]! = joseDefaultLimits(policy);
    k: unsigned byte[]! = kind.toUtf8();
    try {
        status: int = 0;
        return joseTakeSecret(__k_jose_secret_encode(&k[0u], p.native(), pwkdfData(material),
            (unsigned long) material.size, &limits[0u], &status), status);
    } finally {
        delete k;
        delete limits;
    }
}

private secDecodeRecord(json: const unsigned byte[], policy: CryptoLoadPolicy) : SecParams!
        throws(CryptoException) {
    limits: unsigned long[]! = joseDefaultLimits(policy);
    try {
        status: int = 0;
        native: NativeJoseParams* = __k_jose_secret_decode(pwkdfData(json), (unsigned long) json.size,
            &limits[0u], &status);
        return SecParams::adopt(native, status);
    } finally {
        delete limits;
    }
}

private secExportBytes(size: unsigned int, hmac: const NativeHmacKey*, sym: const NativeSymmetricKey*)
        : SecretBytes! throws(CryptoException) {
    raw: unsigned byte[]! = new unsigned byte[size];
    try {
        if (size != 0u) {
            if (hmac != null) __k_hmac_key_export(hmac, &raw[0u], size);
            else __k_symmetric_key_export(sym, &raw[0u], size);
        }
        return SecretBytes::copyOf(raw);
    } finally {
        serWipe(raw);
        delete raw;
    }
}

// ---- Secret key serialization ------------------------------------------------------

/**
 * Serialization of symmetric, HMAC and HKDF pseudo-random keys.
 *
 * Raw: the bare key bytes (SecretBytes). Records: a strict JSON document
 * "k.crypto.secret" v1 carrying the key material (base64url) plus validating metadata,
 * in the clear or wrapped in a JWE (cty "k.crypto.secret+json"; Password, KeyEncryptionKey
 * or ContentKey credential per JweEncryptOptions algorithm). Record loaders validate kind,
 * key size and metadata against the trusted descriptor given by the caller before
 * building a key; a mismatch is CryptoKeyMismatchException. An empty HMAC key is
 * representable.
 */
public final class SecretKeySerialization {
private:
    static _protect(record: SecretBytes!, kind: const String&, options: const JweEncryptOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        try {
            return JweSerialization::_encrypt(record._data, options, String("k.crypto.secret+json"),
                kind, CryptoFormat::SecretRecord, inputs, callback);
        } finally {
            delete record;
        }
    }
    static _unprotect(jwe: const unsigned byte[], options: const JweLoadOptions&, kind: const String&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : SecretBytes! throws(CryptoException) {
        return JweSerialization::_decrypt(jwe, options, String("k.crypto.secret+json"), kind,
            CryptoFormat::SecretRecord, inputs, callback);
    }
    static _noCallback() : EncryptionInputCallback! { return new NoEncryptionInputCallback(); }

    static _recordOf(json: const unsigned byte[], expected: const String&, policy: CryptoLoadPolicy)
            : SecParams! throws(CryptoException) {
        p: SecParams! = secDecodeRecord(json, policy);
        if (!(p.recordKind() == expected)) {
            delete p;
            throw CryptoKeyMismatchException();
        }
        return p;
    }

    static _symmetricFrom(p: const SecParams&, cipher: const SymmetricCipher&)
            : SymmetricKey! throws(CryptoException) {
        secRequireOnly(p, String("keySize,cipher.algorithm,cipher.keyBits,cipher.mode,cipher.nonceSize,cipher.tagSize,cipher.padding"));
        material: SecretBytes! = p.material();
        try {
            if (p.number32(String("keySize")) != (unsigned int) material.size() ||
                material.size() != cipher.keySize())
                throw CryptoKeyMismatchException();
            if (p.has(String("cipher.algorithm"))) secCheckCipher(p, true, cipher);
            return cipher.importKey(material._data);
        } finally {
            delete material;
        }
    }
    static _hmacFrom(p: const SecParams&) : HmacKey! throws(CryptoException) {
        secRequireOnly(p, String("keySize"));
        material: SecretBytes! = p.material();
        try {
            if (p.number32(String("keySize")) != (unsigned int) material.size())
                throw CryptoKeyMismatchException();
            return HmacKey::fromBytes(material._data);
        } finally {
            delete material;
        }
    }
    static _prkFrom(p: const SecParams&, hkdf: const Hkdf&) : HkdfPrk! throws(CryptoException) {
        secRequireOnly(p, String("digest"));
        digest: String = hkdf.algorithm();
        if (!(p.text(String("digest")) == digest)) throw CryptoKeyMismatchException();
        material: SecretBytes! = p.material();
        try {
            if (material.size() != hkdf.hashSize()) throw CryptoKeyMismatchException();
            return hkdf.importPrk(material._data);
        } finally {
            delete material;
        }
    }
    static _prkDigest(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : Hkdf! throws(CryptoException) {
        p: SecParams! = _recordOf(json, String("hkdf-prk"), policy);
        try {
            secRequireOnly(p, String("digest"));
            h: Hkdf! = Hkdf::create(p.text(String("digest")));
            if (h == null) throw CryptoUnsupportedException();
            return h;
        } finally {
            delete p;
        }
    }
public:
    // ---- Raw key bytes ----

    static exportRaw(key: const SymmetricKey&) : SecretBytes! throws(CryptoException) {
        return secExportBytes(key.keySize(), null, key._native);
    }
    static exportRaw(key: const HmacKey&) : SecretBytes! throws(CryptoException) {
        return secExportBytes(key.keySize(), key._native, null);
    }
    static exportRaw(prk: const HkdfPrk&) : SecretBytes! throws(CryptoException) {
        raw: unsigned byte[]! = prk.exportBytes();
        try {
            return SecretBytes::copyOf(raw);
        } finally {
            serWipe(raw);
            delete raw;
        }
    }
    static loadSymmetricRaw(cipher: const SymmetricCipher&, raw: const SecretBytes&)
            : SymmetricKey! throws(CryptoException) {
        return cipher.importKey(raw._data);
    }
    static loadHmacRaw(raw: const SecretBytes&) : HmacKey! throws(CryptoException) {
        return HmacKey::fromBytes(raw._data);
    }
    static loadPrkRaw(hkdf: const Hkdf&, raw: const SecretBytes&) : HkdfPrk! throws(CryptoException) {
        return hkdf.importPrk(raw._data);
    }

    // ---- Symmetric key records ----

    /** Clear record: key size and, when includeCipher is true, the cipher descriptor. */
    static exportSymmetricRecord(key: const SymmetricKey&, cipher: const SymmetricCipher&,
            includeCipher: bool) : SecretBytes! throws(CryptoException) {
        if (key.keySize() != cipher.keySize()) throw CryptoKeyMismatchException();
        p: SecParams! = SecParams::create();
        raw: SecretBytes! = exportRaw(key);
        try {
            p.setUint(String("keySize"), (unsigned long) key.keySize());
            if (includeCipher) secPutCipher(p, true, cipher);
            return secEncodeRecord(String("symmetric-key"), p, raw._data, CryptoLoadPolicy::defaults());
        } finally {
            delete raw;
            delete p;
        }
    }
    static loadSymmetricRecord(json: const unsigned byte[], cipher: const SymmetricCipher&,
            policy: CryptoLoadPolicy) : SymmetricKey! throws(CryptoException) {
        p: SecParams! = _recordOf(json, String("symmetric-key"), policy);
        try {
            return _symmetricFrom(p, cipher);
        } finally {
            delete p;
        }
    }
    /** The cipher described by a record carrying cipher metadata (no key is built). */
    static symmetricRecordCipher(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : SymmetricCipher! throws(CryptoException) {
        p: SecParams! = _recordOf(json, String("symmetric-key"), policy);
        try {
            if (!p.has(String("cipher.algorithm"))) throw CryptoMalformedInputException();
            return secBuildCipher(p, true);
        } finally {
            delete p;
        }
    }
    static exportSymmetricRecordEncrypted(key: const SymmetricKey&, cipher: const SymmetricCipher&,
            includeCipher: bool, options: const JweEncryptOptions&, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        return _protect(exportSymmetricRecord(key, cipher, includeCipher), String("symmetric-key"),
            options, inputs, callback);
    }
    static exportSymmetricRecordEncrypted(key: const SymmetricKey&, cipher: const SymmetricCipher&,
            includeCipher: bool, options: const JweEncryptOptions&, inputs: const EncryptionInputs&)
            : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = _noCallback();
        try {
            return exportSymmetricRecordEncrypted(key, cipher, includeCipher, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadSymmetricRecordEncrypted(jwe: const unsigned byte[], cipher: const SymmetricCipher&,
            options: const JweLoadOptions&, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : SymmetricKey! throws(CryptoException) {
        record: SecretBytes! = _unprotect(jwe, options, String("symmetric-key"), inputs, callback);
        try {
            return loadSymmetricRecord(record._data, cipher, options.policy());
        } finally {
            delete record;
        }
    }
    static loadSymmetricRecordEncrypted(jwe: const unsigned byte[], cipher: const SymmetricCipher&,
            options: const JweLoadOptions&, inputs: const EncryptionInputs&)
            : SymmetricKey! throws(CryptoException) {
        callback: EncryptionInputCallback! = _noCallback();
        try {
            return loadSymmetricRecordEncrypted(jwe, cipher, options, inputs, callback);
        } finally {
            delete callback;
        }
    }

    // ---- HMAC key records ----

    static exportHmacRecord(key: const HmacKey&) : SecretBytes! throws(CryptoException) {
        p: SecParams! = SecParams::create();
        raw: SecretBytes! = exportRaw(key);
        try {
            p.setUint(String("keySize"), (unsigned long) key.keySize());
            return secEncodeRecord(String("hmac-key"), p, raw._data, CryptoLoadPolicy::defaults());
        } finally {
            delete raw;
            delete p;
        }
    }
    static loadHmacRecord(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : HmacKey! throws(CryptoException) {
        p: SecParams! = _recordOf(json, String("hmac-key"), policy);
        try {
            return _hmacFrom(p);
        } finally {
            delete p;
        }
    }
    static exportHmacRecordEncrypted(key: const HmacKey&, options: const JweEncryptOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        return _protect(exportHmacRecord(key), String("hmac-key"), options, inputs, callback);
    }
    static exportHmacRecordEncrypted(key: const HmacKey&, options: const JweEncryptOptions&,
            inputs: const EncryptionInputs&) : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = _noCallback();
        try {
            return exportHmacRecordEncrypted(key, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadHmacRecordEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : HmacKey! throws(CryptoException) {
        record: SecretBytes! = _unprotect(jwe, options, String("hmac-key"), inputs, callback);
        try {
            return loadHmacRecord(record._data, options.policy());
        } finally {
            delete record;
        }
    }
    static loadHmacRecordEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&,
            inputs: const EncryptionInputs&) : HmacKey! throws(CryptoException) {
        callback: EncryptionInputCallback! = _noCallback();
        try {
            return loadHmacRecordEncrypted(jwe, options, inputs, callback);
        } finally {
            delete callback;
        }
    }

    // ---- HKDF pseudo-random key records ----

    static exportPrkRecord(prk: const HkdfPrk&) : SecretBytes! throws(CryptoException) {
        p: SecParams! = SecParams::create();
        raw: SecretBytes! = exportRaw(prk);
        try {
            digest: String = prk.algorithm();
            p.setString(String("digest"), digest);
            return secEncodeRecord(String("hkdf-prk"), p, raw._data, CryptoLoadPolicy::defaults());
        } finally {
            delete raw;
            delete p;
        }
    }
    /** Loads under a trusted Hkdf: its digest must match the record. */
    static loadPrkRecord(json: const unsigned byte[], hkdf: const Hkdf&, policy: CryptoLoadPolicy)
            : HkdfPrk! throws(CryptoException) {
        p: SecParams! = _recordOf(json, String("hkdf-prk"), policy);
        try {
            return _prkFrom(p, hkdf);
        } finally {
            delete p;
        }
    }
    /** Loads under the Hkdf named by the record digest. */
    static loadPrkRecord(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : HkdfPrk! throws(CryptoException) {
        hkdf: Hkdf! = _prkDigest(json, policy);
        try {
            return loadPrkRecord(json, hkdf, policy);
        } finally {
            delete hkdf;
        }
    }
    static exportPrkRecordEncrypted(prk: const HkdfPrk&, options: const JweEncryptOptions&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        return _protect(exportPrkRecord(prk), String("hkdf-prk"), options, inputs, callback);
    }
    static exportPrkRecordEncrypted(prk: const HkdfPrk&, options: const JweEncryptOptions&,
            inputs: const EncryptionInputs&) : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = _noCallback();
        try {
            return exportPrkRecordEncrypted(prk, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadPrkRecordEncrypted(jwe: const unsigned byte[], hkdf: const Hkdf&,
            options: const JweLoadOptions&, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : HkdfPrk! throws(CryptoException) {
        record: SecretBytes! = _unprotect(jwe, options, String("hkdf-prk"), inputs, callback);
        try {
            return loadPrkRecord(record._data, hkdf, options.policy());
        } finally {
            delete record;
        }
    }
    static loadPrkRecordEncrypted(jwe: const unsigned byte[], hkdf: const Hkdf&,
            options: const JweLoadOptions&, inputs: const EncryptionInputs&)
            : HkdfPrk! throws(CryptoException) {
        callback: EncryptionInputCallback! = _noCallback();
        try {
            return loadPrkRecordEncrypted(jwe, hkdf, options, inputs, callback);
        } finally {
            delete callback;
        }
    }

    // ---- JWK oct and AES key wrap conveniences ----

    static exportHmacJwk(key: const HmacKey&, kid: const String&) : SecretBytes! throws(CryptoException) {
        raw: SecretBytes! = exportRaw(key);
        try {
            return JsonWebKeySerialization::exportSecretUnencrypted(raw, kid);
        } finally {
            delete raw;
        }
    }
    static loadHmacJwk(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : HmacKey! throws(CryptoException) {
        raw: SecretBytes! = JsonWebKeySerialization::loadSecret(json, policy);
        try {
            return HmacKey::fromBytes(raw._data);
        } finally {
            delete raw;
        }
    }
    static exportSymmetricJwk(key: const SymmetricKey&, kid: const String&)
            : SecretBytes! throws(CryptoException) {
        raw: SecretBytes! = exportRaw(key);
        try {
            return JsonWebKeySerialization::exportSecretUnencrypted(raw, kid);
        } finally {
            delete raw;
        }
    }
    static loadSymmetricJwk(json: const unsigned byte[], cipher: const SymmetricCipher&,
            policy: CryptoLoadPolicy) : SymmetricKey! throws(CryptoException) {
        raw: SecretBytes! = JsonWebKeySerialization::loadSecret(json, policy);
        try {
            return cipher.importKey(raw._data);
        } finally {
            delete raw;
        }
    }
    /** Wraps the key bytes with AES-KW (RFC 3394). */
    static wrapSymmetric(key: const SymmetricKey&, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        raw: SecretBytes! = exportRaw(key);
        try {
            return AesKeyWrap::wrap(raw, CryptoLoadPolicy::defaults(), inputs, callback);
        } finally {
            delete raw;
        }
    }
    static unwrapSymmetric(wrapped: const unsigned byte[], cipher: const SymmetricCipher&,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : SymmetricKey! throws(CryptoException) {
        raw: SecretBytes! = AesKeyWrap::unwrap(wrapped, CryptoLoadPolicy::defaults(), inputs, callback);
        try {
            return cipher.importKey(raw._data);
        } finally {
            delete raw;
        }
    }
    static wrapSymmetric(key: const SymmetricKey&, inputs: const EncryptionInputs&)
            : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return wrapSymmetric(key, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static wrapSymmetric(key: const SymmetricKey&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return wrapSymmetric(key, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static wrapSymmetric(key: const SymmetricKey&) : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return wrapSymmetric(key, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static unwrapSymmetric(wrapped: const unsigned byte[], cipher: const SymmetricCipher&,
            inputs: const EncryptionInputs&) : SymmetricKey! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return unwrapSymmetric(wrapped, cipher, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static unwrapSymmetric(wrapped: const unsigned byte[], cipher: const SymmetricCipher&,
            callback: EncryptionInputCallback&) : SymmetricKey! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return unwrapSymmetric(wrapped, cipher, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static unwrapSymmetric(wrapped: const unsigned byte[], cipher: const SymmetricCipher&)
            : SymmetricKey! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return unwrapSymmetric(wrapped, cipher, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    // Consistent forms: inputs+callback, inputs-only, callback-only, neither.
    static exportSymmetricRecordEncrypted(key: const SymmetricKey&, cipher: const SymmetricCipher&, includeCipher: bool, options: const JweEncryptOptions&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return exportSymmetricRecordEncrypted(key, cipher, includeCipher, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static exportSymmetricRecordEncrypted(key: const SymmetricKey&, cipher: const SymmetricCipher&, includeCipher: bool, options: const JweEncryptOptions&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportSymmetricRecordEncrypted(key, cipher, includeCipher, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static loadSymmetricRecordEncrypted(jwe: const unsigned byte[], cipher: const SymmetricCipher&, options: const JweLoadOptions&, callback: EncryptionInputCallback&)
            : SymmetricKey! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return loadSymmetricRecordEncrypted(jwe, cipher, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static loadSymmetricRecordEncrypted(jwe: const unsigned byte[], cipher: const SymmetricCipher&, options: const JweLoadOptions&)
            : SymmetricKey! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadSymmetricRecordEncrypted(jwe, cipher, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static exportHmacRecordEncrypted(key: const HmacKey&, options: const JweEncryptOptions&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return exportHmacRecordEncrypted(key, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static exportHmacRecordEncrypted(key: const HmacKey&, options: const JweEncryptOptions&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportHmacRecordEncrypted(key, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static loadHmacRecordEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&, callback: EncryptionInputCallback&)
            : HmacKey! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return loadHmacRecordEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static loadHmacRecordEncrypted(jwe: const unsigned byte[], options: const JweLoadOptions&)
            : HmacKey! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadHmacRecordEncrypted(jwe, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static exportPrkRecordEncrypted(prk: const HkdfPrk&, options: const JweEncryptOptions&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return exportPrkRecordEncrypted(prk, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static exportPrkRecordEncrypted(prk: const HkdfPrk&, options: const JweEncryptOptions&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportPrkRecordEncrypted(prk, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
    static loadPrkRecordEncrypted(jwe: const unsigned byte[], hkdf: const Hkdf&, options: const JweLoadOptions&, callback: EncryptionInputCallback&)
            : HkdfPrk! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        try {
            return loadPrkRecordEncrypted(jwe, hkdf, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    static loadPrkRecordEncrypted(jwe: const unsigned byte[], hkdf: const Hkdf&, options: const JweLoadOptions&)
            : HkdfPrk! throws(CryptoException) {
        inputs: EncryptionInputs! = new EncryptionInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadPrkRecordEncrypted(jwe, hkdf, options, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
}

// ---- Configuration descriptors -------------------------------------------------------

/**
 * Secret-free configuration descriptors ("k.crypto.configuration" v1): Hkdf digest,
 * PasswordKdf algorithm and costs, and SymmetricCipher descriptor. Never encrypted and
 * never asks a callback. Loading rejects unknown members (strict schema), unknown
 * versions or algorithms (CryptoUnsupportedException) and any secret-looking member, and
 * re-validates every value through the normal factories. For password KDFs the limits
 * stored in the document are intersected with the caller's trusted local limits: the
 * smaller bound always wins.
 */
public final class CryptoConfigurationSerialization {
private:
    static _limitsPolicy() : CryptoLoadPolicy { return CryptoLoadPolicy::defaults(); }

    static _encode(kind: const String&, p: const SecParams&, policy: CryptoLoadPolicy)
            : unsigned byte[]! throws(CryptoException) {
        limits: unsigned long[]! = joseDefaultLimits(policy);
        k: unsigned byte[]! = kind.toUtf8();
        try {
            status: int = 0;
            return joseTake(__k_jose_config_encode(&k[0u], p.native(), &limits[0u], &status), status);
        } finally {
            delete k;
            delete limits;
        }
    }

    static _decode(json: const unsigned byte[], expected: const String&, policy: CryptoLoadPolicy)
            : SecParams! throws(CryptoException) {
        limits: unsigned long[]! = joseDefaultLimits(policy);
        try {
            status: int = 0;
            native: NativeJoseParams* = __k_jose_config_decode(pwkdfData(json), (unsigned long) json.size,
                &limits[0u], &status);
            p: SecParams! = SecParams::adopt(native, status);
            if (!(p.recordKind() == expected)) {
                delete p;
                throw CryptoKeyMismatchException();
            }
            return p;
        } finally {
            delete limits;
        }
    }

    static _minLimit(a: unsigned long, b: unsigned long) : unsigned long {
        if (a < b) return a;
        return b;
    }
public:
    // ---- Hkdf ----

    static exportHkdf(hkdf: const Hkdf&, policy: CryptoLoadPolicy) : unsigned byte[]! throws(CryptoException) {
        p: SecParams! = SecParams::create();
        try {
            digest: String = hkdf.algorithm();
            p.setString(String("digest"), digest);
            return _encode(String("hkdf"), p, policy);
        } finally {
            delete p;
        }
    }
    static exportHkdf(hkdf: const Hkdf&) : unsigned byte[]! throws(CryptoException) {
        return exportHkdf(hkdf, CryptoLoadPolicy::defaults());
    }
    static loadHkdf(json: const unsigned byte[], policy: CryptoLoadPolicy) : Hkdf! throws(CryptoException) {
        p: SecParams! = _decode(json, String("hkdf"), policy);
        try {
            secRequireOnly(p, String("digest"));
            h: Hkdf! = Hkdf::create(p.text(String("digest")));
            if (h == null) throw CryptoUnsupportedException();
            return h;
        } finally {
            delete p;
        }
    }

    // ---- PasswordKdf ----

    static exportPasswordKdf(kdf: const PasswordKdf&, policy: CryptoLoadPolicy)
            : unsigned byte[]! throws(CryptoException) {
        p: SecParams! = SecParams::create();
        try {
            algorithm: PasswordKdfAlgorithm = kdf.algorithm();
            if (algorithm == PasswordKdfAlgorithm::Argon2id) {
                o: Argon2idOptions = kdf.argon2idOptions();
                p.setString(String("algorithm"), String("argon2id"));
                p.setUint(String("version"), (unsigned long) kdf.version());
                p.setUint(String("memoryKiB"), (unsigned long) o.memoryKiB());
                p.setUint(String("iterations"), (unsigned long) o.iterations());
                p.setUint(String("lanes"), (unsigned long) o.lanes());
            } else if (algorithm == PasswordKdfAlgorithm::Scrypt) {
                o: ScryptOptions = kdf.scryptOptions();
                p.setString(String("algorithm"), String("scrypt"));
                p.setUint(String("n"), o.n());
                p.setUint(String("r"), (unsigned long) o.r());
                p.setUint(String("p"), (unsigned long) o.p());
            } else {
                o: Pbkdf2Options = kdf.pbkdf2Options();
                p.setString(String("algorithm"), String("pbkdf2"));
                p.setString(String("digest"), String(kdf.digestAlgorithm()));
                p.setUint(String("iterations"), (unsigned long) o.iterations());
                if (o.validation() == Pbkdf2Validation::Compatibility)
                    p.setString(String("validation"), String("compatibility"));
                else
                    p.setString(String("validation"), String("standard"));
            }
            l: PasswordKdfLimits = kdf.limits();
            p.setUint(String("limits.maxPasswordSize"), l.maxPasswordSize());
            p.setUint(String("limits.maxSaltSize"), l.maxSaltSize());
            p.setUint(String("limits.maxOutputSize"), l.maxOutputSize());
            p.setUint(String("limits.maxMemory"), l.maxMemory());
            p.setUint(String("limits.maxThreads"), l.maxThreads());
            p.setUint(String("limits.maxCpuCost"), l.maxCpuCost());
            return _encode(String("password-kdf"), p, policy);
        } finally {
            delete p;
        }
    }
    static exportPasswordKdf(kdf: const PasswordKdf&) : unsigned byte[]! throws(CryptoException) {
        return exportPasswordKdf(kdf, CryptoLoadPolicy::defaults());
    }

    /**
     * Rebuilds a PasswordKdf. Limits are the per-field minimum of the document limits
     * (when present) and localLimits, so a document can only tighten, never relax, the
     * local trust boundary.
     */
    static loadPasswordKdf(json: const unsigned byte[], localLimits: const PasswordKdfLimits&,
            policy: CryptoLoadPolicy) : PasswordKdf! throws(CryptoException) {
        p: SecParams! = _decode(json, String("password-kdf"), policy);
        try {
            limitsList: String = String("limits.maxPasswordSize,limits.maxSaltSize,limits.maxOutputSize,limits.maxMemory,limits.maxThreads,limits.maxCpuCost");
            algorithm: String = p.text(String("algorithm"));

            limits: PasswordKdfLimits = localLimits;
            if (p.has(String("limits.maxPasswordSize")))
                limits = limits.withMaxPasswordSize(_minLimit(limits.maxPasswordSize(), p.number(String("limits.maxPasswordSize"))));
            if (p.has(String("limits.maxSaltSize")))
                limits = limits.withMaxSaltSize(_minLimit(limits.maxSaltSize(), p.number(String("limits.maxSaltSize"))));
            if (p.has(String("limits.maxOutputSize")))
                limits = limits.withMaxOutputSize(_minLimit(limits.maxOutputSize(), p.number(String("limits.maxOutputSize"))));
            if (p.has(String("limits.maxMemory")))
                limits = limits.withMaxMemory(_minLimit(limits.maxMemory(), p.number(String("limits.maxMemory"))));
            if (p.has(String("limits.maxThreads")))
                limits = limits.withMaxThreads(_minLimit(limits.maxThreads(), p.number(String("limits.maxThreads"))));
            if (p.has(String("limits.maxCpuCost")))
                limits = limits.withMaxCpuCost(_minLimit(limits.maxCpuCost(), p.number(String("limits.maxCpuCost"))));

            result: PasswordKdf! = null;
            if (algorithm == String("argon2id")) {
                secRequireOnly(p, String("algorithm,version,memoryKiB,iterations,lanes,limits.maxPasswordSize,limits.maxSaltSize,limits.maxOutputSize,limits.maxMemory,limits.maxThreads,limits.maxCpuCost"));
                if (p.number(String("version")) != 19uL) throw CryptoUnsupportedException();
                result = PasswordKdf::Argon2id(Argon2idOptions(p.number32(String("memoryKiB")),
                    p.number32(String("iterations")), p.number32(String("lanes"))), limits);
            } else if (algorithm == String("scrypt")) {
                secRequireOnly(p, String("algorithm,n,r,p,limits.maxPasswordSize,limits.maxSaltSize,limits.maxOutputSize,limits.maxMemory,limits.maxThreads,limits.maxCpuCost"));
                result = PasswordKdf::Scrypt(ScryptOptions(p.number(String("n")),
                    p.number32(String("r")), p.number32(String("p"))), limits);
            } else if (algorithm == String("pbkdf2")) {
                secRequireOnly(p, String("algorithm,digest,iterations,validation,limits.maxPasswordSize,limits.maxSaltSize,limits.maxOutputSize,limits.maxMemory,limits.maxThreads,limits.maxCpuCost"));
                validation: String = p.text(String("validation"));
                mode: Pbkdf2Validation = Pbkdf2Validation::Standard;
                if (validation == String("compatibility")) mode = Pbkdf2Validation::Compatibility;
                else if (!(validation == String("standard"))) throw CryptoUnsupportedException();
                result = PasswordKdf::Pbkdf2(p.text(String("digest")),
                    Pbkdf2Options(p.number32(String("iterations")), mode), limits);
            } else {
                throw CryptoUnsupportedException();
            }
            if (result == null) throw CryptoUnsupportedException();
            return result;
        } finally {
            delete p;
        }
    }
    static loadPasswordKdf(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : PasswordKdf! throws(CryptoException) {
        return loadPasswordKdf(json, PasswordKdfLimits::defaults(), policy);
    }

    // ---- SymmetricCipher ----

    static exportSymmetricCipher(cipher: const SymmetricCipher&, policy: CryptoLoadPolicy)
            : unsigned byte[]! throws(CryptoException) {
        p: SecParams! = SecParams::create();
        try {
            secPutCipher(p, false, cipher);
            return _encode(String("symmetric-cipher"), p, policy);
        } finally {
            delete p;
        }
    }
    static exportSymmetricCipher(cipher: const SymmetricCipher&) : unsigned byte[]! throws(CryptoException) {
        return exportSymmetricCipher(cipher, CryptoLoadPolicy::defaults());
    }
    static loadSymmetricCipher(json: const unsigned byte[], policy: CryptoLoadPolicy)
            : SymmetricCipher! throws(CryptoException) {
        p: SecParams! = _decode(json, String("symmetric-cipher"), policy);
        try {
            secRequireOnly(p, String("algorithm,keyBits,mode,nonceSize,tagSize,padding"));
            return secBuildCipher(p, false);
        } finally {
            delete p;
        }
    }
}
