/*
 * K Language standard library -- OpenSSL-backed secure random source
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

@ffi::Extern("C") private __k_secure_random_fill(out: unsigned byte*, length: unsigned long,
    purpose: int) : int;

// Validates the range, then fills it. Returns 0, -1 (invalid input) or -3 (operation).
private secureRandomStatus(buffer: unsigned byte[], offset: unsigned int,
                           length: unsigned int, purpose: int) : int {
    wideOffset: unsigned long = (unsigned long) offset;
    wideLength: unsigned long = (unsigned long) length;
    if (wideOffset > buffer.size) return -1;
    if (wideLength > buffer.size - wideOffset) return -1;
    if (length == 0u) return 0;
    return __k_secure_random_fill(&buffer[offset], (unsigned long) length, purpose);
}

private secureRandomCheck(status: int) throws(k::random::RandomException) {
    if (status == 0) return;
    if (status == -1) throw k::random::RandomInvalidInputException();
    throw k::random::RandomOperationException();
}

private secureRandomCryptoCheck(status: int) throws(CryptoException) {
    if (status == 0) return;
    if (status == -1) throw CryptoInvalidInputException();
    throw CryptoOperationException();
}

/**
 * Cryptographically secure random bytes from the linked OpenSSL libcrypto,
 * drawn from the current default library context. There is no weak fallback,
 * no entropy cache and no clock, pid or rand() input: when the context or its
 * providers cannot produce bytes, the call fails and the whole requested range
 * is cleared.
 *
 * Interface methods (`fill`, `bytes`, ...) draw public random bytes
 * (RAND_bytes) and report failures as k::random::RandomException subclasses.
 * `fillPrivate` and `privateBytes` draw from the private DRBG
 * (RAND_priv_bytes), meant for key material. The `*Crypto` helpers do the same
 * work but report CryptoInvalidInputException / CryptoOperationException, like
 * the other k::crypto operations (and `SymmetricCipher::randomNonce`, which
 * shares the same backend).
 *
 * Empty ranges are no-ops that never reach OpenSSL. The caller's OpenSSL error
 * queue is preserved. Calls fail with an operation error inside an active
 * OpenSSL ASYNC job. The class is stateless and safe to share between threads.
 * Failure does not promise any rollback of the underlying generator state.
 */
public final class SecureRandom : public k::random::RandomSource {
public:
    SecureRandom() {}

    override fill(buffer: unsigned byte[], offset: unsigned int, length: unsigned int)
            : void throws(k::random::RandomException) {
        secureRandomCheck(secureRandomStatus(buffer, offset, length, 0));
    }

    /**
     * Return an unbiased value in the exclusive range [0, bound) using
     * rejection sampling. A zero bound throws RandomInvalidInputException.
     * The no-argument inherited nextUInt32() still returns the full width.
     */
    nextUInt32(bound: unsigned int) : unsigned int throws(k::random::RandomException) {
        if (bound == 0u) throw k::random::RandomInvalidInputException();
        return k::random::UniformSampler::below32(this, bound);
    }

    /** 64-bit equivalent of nextUInt32(bound): unbiased value in [0, bound). */
    nextUInt64(bound: unsigned long) : unsigned long throws(k::random::RandomException) {
        if (bound == 0uL) throw k::random::RandomInvalidInputException();
        return k::random::UniformSampler::below64(this, bound);
    }

    /** Fill a range from the private DRBG. */
    fillPrivate(buffer: unsigned byte[], offset: unsigned int, length: unsigned int)
            : void throws(k::random::RandomException) {
        secureRandomCheck(secureRandomStatus(buffer, offset, length, 1));
    }

    /** Return `length` new owned bytes from the private DRBG. */
    privateBytes(length: unsigned int) : unsigned byte[]! throws(k::random::RandomException) {
        out: unsigned byte[]! = new unsigned byte[length];
        status: int = secureRandomStatus(out, 0u, length, 1);
        if (status != 0) {
            delete out;
            secureRandomCheck(status);
        }
        return out;
    }

    /** Fill a range with public bytes, reporting CryptoException failures. */
    fillCrypto(buffer: unsigned byte[], offset: unsigned int, length: unsigned int)
            : void throws(CryptoException) {
        secureRandomCryptoCheck(secureRandomStatus(buffer, offset, length, 0));
    }

    /** Fill a range from the private DRBG, reporting CryptoException failures. */
    fillPrivateCrypto(buffer: unsigned byte[], offset: unsigned int, length: unsigned int)
            : void throws(CryptoException) {
        secureRandomCryptoCheck(secureRandomStatus(buffer, offset, length, 1));
    }

    /** Return `length` new owned public bytes, reporting CryptoException failures. */
    bytesCrypto(length: unsigned int) : unsigned byte[]! throws(CryptoException) {
        out: unsigned byte[]! = new unsigned byte[length];
        status: int = secureRandomStatus(out, 0u, length, 0);
        if (status != 0) {
            delete out;
            secureRandomCryptoCheck(status);
        }
        return out;
    }

    /** Return `length` new owned private bytes, reporting CryptoException failures. */
    privateBytesCrypto(length: unsigned int) : unsigned byte[]! throws(CryptoException) {
        out: unsigned byte[]! = new unsigned byte[length];
        status: int = secureRandomStatus(out, 0u, length, 1);
        if (status != 0) {
            delete out;
            secureRandomCryptoCheck(status);
        }
        return out;
    }
}
