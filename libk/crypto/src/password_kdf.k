/*
 * K Language standard library -- password-based key derivation
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

private struct NativePasswordKdf {}

@ffi::Extern("C") private __k_pwkdf_new(kind: int, digest: const unsigned byte*,
    a: unsigned long, b: unsigned long, c: unsigned long, compatibility: int,
    maxPassword: unsigned long, maxSalt: unsigned long, maxOutput: unsigned long,
    maxMemory: unsigned long, maxThreads: unsigned long, maxCpu: unsigned long,
    status: int*) : NativePasswordKdf*;
@ffi::Extern("C") private __k_pwkdf_free(h: NativePasswordKdf*);
@ffi::Extern("C") private __k_pwkdf_check(h: const NativePasswordKdf*, password: unsigned long,
    salt: unsigned long, output: unsigned long) : int;
@ffi::Extern("C") private __k_pwkdf_derive(h: const NativePasswordKdf*,
    password: const unsigned byte*, passwordLength: unsigned long, salt: const unsigned byte*,
    saltLength: unsigned long, out: unsigned byte*, outLength: unsigned long) : int;
@ffi::Extern("C") private __k_pwkdf_clear(data: unsigned byte*, length: unsigned long);

private pwkdfData(data: const unsigned byte[]) : const unsigned byte* {
    if (data.size == 0u) return null;
    return &data[0u];
}

private pwkdfClear(data: unsigned byte[]) {
    if (data.size != 0u) __k_pwkdf_clear(&data[0u], (unsigned long) data.size);
}

private pwkdfCheck(status: int) throws(CryptoException) {
    if (status == 0) return;
    if (status == -1) throw CryptoInvalidInputException();
    throw CryptoOperationException();
}

/** Password KDF algorithm identity. */
public enum PasswordKdfAlgorithm {
    Argon2id;
    Scrypt;
    Pbkdf2;
}

/**
 * Immutable Argon2id (RFC 9106, version 0x13) cost parameters. Construction
 * does not validate them: the PasswordKdf factory does. It rejects, rather than
 * rewrites, a memory cost below 8 * lanes; a memory cost that is not a multiple
 * of 4 * lanes is allowed and passed to the algorithm as requested. Lanes are an
 * algorithm parameter and are computed sequentially; they never request worker
 * threads.
 */
public final struct Argon2idOptions {
private:
    _memoryKiB: unsigned int;
    _iterations: unsigned int;
    _lanes: unsigned int;
public:
    Argon2idOptions(memoryKiB: unsigned int, iterations: unsigned int, lanes: unsigned int)
        : _memoryKiB(memoryKiB), _iterations(iterations), _lanes(lanes) {}

    /** Version 1 profile: 65536 KiB, 3 iterations, 1 lane. */
    static profileV1() : Argon2idOptions { return Argon2idOptions(65536u, 3u, 1u); }

    const memoryKiB() : unsigned int { return _memoryKiB; }
    const iterations() : unsigned int { return _iterations; }
    const lanes() : unsigned int { return _lanes; }
}

/**
 * Immutable scrypt (RFC 7914) cost parameters. N must be a power of two
 * greater than one and below 2^(16 * r); r * p must be below 2^30.
 * The OpenSSL backend additionally requires 128 * r * p <= 2^31 - 1, a bound
 * stricter than RFC 7914's r * p < 2^30; the factory rejects violations as
 * invalid input. Construction does not validate them: the PasswordKdf factory does.
 */
public final struct ScryptOptions {
private:
    _n: unsigned long;
    _r: unsigned int;
    _p: unsigned int;
public:
    ScryptOptions(n: unsigned long, r: unsigned int, p: unsigned int)
        : _n(n), _r(r), _p(p) {}

    /** Version 1 profile: N = 131072, r = 8, p = 1. */
    static profileV1() : ScryptOptions { return ScryptOptions(131072uL, 8u, 1u); }

    const n() : unsigned long { return _n; }
    const r() : unsigned int { return _r; }
    const p() : unsigned int { return _p; }
}

/**
 * PBKDF2 validation mode. Standard enforces OpenSSL's compliance lower bounds
 * (at least 1000 iterations, 16-byte salt, 14-byte output) and the SHA-256 and
 * SHA-512 digests. Compatibility explicitly disables those bounds and also
 * allows SHA-1, for interoperability with legacy data only.
 */
public enum Pbkdf2Validation {
    Standard;
    Compatibility;
}

/**
 * Immutable PBKDF2-HMAC cost and validation parameters. Construction does not
 * validate them: the PasswordKdf factory does.
 */
public final struct Pbkdf2Options {
private:
    _iterations: unsigned int;
    _validation: Pbkdf2Validation;
public:
    Pbkdf2Options(iterations: unsigned int, validation: Pbkdf2Validation)
        : _iterations(iterations), _validation(validation) {}
    Pbkdf2Options(iterations: unsigned int)
        : _iterations(iterations), _validation(Pbkdf2Validation::Standard) {}

    /** Version 1 profile: 600000 iterations, Standard validation (use with SHA-256). */
    static profileV1() : Pbkdf2Options {
        return Pbkdf2Options(600000u, Pbkdf2Validation::Standard);
    }

    const iterations() : unsigned int { return _iterations; }
    const validation() : Pbkdf2Validation { return _validation; }
}

/**
 * Immutable resource ceilings checked before any expensive allocation or
 * derivation. Sizes are in bytes. Memory accounts the algorithm working
 * memory plus password, salt and output copies. The CPU ceiling is an
 * explicit abstract cost: iterations * memoryKiB for Argon2id, N * r * p for
 * scrypt and iterations * output blocks for PBKDF2; it defaults to 20000000
 * units, which covers every version 1 profile (including PBKDF2-SHA256 with a
 * 1024-byte output, 19200000 units). Threads must be at least one; derivation
 * always runs on the calling thread, which satisfies any such ceiling.
 */
public final struct PasswordKdfLimits {
private:
    _maxPasswordSize: unsigned long;
    _maxSaltSize: unsigned long;
    _maxOutputSize: unsigned long;
    _maxMemory: unsigned long;
    _maxThreads: unsigned long;
    _maxCpuCost: unsigned long;
public:
    PasswordKdfLimits(maxPasswordSize: unsigned long, maxSaltSize: unsigned long,
                      maxOutputSize: unsigned long, maxMemory: unsigned long,
                      maxThreads: unsigned long, maxCpuCost: unsigned long)
        : _maxPasswordSize(maxPasswordSize), _maxSaltSize(maxSaltSize),
          _maxOutputSize(maxOutputSize), _maxMemory(maxMemory),
          _maxThreads(maxThreads), _maxCpuCost(maxCpuCost) {}

    /** Password 1 MiB, salt 1 KiB, output 1 KiB, memory 256 MiB, one thread, 20000000 CPU units. */
    static defaults() : PasswordKdfLimits {
        return PasswordKdfLimits(1048576uL, 1024uL, 1024uL, 268435456uL, 1uL,
                                 20000000uL);
    }

    const withMaxPasswordSize(value: unsigned long) : PasswordKdfLimits {
        return PasswordKdfLimits(value, _maxSaltSize, _maxOutputSize, _maxMemory,
                                 _maxThreads, _maxCpuCost);
    }
    const withMaxSaltSize(value: unsigned long) : PasswordKdfLimits {
        return PasswordKdfLimits(_maxPasswordSize, value, _maxOutputSize, _maxMemory,
                                 _maxThreads, _maxCpuCost);
    }
    const withMaxOutputSize(value: unsigned long) : PasswordKdfLimits {
        return PasswordKdfLimits(_maxPasswordSize, _maxSaltSize, value, _maxMemory,
                                 _maxThreads, _maxCpuCost);
    }
    const withMaxMemory(value: unsigned long) : PasswordKdfLimits {
        return PasswordKdfLimits(_maxPasswordSize, _maxSaltSize, _maxOutputSize, value,
                                 _maxThreads, _maxCpuCost);
    }
    const withMaxThreads(value: unsigned long) : PasswordKdfLimits {
        return PasswordKdfLimits(_maxPasswordSize, _maxSaltSize, _maxOutputSize, _maxMemory,
                                 value, _maxCpuCost);
    }
    const withMaxCpuCost(value: unsigned long) : PasswordKdfLimits {
        return PasswordKdfLimits(_maxPasswordSize, _maxSaltSize, _maxOutputSize, _maxMemory,
                                 _maxThreads, value);
    }

    const maxPasswordSize() : unsigned long { return _maxPasswordSize; }
    const maxSaltSize() : unsigned long { return _maxSaltSize; }
    const maxOutputSize() : unsigned long { return _maxOutputSize; }
    const maxMemory() : unsigned long { return _maxMemory; }
    const maxThreads() : unsigned long { return _maxThreads; }
    const maxCpuCost() : unsigned long { return _maxCpuCost; }
}

/**
 * An immutable password KDF descriptor (Argon2id, scrypt or PBKDF2-HMAC)
 * holding a private copy of its parameters and limits. Every derivation uses
 * its own OpenSSL EVP_KDF context; no global OpenSSL state is changed, and a
 * descriptor can be shared between threads. Passwords are not normalized,
 * retained or truncated: empty values and embedded NUL bytes are used as given
 * where the algorithm allows them. The output size must be at least one byte
 * (4 for Argon2id, whose salt must be at least 8 bytes).
 * Factories return null only when the algorithm or digest is unavailable (for
 * example Argon2id before OpenSSL 3.2), throw CryptoInvalidInputException for
 * invalid parameters or limits, and CryptoOperationException for operational
 * failures, including any call inside an active OpenSSL ASYNC job.
 * The OpenSSL library context current at creation must outlive the descriptor.
 */
public final class PasswordKdf : CryptoObject {
private:
    _native: NativePasswordKdf*;
    _kind: int;
    _digest: String;
    _a: unsigned long;
    _b: unsigned long;
    _c: unsigned long;
    _compatibility: bool;
    _limits: PasswordKdfLimits;

    PasswordKdf(native: NativePasswordKdf*, kind: int, digest: const String&,
                a: unsigned long, b: unsigned long, c: unsigned long, compatibility: int,
                limits: const PasswordKdfLimits&)
        : _native(native), _kind(kind), _digest(digest), _a(a), _b(b), _c(c),
          _compatibility(compatibility != 0), _limits(limits) {}
    PasswordKdf(other: const PasswordKdf&) -> delete;
    operator =(other: const PasswordKdf&) -> delete;

    static _create(kind: int, digest: const String&, a: unsigned long, b: unsigned long,
                   c: unsigned long, compatibility: int, limits: const PasswordKdfLimits&)
            : PasswordKdf! throws(CryptoException) {
        encoded: unsigned byte[]! = digest.toUtf8();
        native: NativePasswordKdf* = null;
        status: int = 0;
        valid: bool = true;
        try {
            i: unsigned int = 0u;
            while (i + 1u < encoded.size) {
                if (encoded[i] == 0) {
                    valid = false;
                    break;
                }
                ++i;
            }
            if (valid) {
                native = __k_pwkdf_new(kind, &encoded[0u], a, b, c, compatibility,
                    limits.maxPasswordSize(), limits.maxSaltSize(), limits.maxOutputSize(),
                    limits.maxMemory(), limits.maxThreads(), limits.maxCpuCost(), &status);
            }
        } finally {
            delete encoded;
        }
        if (!valid) throw CryptoInvalidInputException();
        if (status == 1) return null;
        pwkdfCheck(status);
        if (native == null) throw CryptoOperationException();
        transferred: bool = false;
        try {
            result: PasswordKdf! = new PasswordKdf(native, kind, digest, a, b, c, compatibility, limits);
            transferred = true;
            return result;
        } finally {
            if (!transferred) __k_pwkdf_free(native);
        }
    }
public:
    ~PasswordKdf() {
        __k_pwkdf_free(_native);
        _native = null;
    }

    /** Returns null when Argon2id is unavailable in the linked OpenSSL. */
    static Argon2id(options: const Argon2idOptions&, limits: const PasswordKdfLimits&)
            : PasswordKdf! throws(CryptoException) {
        return _create(1, String(""), (unsigned long) options.memoryKiB(),
                       (unsigned long) options.iterations(), (unsigned long) options.lanes(),
                       0, limits);
    }
    static Argon2id(options: const Argon2idOptions&) : PasswordKdf! throws(CryptoException) {
        return Argon2id(options, PasswordKdfLimits::defaults());
    }

    /** Returns null when scrypt is unavailable. */
    static Scrypt(options: const ScryptOptions&, limits: const PasswordKdfLimits&)
            : PasswordKdf! throws(CryptoException) {
        return _create(2, String(""), options.n(), (unsigned long) options.r(),
                       (unsigned long) options.p(), 0, limits);
    }
    static Scrypt(options: const ScryptOptions&) : PasswordKdf! throws(CryptoException) {
        return Scrypt(options, PasswordKdfLimits::defaults());
    }

    /**
     * Returns null when PBKDF2 or the digest is unavailable. The digest must be
     * SHA-256 or SHA-512, or SHA-1 with Compatibility validation; any other
     * digest, including MD5, is invalid input.
     */
    static Pbkdf2(digest: const MessageDigestAlgorithm&, options: const Pbkdf2Options&,
                  limits: const PasswordKdfLimits&) : PasswordKdf! throws(CryptoException) {
        compatibility: int = 0;
        if (options.validation() == Pbkdf2Validation::Compatibility) compatibility = 1;
        return _create(3, digest, (unsigned long) options.iterations(), 0uL, 0uL,
                       compatibility, limits);
    }
    static Pbkdf2(digest: const MessageDigestAlgorithm&, options: const Pbkdf2Options&)
            : PasswordKdf! throws(CryptoException) {
        return Pbkdf2(digest, options, PasswordKdfLimits::defaults());
    }

    /** The algorithm of this descriptor. */
    const algorithm() : PasswordKdfAlgorithm {
        if (_kind == 1) return PasswordKdfAlgorithm::Argon2id;
        if (_kind == 2) return PasswordKdfAlgorithm::Scrypt;
        return PasswordKdfAlgorithm::Pbkdf2;
    }

    /** The PBKDF2 digest name; throws CryptoInvalidInputException for other algorithms. */
    const digestAlgorithm() : MessageDigestAlgorithm throws(CryptoException) {
        if (_kind != 3) throw CryptoInvalidInputException();
        return String(_digest);
    }

    /** The algorithm version: 0x13 for Argon2id, 0 for algorithms without one. */
    const version() : unsigned int {
        if (_kind == 1) return 19u;
        return 0u;
    }

    /** Throws CryptoInvalidInputException when the algorithm is not Argon2id. */
    const argon2idOptions() : Argon2idOptions throws(CryptoException) {
        if (_kind != 1) throw CryptoInvalidInputException();
        return Argon2idOptions((unsigned int) _a, (unsigned int) _b, (unsigned int) _c);
    }

    /** Throws CryptoInvalidInputException when the algorithm is not scrypt. */
    const scryptOptions() : ScryptOptions throws(CryptoException) {
        if (_kind != 2) throw CryptoInvalidInputException();
        return ScryptOptions(_a, (unsigned int) _b, (unsigned int) _c);
    }

    /** Throws CryptoInvalidInputException when the algorithm is not PBKDF2. */
    const pbkdf2Options() : Pbkdf2Options throws(CryptoException) {
        if (_kind != 3) throw CryptoInvalidInputException();
        if (_compatibility) return Pbkdf2Options((unsigned int) _a, Pbkdf2Validation::Compatibility);
        return Pbkdf2Options((unsigned int) _a, Pbkdf2Validation::Standard);
    }

    /** A copy of the limits this descriptor enforces. */
    const limits() : PasswordKdfLimits { return _limits; }

    /** Derives raw key bytes; the caller owns and should wipe the returned array. */
    const derive(password: const unsigned byte[], salt: const unsigned byte[],
                 outputSize: unsigned int) : unsigned byte[]! throws(CryptoException) {
        pwkdfCheck(__k_pwkdf_check(_native, (unsigned long) password.size,
                                   (unsigned long) salt.size, (unsigned long) outputSize));
        result: unsigned byte[]! = new unsigned byte[outputSize];
        success: bool = false;
        try {
            pwkdfCheck(__k_pwkdf_derive(_native, pwkdfData(password),
                (unsigned long) password.size, pwkdfData(salt), (unsigned long) salt.size,
                &result[0u], (unsigned long) outputSize));
            success = true;
            return result;
        } finally {
            if (!success) {
                pwkdfClear(result);
                delete result;
            }
        }
    }

    /** Derives exactly cipher.keySize() bytes and imports them; temporary bytes are wiped. */
    const deriveSymmetricKey(password: const unsigned byte[], salt: const unsigned byte[],
                             cipher: const SymmetricCipher&) : SymmetricKey! throws(CryptoException) {
        bytes: unsigned byte[]! = derive(password, salt, cipher.keySize());
        try { return cipher.importKey(bytes); }
        finally { pwkdfClear(bytes); delete bytes; }
    }
}
