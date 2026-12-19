/*
 * K Language standard library -- X.509 time conversions
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

// Shared conversions between the whole POSIX seconds of the native X.509 layer and the
// k::time::Instant values of the public API. Certificate, CRL and OCSP times are UTC calendar
// seconds without a fraction and never carry second 60, so every parsed value is an exact
// POSIX second. POSIX seconds are converted through k::time::PosixTimestamp, never with
// Instant::ofEpochSecond (which counts continuous seconds, leap seconds included).

/** The exact instant of a whole POSIX second read from a certificate, CRL or OCSP structure. */
private x509InstantFromPosix(seconds: long) : k::time::Instant {
    return k::time::Instant::fromPosixTimestamp(k::time::PosixTimestamp::ofSeconds(seconds));
}

/**
 * The whole POSIX second to encode for an instant. A fraction of a second is refused rather
 * than truncated or rounded, and so is an inserted leap second (it is neither folded into the
 * previous second nor shifted); both throw CryptoInvalidInputException.
 */
private x509InstantToPosix(value: const k::time::Instant&) : long throws(CryptoException) {
    if (value.nanoAdjustment() != 0) throw CryptoInvalidInputException();
    try {
        posix: k::time::PosixTimestamp = value.toPosixTimestamp();
        return posix.seconds();
    } catch (e: k::time::TemporalException&) {
        throw CryptoInvalidInputException();
    }
}
