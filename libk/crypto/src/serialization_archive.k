/*
 * K Language standard library -- key archives (PKCS#12) and OpenSSH key serialization
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

private struct NativeKeyArchive {}
private struct NativeSshResult {}

@ffi::Extern("C") private __k_arc_new() : NativeKeyArchive*;
@ffi::Extern("C") private __k_arc_free(a: NativeKeyArchive*);
@ffi::Extern("C") private __k_arc_count(a: NativeKeyArchive*) : unsigned long;
@ffi::Extern("C") private __k_arc_add(a: NativeKeyArchive*, key: NativeAsymmetricKey*,
    name: const unsigned byte*, nameLength: unsigned long, hasName: int,
    id: const unsigned byte*, idLength: unsigned long, hasId: int,
    limits: const unsigned long*) : int;
@ffi::Extern("C") private __k_arc_key(a: NativeKeyArchive*, index: unsigned long) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_arc_has_name(a: NativeKeyArchive*, index: unsigned long) : int;
@ffi::Extern("C") private __k_arc_has_id(a: NativeKeyArchive*, index: unsigned long) : int;
@ffi::Extern("C") private __k_arc_name(a: NativeKeyArchive*, index: unsigned long) : NativeSerBuffer*;
@ffi::Extern("C") private __k_arc_id(a: NativeKeyArchive*, index: unsigned long) : NativeSerBuffer*;
@ffi::Extern("C") private __k_arc_utf8_valid(data: const unsigned byte*, length: unsigned long) : int;

@ffi::Extern("C") private __k_arc_p12_inspect(data: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, info: unsigned long*) : int;
@ffi::Extern("C") private __k_arc_p12_load(data: const unsigned byte*, length: unsigned long,
    enc: const unsigned byte*, encLength: unsigned long, encPresent: int,
    mac: const unsigned byte*, macLength: unsigned long, macPresent: int,
    limits: const unsigned long*, status: int*) : NativeKeyArchive*;
@ffi::Extern("C") private __k_arc_p12_check_export(a: NativeKeyArchive*, encIterations: unsigned long,
    macIterations: unsigned long, limits: const unsigned long*) : int;
@ffi::Extern("C") private __k_arc_p12_export(a: NativeKeyArchive*, encIterations: unsigned long,
    macIterations: unsigned long, enc: const unsigned byte*, encLength: unsigned long, encPresent: int,
    mac: const unsigned byte*, macLength: unsigned long, macPresent: int,
    limits: const unsigned long*, status: int*) : NativeSerBuffer*;

@ffi::Extern("C") private __k_arc_ssh_result_free(r: NativeSshResult*);
@ffi::Extern("C") private __k_arc_ssh_result_priv(r: NativeSshResult*) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_arc_ssh_result_pub(r: NativeSshResult*) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_arc_ssh_result_comment(r: NativeSshResult*) : NativeSerBuffer*;
@ffi::Extern("C") private __k_arc_ssh_result_info(r: NativeSshResult*, which: int) : unsigned long;
@ffi::Extern("C") private __k_arc_ssh_parse_public(data: const unsigned byte*, length: unsigned long,
    text: int, limits: const unsigned long*, status: int*) : NativeSshResult*;
@ffi::Extern("C") private __k_arc_ssh_inspect(data: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, info: unsigned long*) : int;
@ffi::Extern("C") private __k_arc_ssh_decode_private(data: const unsigned byte*, length: unsigned long,
    password: const unsigned byte*, passwordLength: unsigned long, hasPassword: int,
    limits: const unsigned long*, status: int*) : NativeSshResult*;
@ffi::Extern("C") private __k_arc_ssh_export_public(key: NativeAsymmetricKey*, text: int,
    comment: const unsigned byte*, commentLength: unsigned long,
    limits: const unsigned long*, status: int*) : NativeSerBuffer*;
@ffi::Extern("C") private __k_arc_ssh_check_export(key: NativeAsymmetricKey*, encrypted: int,
    rounds: unsigned long, saltLength: unsigned long, limits: const unsigned long*) : int;
@ffi::Extern("C") private __k_arc_ssh_export_private(key: NativeAsymmetricKey*,
    comment: const unsigned byte*, commentLength: unsigned long, encrypted: int,
    password: const unsigned byte*, passwordLength: unsigned long,
    salt: const unsigned byte*, saltLength: unsigned long, rounds: unsigned long,
    limits: const unsigned long*, status: int*) : NativeSerBuffer*;

private arcFlag(value: bool) : int {
    if (value) return 1;
    return 0;
}
/** The UTF-8 bytes of text without the terminator. */
private arcUtf8(text: const String&) : unsigned byte[]! {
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
        return result;
    } finally {
        delete encoded;
    }
}
/** Borrowed-bytes view of one credential: present (possibly empty) or absent; wiped on release. */
private final class ArcSecret {
private:
    _bytes: unsigned byte[]!;
    _present: bool;

    ArcSecret(other: const ArcSecret&) -> delete;
    operator =(other: const ArcSecret&) -> delete;
public:
    ArcSecret() : _present(false) {
        _bytes = new unsigned byte[0u];
    }
    ArcSecret(value: const SecretBytes&) : _present(true) {
        _bytes = value.copyBytes();
    }
    ~ArcSecret() {
        if (_bytes != null) {
            serWipe(_bytes);
            delete _bytes;
            _bytes = null;
        }
    }
    const present() : bool { return _present; }
    const length() : unsigned long { return (unsigned long) _bytes.size; }
    /** Null when absent or empty; use present() to tell them apart. */
    const data() : const unsigned byte* { return pwkdfData(_bytes); }
}

/**
 * Archive-level limits: the shared load policy plus the maximum number of keys
 * (default 64). Bounds apply to loads, to exports and to building an archive.
 */
public final struct CryptoArchivePolicy {
private:
    _policy: CryptoLoadPolicy;
    _maxEntries: unsigned long;
public:
    CryptoArchivePolicy(policy: CryptoLoadPolicy, maxEntries: unsigned long)
        : _policy(policy), _maxEntries(maxEntries) {}
    static defaults() : CryptoArchivePolicy {
        return CryptoArchivePolicy(CryptoLoadPolicy::defaults(), 0uL);
    }
    const withPolicy(v: CryptoLoadPolicy) : CryptoArchivePolicy {
        return CryptoArchivePolicy(v, _maxEntries);
    }
    const withMaxEntries(v: unsigned long) : CryptoArchivePolicy {
        return CryptoArchivePolicy(_policy, v);
    }
    const policy() : CryptoLoadPolicy { return _policy; }
    const maxEntries() : unsigned long { return _maxEntries; }

    /** Native KS_LIM_* array with the entry limit applied. */
    const toArray() : unsigned long[]! {
        a: unsigned long[]! = _policy.toArray();
        a[3u] = _maxEntries;
        return a;
    }
}

/**
 * PKCS#12 export parameters. Zero iterations select the default (600000) for the PBKDF2
 * protecting the keys and for the integrity MAC. The archive always carries
 * pkcs8ShroudedKeyBags (PBES2 PBKDF2-HMAC-SHA256 + AES-256-CBC) and an HMAC-SHA256 MAC.
 */
public final struct Pkcs12ExportOptions {
private:
    _encIterations: unsigned long;
    _macIterations: unsigned long;
    _policy: CryptoArchivePolicy;
public:
    Pkcs12ExportOptions(encIterations: unsigned long, macIterations: unsigned long,
                        policy: CryptoArchivePolicy)
        : _encIterations(encIterations), _macIterations(macIterations), _policy(policy) {}
    static defaults() : Pkcs12ExportOptions {
        return Pkcs12ExportOptions(0uL, 0uL, CryptoArchivePolicy::defaults());
    }
    const withEncryptionIterations(v: unsigned long) : Pkcs12ExportOptions {
        return Pkcs12ExportOptions(v, _macIterations, _policy);
    }
    const withMacIterations(v: unsigned long) : Pkcs12ExportOptions {
        return Pkcs12ExportOptions(_encIterations, v, _policy);
    }
    const withPolicy(v: CryptoArchivePolicy) : Pkcs12ExportOptions {
        return Pkcs12ExportOptions(_encIterations, _macIterations, v);
    }
    const encryptionIterations() : unsigned long { return _encIterations; }
    const macIterations() : unsigned long { return _macIterations; }
    const policy() : CryptoArchivePolicy { return _policy; }
}

/** Secret-free preflight result of a PKCS#12 archive. */
public final struct Pkcs12Info {
private:
    _keyCount: unsigned long;
    _needsEncryption: bool;
    _macIterations: unsigned long;
    _maxIterations: unsigned long;
    _totalIterations: unsigned long;
    _legacy: bool;
public:
    Pkcs12Info(keyCount: unsigned long, needsEncryption: bool, macIterations: unsigned long,
               maxIterations: unsigned long, totalIterations: unsigned long, legacy: bool)
        : _keyCount(keyCount), _needsEncryption(needsEncryption), _macIterations(macIterations),
          _maxIterations(maxIterations), _totalIterations(totalIterations), _legacy(legacy) {}
    /** Keys directly visible without decrypting encrypted safes. */
    const visibleKeyCount() : unsigned long { return _keyCount; }
    /** True when an encryption credential (Password) is needed besides the MAC credential. */
    const needsEncryptionPassword() : bool { return _needsEncryption; }
    const macIterations() : unsigned long { return _macIterations; }
    const maxIterations() : unsigned long { return _maxIterations; }
    const totalIterations() : unsigned long { return _totalIterations; }
    const usesLegacyPbe() : bool { return _legacy; }
}

/**
 * OpenSSH options. Load: the policy (input, salt, password, RSA bounds) and the maximum
 * accepted bcrypt rounds (0 selects 1024). Export: bcrypt rounds (default 16) and the
 * generated salt size (default 16, 8..max) used when no salt input is supplied.
 */
public final struct OpenSshOptions {
private:
    _policy: CryptoLoadPolicy;
    _maxRounds: unsigned long;
    _rounds: unsigned long;
    _saltSize: unsigned long;
public:
    OpenSshOptions(policy: CryptoLoadPolicy, maxRounds: unsigned long, rounds: unsigned long,
                   saltSize: unsigned long)
        : _policy(policy), _maxRounds(maxRounds), _rounds(rounds), _saltSize(saltSize) {}
    static defaults() : OpenSshOptions {
        return OpenSshOptions(CryptoLoadPolicy::defaults(), 0uL, 16uL, 16uL);
    }
    const withPolicy(v: CryptoLoadPolicy) : OpenSshOptions {
        return OpenSshOptions(v, _maxRounds, _rounds, _saltSize);
    }
    const withMaxRounds(v: unsigned long) : OpenSshOptions {
        return OpenSshOptions(_policy, v, _rounds, _saltSize);
    }
    const withRounds(v: unsigned long) : OpenSshOptions {
        return OpenSshOptions(_policy, _maxRounds, v, _saltSize);
    }
    const withSaltSize(v: unsigned long) : OpenSshOptions {
        return OpenSshOptions(_policy, _maxRounds, _rounds, v);
    }
    const policy() : CryptoLoadPolicy { return _policy; }
    const maxRounds() : unsigned long { return _maxRounds; }
    const rounds() : unsigned long { return _rounds; }
    const saltSize() : unsigned long { return _saltSize; }

    /** Native layout: max_input, max_rounds, max_salt, max_password, min_rsa, max_rsa. */
    const toArray() : unsigned long[]! {
        a: unsigned long[]! = new unsigned long[6u];
        a[0u] = _policy.maxInput();
        a[1u] = _maxRounds;
        a[2u] = _policy.maxSalt();
        a[3u] = _policy.maxPassword();
        a[4u] = _policy.minRsaBits();
        a[5u] = _policy.maxRsaBits();
        return a;
    }
}

/** Public metadata of an OpenSSH private file, readable without any password. */
public final struct OpenSshKeyInfo {
private:
    _keyType: AsymmetricKeyType;
    _bits: unsigned int;
    _encrypted: bool;
    _rounds: unsigned long;
    _saltSize: unsigned long;
public:
    OpenSshKeyInfo(keyType: AsymmetricKeyType, bits: unsigned int, encrypted: bool,
                   rounds: unsigned long, saltSize: unsigned long)
        : _keyType(keyType), _bits(bits), _encrypted(encrypted), _rounds(rounds),
          _saltSize(saltSize) {}
    const keyType() : AsymmetricKeyType { return _keyType; }
    /** RSA modulus bits; 256/384/521 for EC; 256 for Ed25519. */
    const bits() : unsigned int { return _bits; }
    const encrypted() : bool { return _encrypted; }
    /** bcrypt rounds; zero when not encrypted. */
    const rounds() : unsigned long { return _rounds; }
    const saltSize() : unsigned long { return _saltSize; }
}

/**
 * An owned collection of private keys with PKCS#12 bag attributes (friendlyName and
 * localKeyId). It is the builder for exports and the result of loads. Keys are held
 * by reference: adding a key does not consume the caller's owner, and accessors return
 * new independent owners. No key is ever re-encoded to be wrapped.
 */
public final class CryptoKeyArchive {
    friend CryptoArchiveSerialization;
private:
    _native: NativeKeyArchive*;

    CryptoKeyArchive(native: NativeKeyArchive*) : _native(native) {}
    CryptoKeyArchive(other: const CryptoKeyArchive&) -> delete;
    operator =(other: const CryptoKeyArchive&) -> delete;

    _addNative(key: NativeAsymmetricKey*, hasName: bool, name: const String&, hasId: bool,
               id: const unsigned byte[]) : CryptoKeyArchive& throws(CryptoException) {
        if (_native == null) throw CryptoOperationException();
        nameBytes: unsigned byte[]! = arcUtf8(name);
        limits: unsigned long[]! = CryptoArchivePolicy::defaults().toArray();
        try {
            serCheck(__k_arc_add(_native, key, pwkdfData(nameBytes), (unsigned long) nameBytes.size,
                arcFlag(hasName), pwkdfData(id), (unsigned long) id.size, arcFlag(hasId), &limits[0u]));
        } finally {
            delete nameBytes;
            delete limits;
        }
        return this;
    }

    const _keyAt(index: unsigned int) : NativeAsymmetricKey* throws(CryptoException) {
        if (_native == null) throw CryptoOperationException();
        key: NativeAsymmetricKey* = __k_arc_key(_native, (unsigned long) index);
        if (key == null) throw CryptoInvalidInputException();
        return key;
    }

    const _takeBytes(buffer: NativeSerBuffer*) : unsigned byte[]! throws(CryptoException) {
        if (buffer == null) throw CryptoInvalidInputException();
        return serTake(buffer);
    }
public:
    /** An empty archive. */
    CryptoKeyArchive() : _native(__k_arc_new()) {}

    ~CryptoKeyArchive() {
        __k_arc_free(_native);
        _native = null;
    }

    /** Adds a private key without attributes. */
    add(key: const OwnedPrivateKey&) : CryptoKeyArchive& throws(CryptoException) {
        none: unsigned byte[]! = new unsigned byte[0u];
        try {
            return _addNative(AsymmetricKeySerialization::_nativePrivate(key), false, String(""), false, none);
        } finally {
            delete none;
        }
    }
    /** Adds a private key with a friendlyName (strict UTF-8, at most 1024 bytes; empty is valid). */
    add(key: const OwnedPrivateKey&, friendlyName: const String&) : CryptoKeyArchive& throws(CryptoException) {
        none: unsigned byte[]! = new unsigned byte[0u];
        try {
            return _addNative(AsymmetricKeySerialization::_nativePrivate(key), true, friendlyName, false, none);
        } finally {
            delete none;
        }
    }
    /** Adds a private key with a localKeyId only (1..1024 bytes). */
    addWithLocalId(key: const OwnedPrivateKey&, localId: const unsigned byte[])
            : CryptoKeyArchive& throws(CryptoException) {
        return _addNative(AsymmetricKeySerialization::_nativePrivate(key), false, String(""), true, localId);
    }
    /** Adds a private key with both attributes. */
    add(key: const OwnedPrivateKey&, friendlyName: const String&, localId: const unsigned byte[])
            : CryptoKeyArchive& throws(CryptoException) {
        return _addNative(AsymmetricKeySerialization::_nativePrivate(key), true, friendlyName, true, localId);
    }

    /** Adds the private key of a keypair; the public half is not stored (it is derived on access). */
    add(pair: const RsaKeyPair&, friendlyName: const String&, localId: const unsigned byte[])
            : CryptoKeyArchive& throws(CryptoException) {
        priv: OwnedPrivateKey! = pair.privateKey();
        try {
            return add(priv, friendlyName, localId);
        } finally {
            delete priv;
        }
    }
    add(pair: const EcKeyPair&, friendlyName: const String&, localId: const unsigned byte[])
            : CryptoKeyArchive& throws(CryptoException) {
        priv: OwnedPrivateKey! = pair.privateKey();
        try {
            return add(priv, friendlyName, localId);
        } finally {
            delete priv;
        }
    }
    add(pair: const EdKeyPair&, friendlyName: const String&, localId: const unsigned byte[])
            : CryptoKeyArchive& throws(CryptoException) {
        priv: OwnedPrivateKey! = pair.privateKey();
        try {
            return add(priv, friendlyName, localId);
        } finally {
            delete priv;
        }
    }
    add(pair: const XKeyPair&, friendlyName: const String&, localId: const unsigned byte[])
            : CryptoKeyArchive& throws(CryptoException) {
        priv: OwnedPrivateKey! = pair.privateKey();
        try {
            return add(priv, friendlyName, localId);
        } finally {
            delete priv;
        }
    }

    /** Number of keys. */
    const size() : unsigned int { return (unsigned int) __k_arc_count(_native); }

    /** A new independent owner of the private key at index (insertion or archive order). */
    const privateKey(index: unsigned int) : PrivateKey! throws(CryptoException) {
        return AsymmetricKeySerialization::_wrapPrivate(_keyAt(index));
    }

    /** A new genuinely public-only owner derived from the private key at index. */
    const publicKey(index: unsigned int) : PublicKey! throws(CryptoException) {
        key: NativeAsymmetricKey* = _keyAt(index);
        try {
            return AsymmetricKeySerialization::_wrapPublic(AsymmetricKeySerialization::_publicHalf(key));
        } finally {
            __k_asym_free(key);
        }
    }

    const keyType(index: unsigned int) : AsymmetricKeyType throws(CryptoException) {
        key: NativeAsymmetricKey* = _keyAt(index);
        try {
            return AsymmetricKeySerialization::_typeOfKind(__k_ser_kind(key));
        } finally {
            __k_asym_free(key);
        }
    }

    const hasFriendlyName(index: unsigned int) : bool {
        return __k_arc_has_name(_native, (unsigned long) index) != 0;
    }
    /** The friendlyName; throws when the index is invalid or the attribute is absent. */
    const friendlyName(index: unsigned int) : String throws(CryptoException) {
        bytes: unsigned byte[]! = _takeBytes(__k_arc_name(_native, (unsigned long) index));
        try {
            return String(bytes);
        } finally {
            delete bytes;
        }
    }
    const hasLocalId(index: unsigned int) : bool {
        return __k_arc_has_id(_native, (unsigned long) index) != 0;
    }
    /** A copy of the localKeyId; throws when the index is invalid or the attribute is absent. */
    const localId(index: unsigned int) : unsigned byte[]! throws(CryptoException) {
        return _takeBytes(__k_arc_id(_native, (unsigned long) index));
    }

    /** Index of the first key with exactly this friendlyName, or -1. */
    const indexOfFriendlyName(name: const String&) : int throws(CryptoException) {
        count: unsigned int = size();
        i: unsigned int = 0u;
        while (i < count) {
            if (hasFriendlyName(i)) {
                candidate: String = friendlyName(i);
                if (candidate == name) return (int) i;
            }
            ++i;
        }
        return -1;
    }
}

/** Result of importing an OpenSSH public key: key and comment. */
public final class OpenSshPublicKeyData {
    friend CryptoArchiveSerialization;
private:
    _native: NativeSshResult*;

    OpenSshPublicKeyData(native: NativeSshResult*) : _native(native) {}
    OpenSshPublicKeyData(other: const OpenSshPublicKeyData&) -> delete;
    operator =(other: const OpenSshPublicKeyData&) -> delete;
public:
    ~OpenSshPublicKeyData() {
        __k_arc_ssh_result_free(_native);
        _native = null;
    }

    /** A new independent public-only owner. */
    const publicKey() : PublicKey! throws(CryptoException) {
        key: NativeAsymmetricKey* = __k_arc_ssh_result_pub(_native);
        if (key == null) throw CryptoOperationException();
        return CryptoArchiveSerialization::_publicOf(key);
    }
    const keyType() : AsymmetricKeyType throws(CryptoException) {
        return CryptoArchiveSerialization::_sshKeyType(_native);
    }
    /** Raw comment bytes (empty when absent). */
    const commentBytes() : unsigned byte[]! throws(CryptoException) {
        return CryptoArchiveSerialization::_sshComment(_native);
    }
    /** The comment as text; throws CryptoMalformedInputException when it is not UTF-8. */
    const comment() : String throws(CryptoException) {
        return CryptoArchiveSerialization::_sshCommentText(_native);
    }
}

/** Result of importing an OpenSSH private file: private key, public half and comment. */
public final class OpenSshPrivateKeyData {
    friend CryptoArchiveSerialization;
private:
    _native: NativeSshResult*;

    OpenSshPrivateKeyData(native: NativeSshResult*) : _native(native) {}
    OpenSshPrivateKeyData(other: const OpenSshPrivateKeyData&) -> delete;
    operator =(other: const OpenSshPrivateKeyData&) -> delete;

    const _privateNative() : NativeAsymmetricKey* throws(CryptoException) {
        key: NativeAsymmetricKey* = __k_arc_ssh_result_priv(_native);
        if (key == null) throw CryptoOperationException();
        return key;
    }
public:
    ~OpenSshPrivateKeyData() {
        __k_arc_ssh_result_free(_native);
        _native = null;
    }

    /** A new independent private key owner. */
    const privateKey() : PrivateKey! throws(CryptoException) {
        return CryptoArchiveSerialization::_privateOf(_privateNative());
    }
    /** A new public-only owner rebuilt from the public blob of the file. */
    const publicKey() : PublicKey! throws(CryptoException) {
        key: NativeAsymmetricKey* = __k_arc_ssh_result_pub(_native);
        if (key == null) throw CryptoOperationException();
        return CryptoArchiveSerialization::_publicOf(key);
    }
    /** Typed keypairs; the key family must match or CryptoKeyMismatchException is thrown. */
    const rsaKeyPair() : RsaKeyPair! throws(CryptoException) {
        return CryptoArchiveSerialization::_rsaPair(_privateNative());
    }
    const ecKeyPair() : EcKeyPair! throws(CryptoException) {
        return CryptoArchiveSerialization::_ecPair(_privateNative());
    }
    const edKeyPair() : EdKeyPair! throws(CryptoException) {
        return CryptoArchiveSerialization::_edPair(_privateNative());
    }
    const keyType() : AsymmetricKeyType throws(CryptoException) {
        return CryptoArchiveSerialization::_sshKeyType(_native);
    }
    const encrypted() : bool { return __k_arc_ssh_result_info(_native, 2) != 0uL; }
    /** bcrypt rounds of the source file; zero when it was not encrypted. */
    const rounds() : unsigned long { return __k_arc_ssh_result_info(_native, 5); }
    const commentBytes() : unsigned byte[]! throws(CryptoException) {
        return CryptoArchiveSerialization::_sshComment(_native);
    }
    const comment() : String throws(CryptoException) {
        return CryptoArchiveSerialization::_sshCommentText(_native);
    }
}

/**
 * PKCS#12 key archives and OpenSSH key files.
 *
 * PKCS#12: key-only archives holding private keys with friendlyName and localKeyId.
 * Export always protects keys (PBES2) and adds an HMAC-SHA256 MAC; the encryption
 * credential (EncryptionInputKind::Password) and the MAC credential
 * (EncryptionInputKind::IntegrityPassword) are independent, each direct or by callback,
 * and neither is derived from the other. An empty credential is valid and distinct from
 * an absent one. Load runs a secret-free preflight (limits, shape, KDF costs), resolves
 * only the credentials the archive needs, verifies the MAC first, and publishes the
 * archive only if all of it was accepted. Certificates and unknown bags are rejected,
 * never discarded.
 *
 * OpenSSH: authorized_keys public lines, RFC 4253 public blobs and openssh-key-v1 private
 * files (cleartext or bcrypt + aes256-ctr) for RSA, NIST P-256/384/521 and Ed25519; one
 * key per file. The passphrase is required (non-empty) only for protected files and for
 * encrypted export; salt (default: random, 16 bytes) and rounds (default 16) are optional.
 * Cleartext export is a separate explicit method.
 */
public final class CryptoArchiveSerialization {
    friend OpenSshPublicKeyData;
    friend OpenSshPrivateKeyData;
private:
    static _secret(kind: EncryptionInputKind, forExport: bool, format: CryptoFormat,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : ArcSecret! throws(CryptoException) {
        value: SecretBytes! = AsymmetricKeySerialization::_resolve(kind, forExport, format, inputs, callback);
        try {
            if (value == null) return new ArcSecret();
            return new ArcSecret(value);
        } finally {
            delete value;
        }
    }

    static _noInputs() : EncryptionInputs! { return new EncryptionInputs(); }

    // Key wrapping hooks for the result classes (they are not friends of the core).
    static _publicOf(native: NativeAsymmetricKey*) : PublicKey! {
        return AsymmetricKeySerialization::_wrapPublic(native);
    }
    static _privateOf(native: NativeAsymmetricKey*) : PrivateKey! {
        return AsymmetricKeySerialization::_wrapPrivate(native);
    }
    // Consumes native on mismatch.
    static _requireKind(native: NativeAsymmetricKey*, kind: int) throws(CryptoException) {
        if (__k_ser_kind(native) != kind) {
            __k_asym_free(native);
            throw CryptoKeyMismatchException();
        }
    }
    static _rsaPair(native: NativeAsymmetricKey*) : RsaKeyPair! throws(CryptoException) {
        _requireKind(native, 1);
        return AsymmetricKeySerialization::_rsaKeyPair(native);
    }
    static _ecPair(native: NativeAsymmetricKey*) : EcKeyPair! throws(CryptoException) {
        _requireKind(native, 2);
        return AsymmetricKeySerialization::_ecKeyPair(native);
    }
    static _edPair(native: NativeAsymmetricKey*) : EdKeyPair! throws(CryptoException) {
        _requireKind(native, 5);
        return AsymmetricKeySerialization::_edKeyPair(native);
    }

    static _sshKeyTypeOf(code: unsigned long) : AsymmetricKeyType {
        if (code == 1uL) return AsymmetricKeyType::Rsa;
        if (code == 2uL) return AsymmetricKeyType::Ec;
        return AsymmetricKeyType::Ed25519;
    }
    static _sshKeyType(r: NativeSshResult*) : AsymmetricKeyType {
        return _sshKeyTypeOf(__k_arc_ssh_result_info(r, 0));
    }
    static _sshComment(r: NativeSshResult*) : unsigned byte[]! throws(CryptoException) {
        buffer: NativeSerBuffer* = __k_arc_ssh_result_comment(r);
        if (buffer == null) throw CryptoOperationException();
        return serTake(buffer);
    }
    static _sshCommentText(r: NativeSshResult*) : String throws(CryptoException) {
        raw: unsigned byte[]! = _sshComment(r);
        try {
            if (__k_arc_utf8_valid(pwkdfData(raw), (unsigned long) raw.size) == 0)
                throw CryptoMalformedInputException();
            terminated: unsigned byte[]! = new unsigned byte[raw.size + 1u];
            try {
                i: unsigned int = 0u;
                while (i < raw.size) {
                    terminated[i] = raw[i];
                    ++i;
                }
                terminated[raw.size] = 0;
                return String(terminated);
            } finally {
                delete terminated;
            }
        } finally {
            delete raw;
        }
    }

    static _sshResult(native: NativeSshResult*, status: int) : NativeSshResult* throws(CryptoException) {
        if (status != 0 || native == null) {
            if (status == 0) status = -2;
            serCheck(status);
        }
        return native;
    }

    static _sshPublicExport(key: NativeAsymmetricKey*, text: bool, comment: const String&,
            options: OpenSshOptions) : unsigned byte[]! throws(CryptoException) {
        commentBytes: unsigned byte[]! = arcUtf8(comment);
        limits: unsigned long[]! = options.toArray();
        try {
            status: int = 0;
            buffer: NativeSerBuffer* = __k_arc_ssh_export_public(key, arcFlag(text),
                pwkdfData(commentBytes), (unsigned long) commentBytes.size, &limits[0u], &status);
            if (status != 0 || buffer == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            return serTake(buffer);
        } finally {
            delete commentBytes;
            delete limits;
        }
    }

    static _sshPrivateExport(key: NativeAsymmetricKey*, comment: const String&, encrypted: bool,
            options: OpenSshOptions, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        commentBytes: unsigned byte[]! = arcUtf8(comment);
        limits: unsigned long[]! = options.toArray();
        password: ArcSecret! = null;
        salt: ArcSecret! = null;
        try {
            saltSize: unsigned long = options.saltSize();
            if (inputs.has(EncryptionInputKind::Salt)) {
                direct: SecretBytes! = inputs.copy(EncryptionInputKind::Salt);
                saltSize = (unsigned long) direct.size();
                delete direct;
            }
            // Family, curve, rounds and salt bounds are checked before any secret is resolved.
            serCheck(__k_arc_ssh_check_export(key, arcFlag(encrypted), options.rounds(), saltSize,
                &limits[0u]));
            if (encrypted) {
                password = _secret(EncryptionInputKind::Password, true, CryptoFormat::OpensshPrivate,
                    inputs, callback);
                if (!password.present()) throw CryptoMissingInputException();
                if (password.length() == 0uL) throw CryptoInvalidInputException();
                salt = _secret(EncryptionInputKind::Salt, true, CryptoFormat::OpensshPrivate,
                    inputs, callback);
                if (salt.present()) {
                    saltSize = salt.length();
                    serCheck(__k_arc_ssh_check_export(key, 1, options.rounds(), saltSize, &limits[0u]));
                }
            } else {
                password = new ArcSecret();
                salt = new ArcSecret();
            }
            saltPtr: const unsigned byte* = null;
            if (salt.present()) saltPtr = salt.data();
            status: int = 0;
            buffer: NativeSerBuffer* = __k_arc_ssh_export_private(key, pwkdfData(commentBytes),
                (unsigned long) commentBytes.size, arcFlag(encrypted), password.data(),
                password.length(), saltPtr, saltSize, options.rounds(), &limits[0u], &status);
            if (status != 0 || buffer == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            return serTake(buffer);
        } finally {
            delete password;
            delete salt;
            delete commentBytes;
            delete limits;
        }
    }
public:
    // ---- PKCS#12 ----

    /** Secret-free preflight: limits, shape, algorithms and KDF costs. */
    static inspectPkcs12(data: const unsigned byte[], policy: CryptoArchivePolicy)
            : Pkcs12Info throws(CryptoException) {
        limits: unsigned long[]! = policy.toArray();
        info: unsigned long[]! = new unsigned long[12u];
        try {
            serCheck(__k_arc_p12_inspect(pwkdfData(data), (unsigned long) data.size, &limits[0u], &info[0u]));
            return Pkcs12Info(info[5u] + info[6u], info[2u] != 0uL, info[1u], info[8u], info[9u],
                info[7u] != 0uL);
        } finally {
            delete limits;
            delete info;
        }
    }

    /**
     * Loads a key-only PKCS#12 archive. The MAC credential (IntegrityPassword) is always
     * needed; the encryption credential (Password) only when the archive protects keys.
     */
    static loadPkcs12(data: const unsigned byte[], policy: CryptoArchivePolicy,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : CryptoKeyArchive! throws(CryptoException) {
        limits: unsigned long[]! = policy.toArray();
        info: unsigned long[]! = new unsigned long[12u];
        mac: ArcSecret! = null;
        enc: ArcSecret! = null;
        try {
            serCheck(__k_arc_p12_inspect(pwkdfData(data), (unsigned long) data.size, &limits[0u], &info[0u]));
            mac = _secret(EncryptionInputKind::IntegrityPassword, false, CryptoFormat::Pkcs12, inputs, callback);
            if (!mac.present()) throw CryptoMissingInputException();
            if (info[2u] != 0uL) {
                enc = _secret(EncryptionInputKind::Password, false, CryptoFormat::Pkcs12, inputs, callback);
                if (!enc.present()) throw CryptoMissingInputException();
            } else {
                enc = new ArcSecret();
            }
            status: int = 0;
            native: NativeKeyArchive* = __k_arc_p12_load(pwkdfData(data), (unsigned long) data.size,
                enc.data(), enc.length(), arcFlag(enc.present()), mac.data(), mac.length(),
                arcFlag(mac.present()), &limits[0u], &status);
            if (status != 0 || native == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            result: CryptoKeyArchive! = new CryptoKeyArchive(native);
            // An archive without any key is not a usable key archive.
            if (result.size() == 0u) throw CryptoMalformedInputException();
            return result;
        } finally {
            delete mac;
            delete enc;
            delete info;
            delete limits;
        }
    }
    /** No inputs and no callback: an encrypted or MAC-protected archive fails with CryptoMissingInputException. */
    static loadPkcs12(data: const unsigned byte[], policy: CryptoArchivePolicy)
            : CryptoKeyArchive! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadPkcs12(data, policy, inputs);
        } finally {
            delete inputs;
        }
    }
    static loadPkcs12(data: const unsigned byte[], policy: CryptoArchivePolicy,
            inputs: const EncryptionInputs&) : CryptoKeyArchive! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadPkcs12(data, policy, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadPkcs12(data: const unsigned byte[], policy: CryptoArchivePolicy,
            callback: EncryptionInputCallback&) : CryptoKeyArchive! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadPkcs12(data, policy, inputs, callback);
        } finally {
            delete inputs;
        }
    }

    /** Exports the archive; both credentials (Password and IntegrityPassword) are required. */
    static exportPkcs12(archive: const CryptoKeyArchive&, options: Pkcs12ExportOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        limits: unsigned long[]! = options.policy().toArray();
        enc: ArcSecret! = null;
        mac: ArcSecret! = null;
        try {
            // Shape and cost are checked before any secret is resolved.
            serCheck(__k_arc_p12_check_export(archive._native, options.encryptionIterations(),
                options.macIterations(), &limits[0u]));
            enc = _secret(EncryptionInputKind::Password, true, CryptoFormat::Pkcs12, inputs, callback);
            if (!enc.present()) throw CryptoMissingInputException();
            mac = _secret(EncryptionInputKind::IntegrityPassword, true, CryptoFormat::Pkcs12, inputs, callback);
            if (!mac.present()) throw CryptoMissingInputException();
            status: int = 0;
            buffer: NativeSerBuffer* = __k_arc_p12_export(archive._native, options.encryptionIterations(),
                options.macIterations(), enc.data(), enc.length(), arcFlag(enc.present()),
                mac.data(), mac.length(), arcFlag(mac.present()), &limits[0u], &status);
            if (status != 0 || buffer == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            return serTake(buffer);
        } finally {
            delete enc;
            delete mac;
            delete limits;
        }
    }
    /** No inputs and no callback: fails with CryptoMissingInputException after preflight validation. */
    static exportPkcs12(archive: const CryptoKeyArchive&, options: Pkcs12ExportOptions)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return exportPkcs12(archive, options, inputs);
        } finally {
            delete inputs;
        }
    }
    static exportPkcs12(archive: const CryptoKeyArchive&, options: Pkcs12ExportOptions,
            inputs: const EncryptionInputs&) : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportPkcs12(archive, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static exportPkcs12(archive: const CryptoKeyArchive&, options: Pkcs12ExportOptions,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return exportPkcs12(archive, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }

    // ---- OpenSSH public keys ----

    /** An authorized_keys line: "<type> <base64> [comment]" (key options are not supported). */
    static loadOpenSshPublicText(data: const unsigned byte[], options: OpenSshOptions)
            : OpenSshPublicKeyData! throws(CryptoException) {
        limits: unsigned long[]! = options.toArray();
        try {
            status: int = 0;
            native: NativeSshResult* = __k_arc_ssh_parse_public(pwkdfData(data),
                (unsigned long) data.size, 1, &limits[0u], &status);
            return new OpenSshPublicKeyData(_sshResult(native, status));
        } finally {
            delete limits;
        }
    }

    /** An RFC 4253 public key blob. */
    static loadOpenSshPublicBlob(data: const unsigned byte[], options: OpenSshOptions)
            : OpenSshPublicKeyData! throws(CryptoException) {
        limits: unsigned long[]! = options.toArray();
        try {
            status: int = 0;
            native: NativeSshResult* = __k_arc_ssh_parse_public(pwkdfData(data),
                (unsigned long) data.size, 0, &limits[0u], &status);
            return new OpenSshPublicKeyData(_sshResult(native, status));
        } finally {
            delete limits;
        }
    }

    /** authorized_keys line without a trailing newline; an empty comment is omitted. */
    static exportOpenSshPublicText(key: const OwnedPublicKey&, comment: const String&,
            options: OpenSshOptions) : unsigned byte[]! throws(CryptoException) {
        return _sshPublicExport(AsymmetricKeySerialization::_nativePublic(key), true, comment, options);
    }
    static exportOpenSshPublicBlob(key: const OwnedPublicKey&, options: OpenSshOptions)
            : unsigned byte[]! throws(CryptoException) {
        return _sshPublicExport(AsymmetricKeySerialization::_nativePublic(key), false, String(""), options);
    }
    /** Public line/blob of a private key, without extracting a public owner. */
    static exportOpenSshPublicTextOf(key: const OwnedPrivateKey&, comment: const String&,
            options: OpenSshOptions) : unsigned byte[]! throws(CryptoException) {
        return _sshPublicExport(AsymmetricKeySerialization::_nativePrivate(key), true, comment, options);
    }
    static exportOpenSshPublicBlobOf(key: const OwnedPrivateKey&, options: OpenSshOptions)
            : unsigned byte[]! throws(CryptoException) {
        return _sshPublicExport(AsymmetricKeySerialization::_nativePrivate(key), false, String(""), options);
    }

    // ---- OpenSSH private keys ----

    /** Cost and key metadata of an openssh-key-v1 file, without any password. */
    static inspectOpenSshPrivate(data: const unsigned byte[], options: OpenSshOptions)
            : OpenSshKeyInfo throws(CryptoException) {
        limits: unsigned long[]! = options.toArray();
        info: unsigned long[]! = new unsigned long[8u];
        try {
            serCheck(__k_arc_ssh_inspect(pwkdfData(data), (unsigned long) data.size, &limits[0u], &info[0u]));
            return OpenSshKeyInfo(_sshKeyTypeOf(info[0u]), (unsigned int) info[1u], info[2u] != 0uL,
                info[5u], info[6u]);
        } finally {
            delete limits;
            delete info;
        }
    }

    /**
     * Loads an openssh-key-v1 file. The passphrase (Password input) is resolved only when
     * the file is protected; a wrong passphrase and a corrupt payload are one authentication
     * failure.
     */
    static loadOpenSshPrivate(data: const unsigned byte[], options: OpenSshOptions,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : OpenSshPrivateKeyData! throws(CryptoException) {
        limits: unsigned long[]! = options.toArray();
        info: unsigned long[]! = new unsigned long[8u];
        password: ArcSecret! = null;
        try {
            serCheck(__k_arc_ssh_inspect(pwkdfData(data), (unsigned long) data.size, &limits[0u], &info[0u]));
            if (info[2u] != 0uL) {
                password = _secret(EncryptionInputKind::Password, false, CryptoFormat::OpensshPrivate,
                    inputs, callback);
                if (!password.present()) throw CryptoMissingInputException();
                if (password.length() == 0uL) throw CryptoInvalidInputException();
            } else {
                password = new ArcSecret();
            }
            status: int = 0;
            native: NativeSshResult* = __k_arc_ssh_decode_private(pwkdfData(data),
                (unsigned long) data.size, password.data(), password.length(),
                arcFlag(password.present()), &limits[0u], &status);
            return new OpenSshPrivateKeyData(_sshResult(native, status));
        } finally {
            delete password;
            delete info;
            delete limits;
        }
    }
    /** No inputs and no callback: an encrypted file fails with CryptoMissingInputException; cleartext loads. */
    static loadOpenSshPrivate(data: const unsigned byte[], options: OpenSshOptions)
            : OpenSshPrivateKeyData! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadOpenSshPrivate(data, options, inputs);
        } finally {
            delete inputs;
        }
    }
    static loadOpenSshPrivate(data: const unsigned byte[], options: OpenSshOptions,
            inputs: const EncryptionInputs&) : OpenSshPrivateKeyData! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadOpenSshPrivate(data, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadOpenSshPrivate(data: const unsigned byte[], options: OpenSshOptions,
            callback: EncryptionInputCallback&) : OpenSshPrivateKeyData! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return loadOpenSshPrivate(data, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }

    /** Explicit cleartext openssh-key-v1 export (cipher and kdf "none"). */
    static exportOpenSshPrivateUnencrypted(key: const OwnedPrivateKey&, comment: const String&,
            options: OpenSshOptions) : SecretBytes! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        plain: unsigned byte[]! = null;
        try {
            plain = _sshPrivateExport(AsymmetricKeySerialization::_nativePrivate(key), comment, false,
                options, inputs, callback);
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
     * Protected openssh-key-v1 export (bcrypt + aes256-ctr). The passphrase is required
     * (direct or callback, non-empty); salt is optional (direct or callback, otherwise
     * random of the configured size); rounds come from the options.
     */
    static exportOpenSshPrivateEncrypted(key: const OwnedPrivateKey&, comment: const String&,
            options: OpenSshOptions, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        return _sshPrivateExport(AsymmetricKeySerialization::_nativePrivate(key), comment, true,
            options, inputs, callback);
    }
    static exportOpenSshPrivateEncrypted(key: const OwnedPrivateKey&, comment: const String&,
            options: OpenSshOptions, inputs: const EncryptionInputs&)
            : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportOpenSshPrivateEncrypted(key, comment, options, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static exportOpenSshPrivateEncrypted(key: const OwnedPrivateKey&, comment: const String&,
            options: OpenSshOptions, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return exportOpenSshPrivateEncrypted(key, comment, options, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** No inputs and no callback: fails with CryptoMissingInputException after preflight validation. */
    static exportOpenSshPrivateEncrypted(key: const OwnedPrivateKey&, comment: const String&,
            options: OpenSshOptions) : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = _noInputs();
        try {
            return exportOpenSshPrivateEncrypted(key, comment, options, inputs);
        } finally {
            delete inputs;
        }
    }
}
