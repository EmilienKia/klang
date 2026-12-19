/*
 * K Language standard library -- traditional PEM key encryption (compatibility only)
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

@ffi::Extern("C") private __k_ser_legacy_inspect(data: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, info: unsigned long*) : int;
@ffi::Extern("C") private __k_ser_legacy_load_private(data: const unsigned byte*,
    length: unsigned long, kind: int, password: const unsigned byte*, passwordLength: unsigned long,
    hasPassword: int, limits: const unsigned long*, status: int*) : NativeAsymmetricKey*;
@ffi::Extern("C") private __k_ser_legacy_check_export(key: NativeAsymmetricKey*, cipher: int,
    limits: const unsigned long*) : int;
@ffi::Extern("C") private __k_ser_legacy_export_private(key: NativeAsymmetricKey*, cipher: int,
    password: const unsigned byte*, passwordLength: unsigned long, iv: const unsigned byte*,
    limits: const unsigned long*, status: int*) : NativeSerBuffer*;

/**
 * Explicit opt-in for the traditional OpenSSL PEM encryption of RSA ("RSA PRIVATE KEY",
 * PKCS#1) and EC ("EC PRIVATE KEY", SEC1) private keys: Proc-Type/DEK-Info headers,
 * MD5 EVP_BytesToKey key derivation with the first 8 IV bytes as salt, AES-128/192/256-CBC.
 * This scheme is weak (single MD5 round, no integrity check) and exists only to exchange keys
 * with legacy tools. AsymmetricKeySerialization never accepts or produces it.
 *
 * Inputs: Password (load and export) and Iv (export only; generated when neither direct
 * nor callback supplies it, and it must be 16 bytes). Resolution is direct first, then the
 * callback; an unencrypted record never invokes the callback; an empty password is valid.
 * A wrong password and a corrupt payload both throw CryptoAuthenticationException.
 */
public final class TraditionalPemSerialization {
private:
    static _load(data: const unsigned byte[], policy: CryptoLoadPolicy, family: int,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : NativeAsymmetricKey* throws(CryptoException) {
        limits: unsigned long[]! = policy.toArray();
        info: unsigned long[]! = new unsigned long[12u];
        password: SecretBytes! = null;
        try {
            serCheck(__k_ser_legacy_inspect(pwkdfData(data), (unsigned long) data.size,
                &limits[0u], &info[0u]));
            if (info[2u] != 0uL) {
                password = AsymmetricKeySerialization::_resolve(EncryptionInputKind::Password,
                    false, CryptoFormat::Auto, inputs, callback);
                if (password == null) throw CryptoMissingInputException();
            }
            pw: const unsigned byte* = null;
            pwLen: unsigned long = 0uL;
            hasPassword: int = 0;
            if (password != null) {
                hasPassword = 1;
                pwLen = (unsigned long) password.size();
                pw = pwkdfData(password._data);
            }
            status: int = 0;
            native: NativeAsymmetricKey* = __k_ser_legacy_load_private(pwkdfData(data),
                (unsigned long) data.size, 0, pw, pwLen, hasPassword, &limits[0u], &status);
            if (status != 0 || native == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            AsymmetricKeySerialization::_checkKind(native, family);
            return native;
        } finally {
            delete password;
            delete info;
            delete limits;
        }
    }
public:
    /** Classifies a PEM without credentials: encrypted(), isPrivate() (always for legacy). */
    static inspect(data: const unsigned byte[], policy: CryptoLoadPolicy)
            : KeyEncodingInfo throws(CryptoException) {
        limits: unsigned long[]! = policy.toArray();
        info: unsigned long[]! = new unsigned long[12u];
        try {
            serCheck(__k_ser_legacy_inspect(pwkdfData(data), (unsigned long) data.size,
                &limits[0u], &info[0u]));
            return KeyEncodingInfo(info[2u] != 0uL, info[10u] == 2uL, Pbes2Kdf::Pbkdf2, 0uL, 0uL);
        } finally {
            delete limits;
            delete info;
        }
    }

    static loadPrivate(data: const unsigned byte[], policy: CryptoLoadPolicy,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : PrivateKey! throws(CryptoException) {
        return AsymmetricKeySerialization::_wrapPrivate(_load(data, policy, 0, inputs, callback));
    }

    static loadRsaKeyPair(data: const unsigned byte[], policy: CryptoLoadPolicy,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : RsaKeyPair! throws(CryptoException) {
        return AsymmetricKeySerialization::_rsaKeyPair(_load(data, policy, 1, inputs, callback));
    }

    static loadEcKeyPair(data: const unsigned byte[], policy: CryptoLoadPolicy,
            inputs: const EncryptionInputs&, callback: EncryptionInputCallback&)
            : EcKeyPair! throws(CryptoException) {
        return AsymmetricKeySerialization::_ecKeyPair(_load(data, policy, 2, inputs, callback));
    }

    /** Encrypts an RSA (PKCS#1) or EC (SEC1) private key; other families are unsupported. */
    static exportPrivateEncrypted(key: const OwnedPrivateKey&, cipher: Pbes2Cipher,
            policy: CryptoLoadPolicy, inputs: const EncryptionInputs&,
            callback: EncryptionInputCallback&) : unsigned byte[]! throws(CryptoException) {
        native: NativeAsymmetricKey* = AsymmetricKeySerialization::_nativePrivate(key);
        limits: unsigned long[]! = policy.toArray();
        password: SecretBytes! = null;
        iv: SecretBytes! = null;
        try {
            // Option and key validation precede any secret resolution.
            serCheck(__k_ser_legacy_check_export(native, (int) serCipherId(cipher), &limits[0u]));
            password = AsymmetricKeySerialization::_resolve(EncryptionInputKind::Password,
                true, CryptoFormat::Auto, inputs, callback);
            if (password == null) throw CryptoMissingInputException();
            iv = AsymmetricKeySerialization::_resolve(EncryptionInputKind::Iv, true,
                CryptoFormat::Auto, inputs, callback);
            if (iv != null && iv.size() != 16u) throw CryptoInvalidInputException();
            ivPtr: const unsigned byte* = null;
            if (iv != null) ivPtr = pwkdfData(iv._data);
            status: int = 0;
            buffer: NativeSerBuffer* = __k_ser_legacy_export_private(native,
                (int) serCipherId(cipher), pwkdfData(password._data),
                (unsigned long) password.size(), ivPtr, &limits[0u], &status);
            if (status != 0 || buffer == null) {
                if (status == 0) status = -2;
                serCheck(status);
            }
            return serTake(buffer);
        } finally {
            delete password;
            delete iv;
            delete limits;
        }
    }

    static loadPrivate(data: const unsigned byte[], policy: CryptoLoadPolicy, inputs: const EncryptionInputs&)
            : PrivateKey! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadPrivate(data, policy, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadPrivate(data: const unsigned byte[], policy: CryptoLoadPolicy, callback: EncryptionInputCallback&)
            : PrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = AsymmetricKeySerialization::_noInputs();
        try {
            return loadPrivate(data, policy, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without direct inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadPrivate(data: const unsigned byte[], policy: CryptoLoadPolicy)
            : PrivateKey! throws(CryptoException) {
        inputs: EncryptionInputs! = AsymmetricKeySerialization::_noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadPrivate(data, policy, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static loadRsaKeyPair(data: const unsigned byte[], policy: CryptoLoadPolicy, inputs: const EncryptionInputs&)
            : RsaKeyPair! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadRsaKeyPair(data, policy, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadRsaKeyPair(data: const unsigned byte[], policy: CryptoLoadPolicy, callback: EncryptionInputCallback&)
            : RsaKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = AsymmetricKeySerialization::_noInputs();
        try {
            return loadRsaKeyPair(data, policy, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without direct inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadRsaKeyPair(data: const unsigned byte[], policy: CryptoLoadPolicy)
            : RsaKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = AsymmetricKeySerialization::_noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadRsaKeyPair(data, policy, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static loadEcKeyPair(data: const unsigned byte[], policy: CryptoLoadPolicy, inputs: const EncryptionInputs&)
            : EcKeyPair! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEcKeyPair(data, policy, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static loadEcKeyPair(data: const unsigned byte[], policy: CryptoLoadPolicy, callback: EncryptionInputCallback&)
            : EcKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = AsymmetricKeySerialization::_noInputs();
        try {
            return loadEcKeyPair(data, policy, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Without direct inputs or callback, an encrypted record throws CryptoMissingInputException. */
    static loadEcKeyPair(data: const unsigned byte[], policy: CryptoLoadPolicy)
            : EcKeyPair! throws(CryptoException) {
        inputs: EncryptionInputs! = AsymmetricKeySerialization::_noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return loadEcKeyPair(data, policy, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }

    static exportPrivateEncrypted(key: const OwnedPrivateKey&, cipher: Pbes2Cipher,
            policy: CryptoLoadPolicy, inputs: const EncryptionInputs&)
            : unsigned byte[]! throws(CryptoException) {
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportPrivateEncrypted(key, cipher, policy, inputs, callback);
        } finally {
            delete callback;
        }
    }
    static exportPrivateEncrypted(key: const OwnedPrivateKey&, cipher: Pbes2Cipher,
            policy: CryptoLoadPolicy, callback: EncryptionInputCallback&)
            : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = AsymmetricKeySerialization::_noInputs();
        try {
            return exportPrivateEncrypted(key, cipher, policy, inputs, callback);
        } finally {
            delete inputs;
        }
    }
    /** Neither inputs nor callback: the required password is missing, never a plaintext export. */
    static exportPrivateEncrypted(key: const OwnedPrivateKey&, cipher: Pbes2Cipher,
            policy: CryptoLoadPolicy) : unsigned byte[]! throws(CryptoException) {
        inputs: EncryptionInputs! = AsymmetricKeySerialization::_noInputs();
        callback: EncryptionInputCallback! = new NoEncryptionInputCallback();
        try {
            return exportPrivateEncrypted(key, cipher, policy, inputs, callback);
        } finally {
            delete inputs;
            delete callback;
        }
    }
}
