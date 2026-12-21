/*
 * K Language standard library -- X.509 name string preparation (RFC 4518 via ICU)
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Prepares one attribute value for the LDAP caseIgnoreMatch family (RFC 4518 sections
 * 2.2 to 2.6.1). The Map, Normalize (NFKC) and Prohibit steps are performed by the ICU
 * stringprep profile USPREP_RFC4518_LDAP_CI. Insignificant space handling (2.6.1) is
 * implemented here because ICU does not provide it. Without ICU (K_X509_HAVE_ICU not 1)
 * every call reports KS_UNSUPPORTED; no approximation is attempted.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "serialization_ffi.h"

#ifndef K_X509_HAVE_ICU
#define K_X509_HAVE_ICU 0
#endif

#define KXP_MAX_INPUT 65536u

#if K_X509_HAVE_ICU

#include <unicode/ustring.h>
#include <unicode/usprep.h>
#include <unicode/utypes.h>

/* RFC 4518 appendix A (normative): code points with the Mn, Mc or Me property. */
static const uint32_t kxp_combining[][2] = {
    {0x0300, 0x034F}, {0x0360, 0x036F}, {0x0483, 0x0486}, {0x0488, 0x0489}, {0x0591, 0x05A1},
    {0x05A3, 0x05B9}, {0x05BB, 0x05BC}, {0x05BF, 0x05BF}, {0x05C1, 0x05C2}, {0x05C4, 0x05C4},
    {0x064B, 0x0655}, {0x0670, 0x0670}, {0x06D6, 0x06DC}, {0x06DE, 0x06E4}, {0x06E7, 0x06E8},
    {0x06EA, 0x06ED}, {0x0711, 0x0711}, {0x0730, 0x074A}, {0x07A6, 0x07B0}, {0x0901, 0x0903},
    {0x093C, 0x093C}, {0x093E, 0x094F}, {0x0951, 0x0954}, {0x0962, 0x0963}, {0x0981, 0x0983},
    {0x09BC, 0x09BC}, {0x09BE, 0x09C4}, {0x09C7, 0x09C8}, {0x09CB, 0x09CD}, {0x09D7, 0x09D7},
    {0x09E2, 0x09E3}, {0x0A02, 0x0A02}, {0x0A3C, 0x0A3C}, {0x0A3E, 0x0A42}, {0x0A47, 0x0A48},
    {0x0A4B, 0x0A4D}, {0x0A70, 0x0A71}, {0x0A81, 0x0A83}, {0x0ABC, 0x0ABC}, {0x0ABE, 0x0AC5},
    {0x0AC7, 0x0AC9}, {0x0ACB, 0x0ACD}, {0x0B01, 0x0B03}, {0x0B3C, 0x0B3C}, {0x0B3E, 0x0B43},
    {0x0B47, 0x0B48}, {0x0B4B, 0x0B4D}, {0x0B56, 0x0B57}, {0x0B82, 0x0B82}, {0x0BBE, 0x0BC2},
    {0x0BC6, 0x0BC8}, {0x0BCA, 0x0BCD}, {0x0BD7, 0x0BD7}, {0x0C01, 0x0C03}, {0x0C3E, 0x0C44},
    {0x0C46, 0x0C48}, {0x0C4A, 0x0C4D}, {0x0C55, 0x0C56}, {0x0C82, 0x0C83}, {0x0CBE, 0x0CC4},
    {0x0CC6, 0x0CC8}, {0x0CCA, 0x0CCD}, {0x0CD5, 0x0CD6}, {0x0D02, 0x0D03}, {0x0D3E, 0x0D43},
    {0x0D46, 0x0D48}, {0x0D4A, 0x0D4D}, {0x0D57, 0x0D57}, {0x0D82, 0x0D83}, {0x0DCA, 0x0DCA},
    {0x0DCF, 0x0DD4}, {0x0DD6, 0x0DD6}, {0x0DD8, 0x0DDF}, {0x0DF2, 0x0DF3}, {0x0E31, 0x0E31},
    {0x0E34, 0x0E3A}, {0x0E47, 0x0E4E}, {0x0EB1, 0x0EB1}, {0x0EB4, 0x0EB9}, {0x0EBB, 0x0EBC},
    {0x0EC8, 0x0ECD}, {0x0F18, 0x0F19}, {0x0F35, 0x0F35}, {0x0F37, 0x0F37}, {0x0F39, 0x0F39},
    {0x0F3E, 0x0F3F}, {0x0F71, 0x0F84}, {0x0F86, 0x0F87}, {0x0F90, 0x0F97}, {0x0F99, 0x0FBC},
    {0x0FC6, 0x0FC6}, {0x102C, 0x1032}, {0x1036, 0x1039}, {0x1056, 0x1059}, {0x1712, 0x1714},
    {0x1732, 0x1734}, {0x1752, 0x1753}, {0x1772, 0x1773}, {0x17B4, 0x17D3}, {0x180B, 0x180D},
    {0x18A9, 0x18A9}, {0x20D0, 0x20EA}, {0x302A, 0x302F}, {0x3099, 0x309A}, {0xFB1E, 0xFB1E},
    {0xFE00, 0xFE0F}, {0xFE20, 0xFE23}, {0x1D165, 0x1D169}, {0x1D16D, 0x1D172},
    {0x1D17B, 0x1D182}, {0x1D185, 0x1D18B}, {0x1D1AA, 0x1D1AD}};

static int kxp_is_combining(UChar32 c) {
    size_t i;
    for (i = 0; i < sizeof(kxp_combining) / sizeof(kxp_combining[0]); ++i)
        if ((uint32_t)c >= kxp_combining[i][0] && (uint32_t)c <= kxp_combining[i][1]) return 1;
    return 0;
}

/* RFC 4518 2.2: tab, line breaks, NEL and every Zs/Zl/Zp point except U+200B become SPACE. */
static UChar kxp_map_space(UChar c) {
    if ((c >= 0x09 && c <= 0x0D) || c == 0x85 || c == 0xA0 || c == 0x1680 ||
        (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F ||
        c == 0x205F || c == 0x3000)
        return 0x20;
    return c;
}

/*
 * RFC 4518 2.3 requires the Unicode 3.2 form KC (UAX #15 3.2.0), but ICU normalizes with its own
 * current data. Corrigendum 4 changed the decompositions of these five CJK compatibility
 * ideographs after Unicode 3.2, so their Unicode 3.2 decomposition is applied before ICU.
 */
static UChar32 kxp_unicode32_decomposition(UChar32 c) {
    switch (c) {
        case 0x2F868: return 0x2136A;
        case 0x2F874: return 0x5F33;
        case 0x2F91F: return 0x43AB;
        case 0x2F95F: return 0x7AAE;
        case 0x2F9BF: return 0x4D57;
        default: return c;
    }
}

static int kxp_put_utf8(ks_buf *b, UChar32 c) {
    unsigned char t[4];
    size_t n;
    if (c < 0x80) { t[0] = (unsigned char)c; n = 1; }
    else if (c < 0x800) { t[0] = (unsigned char)(0xC0 | (c >> 6)); t[1] = (unsigned char)(0x80 | (c & 0x3F)); n = 2; }
    else if (c < 0x10000) {
        t[0] = (unsigned char)(0xE0 | (c >> 12)); t[1] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
        t[2] = (unsigned char)(0x80 | (c & 0x3F)); n = 3;
    } else {
        t[0] = (unsigned char)(0xF0 | (c >> 18)); t[1] = (unsigned char)(0x80 | ((c >> 12) & 0x3F));
        t[2] = (unsigned char)(0x80 | ((c >> 6) & 0x3F)); t[3] = (unsigned char)(0x80 | (c & 0x3F)); n = 4;
    }
    return ks_buf_append(b, t, n);
}

static int kxp_prepare(const unsigned char *data, size_t len, ks_buf *out) {
    UErrorCode err = U_ZERO_ERROR;
    UParseError parse;
    UStringPrepProfile *profile;
    UChar *src = NULL, *prepared = NULL;
    UChar32 *cps = NULL;
    int32_t srcLen = 0, prepCap, prepLen = 0, cpLen = 0, i;
    int rc = KS_FAILURE;

    src = malloc(sizeof(UChar) * (len + 1));
    if (!src) return KS_FAILURE;
    u_strFromUTF8(src, (int32_t)len + 1, &srcLen, (const char *)data, (int32_t)len, &err);
    if (U_FAILURE(err)) {
        free(src);
        return err == U_INVALID_CHAR_FOUND || err == U_ILLEGAL_CHAR_FOUND ? KS_MALFORMED : KS_FAILURE;
    }
    {
        int32_t from = 0, to = 0;
        while (from < srcLen) {
            UChar32 c;
            U16_NEXT(src, from, srcLen, c);
            c = kxp_unicode32_decomposition(c);
            if (c <= 0xFFFF) c = kxp_map_space((UChar)c);
            U16_APPEND_UNSAFE(src, to, c);
        }
        srcLen = to;
    }

    profile = usprep_openByType(USPREP_RFC4518_LDAP_CI, &err);
    if (U_FAILURE(err) || !profile) {
        free(src);
        return KS_UNSUPPORTED;
    }
    prepCap = srcLen * 4 + 16;
    prepared = malloc(sizeof(UChar) * (size_t)prepCap);
    if (!prepared) goto done;
    err = U_ZERO_ERROR;
    prepLen = usprep_prepare(profile, src, srcLen, prepared, prepCap, USPREP_DEFAULT, &parse, &err);
    if (err == U_BUFFER_OVERFLOW_ERROR) {
        UChar *bigger = realloc(prepared, sizeof(UChar) * ((size_t)prepLen + 1));
        if (!bigger) goto done;
        prepared = bigger;
        prepCap = prepLen + 1;
        err = U_ZERO_ERROR;
        prepLen = usprep_prepare(profile, src, srcLen, prepared, prepCap, USPREP_DEFAULT, &parse, &err);
    }
    if (U_FAILURE(err)) {
        /* Prohibited, unassigned or otherwise unpreparable: the matching rule is undefined. */
        rc = KS_UNSUPPORTED;
        goto done;
    }
    cps = malloc(sizeof(UChar32) * ((size_t)prepLen + 1));
    if (!cps) goto done;
    u_strToUTF32(cps, prepLen + 1, &cpLen, prepared, prepLen, &err);
    if (U_FAILURE(err)) {
        rc = KS_UNSUPPORTED;
        goto done;
    }

    /* RFC 4518 2.4 prohibits U+FFFD, which the ICU profile data does not list. */
    for (i = 0; i < cpLen; ++i) {
        if (cps[i] == 0xFFFD) {
            rc = KS_UNSUPPORTED;
            goto done;
        }
    }

    /* RFC 4518 2.6.1 for attribute values and non-substring assertion values. */
    {
        int32_t k = 0, first = 0;
        int ok = 1, any = 0;
        UChar32 c;
        for (k = 0; k < cpLen; ++k) {
            if (cps[k] != 0x20 || (k + 1 < cpLen && kxp_is_combining(cps[k + 1]))) { any = 1; first = k; break; }
        }
        if (!any) {
            ok = ks_buf_append(out, "  ", 2);
        } else {
            ok = ks_buf_append(out, " ", 1);
            k = first;
            while (ok && k < cpLen) {
                c = cps[k];
                if (c == 0x20 && !(k + 1 < cpLen && kxp_is_combining(cps[k + 1]))) {
                    int32_t j = k;
                    while (j < cpLen && cps[j] == 0x20 && !(j + 1 < cpLen && kxp_is_combining(cps[j + 1]))) ++j;
                    if (j >= cpLen) break;
                    ok = ks_buf_append(out, "  ", 2);
                    k = j;
                } else {
                    ok = kxp_put_utf8(out, c);
                    ++k;
                }
            }
            if (ok) ok = ks_buf_append(out, " ", 1);
        }
        rc = ok ? KS_OK : KS_FAILURE;
    }

done:
    usprep_close(profile);
    free(src);
    free(prepared);
    free(cps);
    return rc;
}

#endif /* K_X509_HAVE_ICU */

/*
 * rule 0: caseIgnoreMatch preparation of UTF-8 text without NUL. KS_UNSUPPORTED when ICU or
 * its RFC 4518 profile is unavailable, or when the text cannot be prepared (prohibited or
 * unassigned code point); KS_MALFORMED for invalid UTF-8.
 */
ks_buf *__k_x509_string_prep(const unsigned char *data, unsigned long len, int rule, int *status) {
    ks_buf *b;
    int rc;
    *status = KS_INVALID;
    if (rule != 0) return NULL;
    if (len > KXP_MAX_INPUT) { *status = KS_LIMIT; return NULL; }
    if (len != 0 && !data) { *status = KS_INVALID; return NULL; }
    if (len != 0 && memchr(data, 0, (size_t)len)) { *status = KS_MALFORMED; return NULL; }
#if K_X509_HAVE_ICU
    b = malloc(sizeof(*b));
    if (!b) { *status = KS_FAILURE; return NULL; }
    ks_buf_init(b);
    rc = kxp_prepare(data, (size_t)len, b);
    if (rc != KS_OK) {
        __k_ser_buf_release(b);
        *status = rc;
        return NULL;
    }
    *status = KS_OK;
    return b;
#else
    (void)b;
    (void)rc;
    *status = KS_UNSUPPORTED;
    return NULL;
#endif
}

/* 1 when the RFC 4518 caseIgnore profile can be opened in this build and environment. */
int __k_x509_string_prep_available(void) {
#if K_X509_HAVE_ICU
    UErrorCode err = U_ZERO_ERROR;
    UStringPrepProfile *p = usprep_openByType(USPREP_RFC4518_LDAP_CI, &err);
    if (U_FAILURE(err) || !p) return 0;
    usprep_close(p);
    return 1;
#else
    return 0;
#endif
}
