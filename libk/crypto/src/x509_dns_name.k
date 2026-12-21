/*
 * K Language standard library -- internationalized DNS names
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

@ffi::Extern("C") private __k_x509_idna(data: const unsigned byte*, length: unsigned long,
    op: int, status: int*) : NativeSerBuffer*;
@ffi::Extern("C") private __k_x509_idna_available() : int;

// Operations of x509_idna_ffi.c: 0 ToASCII, 1 ToUnicode, 2 strict A-label check.
private x509Idna(name: const String&, op: int) : unsigned byte[]! throws(CryptoException) {
    raw: unsigned byte[]! = arcUtf8(name);
    try {
        status: int = 0;
        buffer: NativeSerBuffer* = __k_x509_idna(pwkdfData(raw), (unsigned long) raw.size, op, &status);
        serCheck(status);
        return x509Bytes(buffer);
    } finally {
        delete raw;
    }
}

private x509IdnaText(name: const String&, op: int) : String throws(CryptoException) {
    bytes: unsigned byte[]! = x509Idna(name, op);
    try {
        return String(bytes);
    } finally {
        delete bytes;
    }
}

/**
 * Deterministic conversion of internationalized DNS names between their U-label and
 * A-label forms, with the Unicode UTS #46 processing in its non-transitional form
 * (ICU: non-transitional processing, STD3 ASCII rules, bidi and ContextJ checks;
 * unassigned code points are refused). Hyphen, label length (63) and name length (253)
 * rules apply to the A-label form.
 *
 * This is a pure text conversion: it makes no trust, policy or network decision. It needs
 * the optional ICU dependency; a build or environment without it reports every conversion
 * as CryptoUnsupportedException (check isAvailable()), never an approximation. The result
 * depends on the Unicode version of the ICU in use.
 *
 * An invalid name (empty name, empty label, root label, forbidden or unassigned code
 * point, invalid or non-canonical "xn--" label, underscore, wildcard, invalid UTF-8)
 * throws CryptoMalformedInputException; more than 1024 UTF-8 bytes throws
 * CryptoLimitException.
 */
public final class X509DnsName {
    X509DnsName() -> delete;
public:
    /** True when UTS #46 conversion is usable in this build and environment. */
    static isAvailable() : bool { return __k_x509_idna_available() != 0; }

    /** Lowercase A-label form of a U-label, A-label or mixed name, without root label. */
    static toAscii(name: const String&) : String throws(CryptoException) {
        return x509IdnaText(name, 0);
    }

    /** U-label form (NFC, lowercase) of a name; invalid "xn--" labels are refused. */
    static toUnicode(name: const String&) : String throws(CryptoException) {
        return x509IdnaText(name, 1);
    }

    /**
     * True when the ASCII name is already in canonical lowercase-insensitive A-label form:
     * every "xn--" label decodes to a valid U-label that re-encodes to the same text.
     * Non-ASCII, invalid and non-canonical names yield false. Throws only
     * CryptoUnsupportedException (no ICU) or CryptoLimitException.
     */
    static isValidAscii(name: const String&) : bool throws(CryptoException) {
        try {
            bytes: unsigned byte[]! = x509Idna(name, 2);
            delete bytes;
        } catch (e: CryptoMalformedInputException&) {
            return false;
        }
        return true;
    }
}
