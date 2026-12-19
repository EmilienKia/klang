/*
 * klang portability glue for the vendored OpenSSH/OpenBSD bcrypt_pbkdf.
 *
 * Replaces OpenSSH's "includes.h" and SUPERCOP "crypto_api.h" for
 * bcrypt_pbkdf.c, blowfish.c and blf.h (Linux + OpenSSL 3). Not part of the
 * upstream sources. See README.md in this directory for provenance.
 */
#ifndef KLANG_BCRYPT_COMPAT_H
#define KLANG_BCRYPT_COMPAT_H

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include <openssl/sha.h>

/* Namespace the vendored symbols to avoid collisions with libbsd/libcrypto. */
#define bcrypt_pbkdf klang_bcrypt_pbkdf
#define Blowfish_encipher klang_Blowfish_encipher
#define Blowfish_decipher klang_Blowfish_decipher
#define Blowfish_initstate klang_Blowfish_initstate
#define Blowfish_expand0state klang_Blowfish_expand0state
#define Blowfish_expandstate klang_Blowfish_expandstate
#define Blowfish_stream2word klang_Blowfish_stream2word
#define blf_key klang_blf_key
#define blf_enc klang_blf_enc
#define blf_dec klang_blf_dec
#define blf_ecb_encrypt klang_blf_ecb_encrypt
#define blf_ecb_decrypt klang_blf_ecb_decrypt
#define blf_cbc_encrypt klang_blf_cbc_encrypt
#define blf_cbc_decrypt klang_blf_cbc_decrypt

#ifdef __cplusplus
extern "C" {
#endif

/* Public entry point (exported as klang_bcrypt_pbkdf). Returns 0 on success;
 * -1 on invalid arguments, allocation or SHA512 failure, with key cleared. */
int bcrypt_pbkdf(const char *pass, size_t passlen, const uint8_t *salt,
                 size_t saltlen, uint8_t *key, size_t keylen, unsigned int rounds);

#ifdef __cplusplus
}
#endif

/* Returns 0 on success, -1 if OpenSSL fails; never aborts. */
static inline int klang_bcrypt_sha512(uint8_t *out, const void *in, size_t len)
{
    return SHA512((const unsigned char *)in, len, out) != NULL ? 0 : -1;
}
#define crypto_hash_sha512 klang_bcrypt_sha512

#if !defined(__GLIBC__) || !__GLIBC_PREREQ(2, 25)
#error "klang bcrypt compat requires glibc >= 2.25 (explicit_bzero)"
#endif

static inline void klang_bcrypt_freezero(void *ptr, size_t len)
{
    if (ptr != NULL) {
        explicit_bzero(ptr, len);
        free(ptr);
    }
}
#define freezero klang_bcrypt_freezero

#endif /* KLANG_BCRYPT_COMPAT_H */
