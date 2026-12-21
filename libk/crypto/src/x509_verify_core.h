/*
 * K Language X.509 signature verification core shared by the X.509 bridge and the
 * X.509 signature capability probe, so that both run the same parsing and checking
 * code.
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#ifndef K_X509_VERIFY_CORE_H
#define K_X509_VERIFY_CORE_H

#include <stddef.h>

#include <openssl/x509.h>

#define K_X509_VERIFY_MALFORMED (-2)

/*
 * Parses one certificate DER and one SubjectPublicKeyInfo DER and checks the certificate
 * signature with that key, nothing else. Returns 1 for a valid signature, 0 for a
 * signature that does not verify, -1 when OpenSSL cannot evaluate it (unknown algorithm,
 * unusable key; the error queue may then hold details) and K_X509_VERIFY_MALFORMED for
 * malformed certificate input.
 */
static inline int k_x509_verify_der(const unsigned char *der, size_t der_len, const unsigned char *spki,
                                    size_t spki_len) {
    const unsigned char *p = der;
    X509 *x = (der && der_len) ? d2i_X509(NULL, &p, (long)der_len) : NULL;
    EVP_PKEY *key = NULL;
    int result = -1;

    if (!x || p != der + der_len) {
        X509_free(x);
        return K_X509_VERIFY_MALFORMED;
    }
    p = spki;
    if (spki && spki_len) key = d2i_PUBKEY(NULL, &p, (long)spki_len);
    if (key && p == spki + spki_len) {
        int rc = X509_verify(x, key);
        result = rc == 1 ? 1 : (rc == 0 ? 0 : -1);
    }
    EVP_PKEY_free(key);
    X509_free(x);
    return result;
}

#endif
