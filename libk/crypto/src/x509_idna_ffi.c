/*
 * K Language standard library -- internationalized DNS names (UTS #46 via ICU)
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Converts one domain name with the ICU UTS #46 processor in its non-transitional form
 * (UIDNA_NONTRANSITIONAL_TO_ASCII and _TO_UNICODE, UIDNA_USE_STD3_RULES, UIDNA_CHECK_BIDI,
 * UIDNA_CHECK_CONTEXTJ). Any error reported by ICU refuses the whole name; there is no
 * partial result and no fallback. Without ICU (K_X509_HAVE_ICU not 1) every call reports
 * KS_UNSUPPORTED; no approximation is attempted.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "serialization_ffi.h"

#ifndef K_X509_HAVE_ICU
#define K_X509_HAVE_ICU 0
#endif

#define KXI_MAX_INPUT 1024u

#if K_X509_HAVE_ICU

#include <unicode/uidna.h>
#include <unicode/utypes.h>

#define KXI_OPTIONS (UIDNA_NONTRANSITIONAL_TO_ASCII | UIDNA_NONTRANSITIONAL_TO_UNICODE | \
    UIDNA_CHECK_BIDI | UIDNA_CHECK_CONTEXTJ | UIDNA_USE_STD3_RULES)

static void kxi_info_reset(UIDNAInfo *info) {
    UIDNAInfo fresh = UIDNA_INFO_INITIALIZER;
    *info = fresh;
}

static int kxi_is_ascii(const unsigned char *data, size_t len) {
    size_t i;
    for (i = 0; i < len; ++i)
        if (data[i] >= 0x80) return 0;
    return 1;
}

static int32_t kxi_run(UIDNA *idna, const unsigned char *data, size_t len, int to_unicode,
        char *dest, int32_t cap, UIDNAInfo *info, UErrorCode *err) {
    *err = U_ZERO_ERROR;
    kxi_info_reset(info);
    return to_unicode
        ? uidna_nameToUnicodeUTF8(idna, (const char *)data, (int32_t)len, dest, cap, info, err)
        : uidna_nameToASCII_UTF8(idna, (const char *)data, (int32_t)len, dest, cap, info, err);
}

static int kxi_convert(const unsigned char *data, size_t len, int to_unicode, ks_buf *out) {
    UErrorCode err = U_ZERO_ERROR;
    UIDNA *idna = uidna_openUTS46(KXI_OPTIONS, &err);
    UIDNAInfo info;
    char *dest = NULL;
    int32_t cap = (int32_t)(len * 4u + 64u), n;
    int rc = KS_FAILURE;

    if (U_FAILURE(err) || !idna) return KS_UNSUPPORTED;
    dest = malloc((size_t)cap);
    if (!dest) goto done;
    n = kxi_run(idna, data, len, to_unicode, dest, cap, &info, &err);
    if (err == U_BUFFER_OVERFLOW_ERROR) {
        char *bigger = realloc(dest, (size_t)n + 1u);
        if (!bigger) goto done;
        dest = bigger;
        cap = n + 1;
        n = kxi_run(idna, data, len, to_unicode, dest, cap, &info, &err);
    }
    if (U_FAILURE(err) || info.errors != 0 || n <= 0 || dest[n - 1] == '.') {
        rc = KS_MALFORMED;
        goto done;
    }
    rc = ks_buf_append(out, dest, (size_t)n) ? KS_OK : KS_FAILURE;

done:
    free(dest);
    uidna_close(idna);
    return rc;
}

static int kxi_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* The converted name must equal the input apart from ASCII case. */
static int kxi_same_as_input(ks_buf *b, const unsigned char *data, size_t len) {
    size_t i, n = (size_t)__k_ser_buf_size(b);
    unsigned char *copy;
    int rc = KS_OK;
    if (n != len) return KS_MALFORMED;
    copy = malloc(n ? n : 1u);
    if (!copy) return KS_FAILURE;
    __k_ser_buf_copy(b, copy);
    for (i = 0; i < n; ++i)
        if (copy[i] != (unsigned char)kxi_lower(data[i])) { rc = KS_MALFORMED; break; }
    free(copy);
    return rc;
}

#endif /* K_X509_HAVE_ICU */

/*
 * op 0: ToASCII of a name (U-labels, A-labels and mixed input), op 1: ToUnicode (UTF-8
 * result), op 2: strict A-label check of an ASCII name: the name must equal its own ToASCII
 * conversion except for ASCII case, which rejects invalid, non-canonical or malformed
 * "xn--" labels. KS_MALFORMED for an invalid name (including an empty name, a root label or
 * invalid UTF-8), KS_LIMIT for input over 1024 bytes, KS_UNSUPPORTED without ICU. The result
 * is a lowercase name without root label; ops 0 and 1 return NUL-terminated text.
 */
ks_buf *__k_x509_idna(const unsigned char *data, unsigned long len, int op, int *status) {
    *status = KS_INVALID;
    if (op < 0 || op > 2) return NULL;
#if !K_X509_HAVE_ICU
    (void)data;
    (void)len;
    *status = KS_UNSUPPORTED;
    return NULL;
#else
    if (len > KXI_MAX_INPUT) { *status = KS_LIMIT; return NULL; }
    if (len != 0 && !data) return NULL;
    if (len == 0 || memchr(data, 0, (size_t)len)) { *status = KS_MALFORMED; return NULL; }
    {
        ks_buf *b = malloc(sizeof(*b));
        int rc;
        if (!b) { *status = KS_FAILURE; return NULL; }
        ks_buf_init(b);
        if (op == 2 && !kxi_is_ascii(data, (size_t)len)) {
            rc = KS_MALFORMED;
        } else {
            rc = kxi_convert(data, (size_t)len, op == 1, b);
            if (rc == KS_OK && op == 2) rc = kxi_same_as_input(b, data, (size_t)len);
            /* Text results carry a NUL terminator (the K String source layout). */
            else if (rc == KS_OK && !ks_buf_append(b, "", 1)) rc = KS_FAILURE;
        }
        if (rc != KS_OK) {
            __k_ser_buf_release(b);
            *status = rc;
            return NULL;
        }
        *status = KS_OK;
        return b;
    }
#endif
}

/* 1 when UTS #46 conversion can be opened in this build and environment. */
int __k_x509_idna_available(void) {
#if K_X509_HAVE_ICU
    UErrorCode err = U_ZERO_ERROR;
    UIDNA *idna = uidna_openUTS46(KXI_OPTIONS, &err);
    if (U_FAILURE(err) || !idna) return 0;
    uidna_close(idna);
    return 1;
#else
    return 0;
#endif
}
