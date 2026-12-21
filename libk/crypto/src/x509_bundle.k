/*
 * K Language standard library -- X.509 PEM certificate bundles
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

@ffi::Extern("C") private __k_x509_bundle(op: int, data: const unsigned byte*, length: unsigned long,
    limits: const unsigned long*, index: unsigned long, num: long*, status: int*) : NativeSerBuffer*;

// Bundle operation numbers of x509_ffi.c (KX_BUNDLE_*): 0 block count, 1 PEM text of one block.

private xblEmpty() : unsigned byte[]! { return new unsigned byte[0u]; }

private xblMaxEntries(policy: CryptoLoadPolicy) : unsigned long {
    limits: unsigned long[]! = policy.toArray();
    try {
        if (limits[3u] == 0uL) return 64uL;
        return limits[3u];
    } finally {
        delete limits;
    }
}

private xblMaxInput(policy: CryptoLoadPolicy) : unsigned long {
    limits: unsigned long[]! = policy.toArray();
    try {
        if (limits[0u] == 0uL) return 1048576uL;
        return limits[0u];
    } finally {
        delete limits;
    }
}

// Policy for rescanning the canonical text the bundle already holds: its re-encoding can
// exceed the original input size (long base64 lines), so only the input bound is widened.
private xblCanonicalPolicy(policy: CryptoLoadPolicy, size: unsigned long) : CryptoLoadPolicy {
    max: unsigned long = xblMaxInput(policy);
    if (size > max) max = size;
    return policy.withMaxInput(max);
}

private xblRaw(op: int, data: const unsigned byte[], policy: CryptoLoadPolicy, index: unsigned long,
        num: long*) : NativeSerBuffer* throws(CryptoException) {
    limits: unsigned long[]! = policy.toArray();
    try {
        status: int = 0;
        buffer: NativeSerBuffer* = __k_x509_bundle(op, pwkdfData(data), (unsigned long) data.size,
            &limits[0u], index, num, &status);
        serCheck(status);
        return buffer;
    } finally {
        delete limits;
    }
}

private xblCount(data: const unsigned byte[], policy: CryptoLoadPolicy) : unsigned int throws(CryptoException) {
    num: long = 0L;
    buffer: NativeSerBuffer* = xblRaw(0, data, policy, 0uL, &num);
    if (buffer != null) __k_ser_buf_release(buffer);
    return (unsigned int) num;
}

private xblBlock(data: const unsigned byte[], policy: CryptoLoadPolicy, index: unsigned int)
        : unsigned byte[]! throws(CryptoException) {
    num: long = 0L;
    return x509Bytes(xblRaw(1, data, policy, (unsigned long) index, &num));
}

/**
 * An ordered, bounded list of X.509 certificates read from or written as PEM text.
 *
 * A bundle is only a list: it is not a chain and not a trust store. Loading checks that
 * every block is a well-formed certificate and records no relationship between them;
 * order, duplicates and unrelated certificates are preserved as given, and no
 * signature, name, validity or trust check is made. Callers that need chain building or
 * validation must perform it explicitly.
 *
 * Loading accepts PEM text made only of strict "CERTIFICATE" blocks separated by
 * whitespace. Each block is loaded exactly like X509Certificate::load with the same
 * policy, and the first failure rejects the whole bundle (there is no partial result or
 * skipping). Empty or whitespace-only input and any text outside a block throw
 * CryptoMalformedInputException; a block with another label (a private key, a CRL, a
 * "TRUSTED CERTIFICATE"...) throws CryptoUnsupportedException; exceeding the policy
 * maximum input size or entry count (64 when not set) throws CryptoLimitException. A
 * single certificate is a valid bundle of one. DER is not accepted here.
 *
 * Exports use the same limits and the canonical PEM text of every certificate, in order.
 * Exporting an empty bundle throws CryptoInvalidInputException.
 */
public final class X509CertificateBundle {
private:
    _pem: unsigned byte[]!;
    _count: unsigned int;
    _policy: CryptoLoadPolicy;

    X509CertificateBundle(policy: CryptoLoadPolicy) : _count(0u), _policy(policy) {
        _pem = xblEmpty();
    }
    X509CertificateBundle(other: const X509CertificateBundle&) -> delete;
    operator =(other: const X509CertificateBundle&) -> delete;

    // Appends canonical text without the size check. The caller bounds the text: add checks
    // it against the maximum input, load checks the input itself and the entry count.
    append(text: const unsigned byte[]) {
        joined: unsigned byte[]! = new unsigned byte[_pem.size + text.size];
        i: unsigned int = 0u;
        while (i < _pem.size) {
            joined[i] = _pem[i];
            ++i;
        }
        j: unsigned int = 0u;
        while (j < text.size) {
            joined[_pem.size + j] = text[j];
            ++j;
        }
        // Assigning an owner destroys the previous array first, and nothing after this can throw.
        _pem = joined;
        ++_count;
    }
public:
    ~X509CertificateBundle() {
        if (_pem != null) {
            delete _pem;
            _pem = null;
        }
    }

    /** An empty bundle for building an export, with the default limits. */
    static create() : X509CertificateBundle! {
        return new X509CertificateBundle(CryptoLoadPolicy::defaults());
    }

    /** An empty bundle for building an export, bounded by this policy. */
    static create(policy: CryptoLoadPolicy) : X509CertificateBundle! {
        return new X509CertificateBundle(policy);
    }

    /** Loads a PEM bundle with the default limits. */
    static load(data: const unsigned byte[]) : X509CertificateBundle! throws(CryptoException) {
        return load(data, CryptoLoadPolicy::defaults());
    }

    /** Loads a PEM bundle; see the class description for the rules and exceptions. */
    static load(data: const unsigned byte[], policy: CryptoLoadPolicy)
            : X509CertificateBundle! throws(CryptoException) {
        count: unsigned int = xblCount(data, policy);
        result: X509CertificateBundle! = new X509CertificateBundle(policy);
        i: unsigned int = 0u;
        while (i < count) {
            block: unsigned byte[]! = xblBlock(data, policy, i);
            try {
                cert: X509Certificate! = X509Certificate::load(block, CryptoEncoding::Pem, policy);
                text: unsigned byte[]! = cert.pem();
                try {
                    result.append(text);
                } finally {
                    delete text;
                }
            } finally {
                delete block;
            }
            ++i;
        }
        return result;
    }

    /** Number of certificates. */
    const size() : unsigned int { return _count; }

    /** A new independent certificate; an index out of range throws CryptoInvalidInputException. */
    const at(index: unsigned int) : X509Certificate! throws(CryptoException) {
        if (index >= _count) throw CryptoInvalidInputException();
        scanPolicy: CryptoLoadPolicy = xblCanonicalPolicy(_policy, (unsigned long) _pem.size);
        block: unsigned byte[]! = xblBlock(_pem, scanPolicy, index);
        try {
            return X509Certificate::load(block, CryptoEncoding::Pem, scanPolicy);
        } finally {
            delete block;
        }
    }

    /**
     * Appends a certificate after the existing ones, whatever it is: duplicates and
     * unrelated certificates are allowed. Exceeding the entry or size limit throws
     * CryptoLimitException and leaves the bundle unchanged.
     */
    add(certificate: const X509Certificate&) : X509CertificateBundle& throws(CryptoException) {
        if ((unsigned long) _count >= xblMaxEntries(_policy)) throw CryptoLimitException();
        text: unsigned byte[]! = certificate.pem();
        try {
            total: unsigned long = (unsigned long) _pem.size + (unsigned long) text.size;
            if (total > xblMaxInput(_policy)) throw CryptoLimitException();
            append(text);
        } finally {
            delete text;
        }
        return this;
    }

    /** The PEM text of every certificate, in order; an empty bundle throws CryptoInvalidInputException. */
    const pem() : unsigned byte[]! throws(CryptoException) {
        if (_count == 0u) throw CryptoInvalidInputException();
        return x509Copy(_pem);
    }
}
