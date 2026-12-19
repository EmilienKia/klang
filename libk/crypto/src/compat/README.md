# Vendored bcrypt_pbkdf (OpenSSH / OpenBSD)

Purpose: backend for OpenSSH private key (`bcrypt` KDF) serialization.
No suitable library is available (OpenSSL 3 has no bcrypt_pbkdf; no libbsd/libsodium
headers installed), so the public upstream files are vendored with minimal edits.

| File | Upstream | License |
|------|----------|---------|
| `bcrypt_pbkdf.c` | openssh/openssh-portable `openbsd-compat/bcrypt_pbkdf.c` (`$OpenBSD: bcrypt_pbkdf.c,v 1.17 2022/12/27`) | ISC (Ted Unangst) |
| `blowfish.c` | `openbsd-compat/blowfish.c` (`v 1.20 2021/11/29`) | BSD 3-clause (Niels Provos) |
| `blf.h` | `openbsd-compat/blf.h` (`v 1.8 2021/11/29`) | BSD 3-clause (Niels Provos) |
| `klang_bcrypt_compat.h` | klang glue (not upstream) | project license |

Local modifications (all other content is verbatim upstream, license headers kept):
- `#include "includes.h"` and the `HAVE_*` guards replaced by `klang_bcrypt_compat.h`.
- `crypto_api.h` (SUPERCOP SHA512) replaced by OpenSSL `SHA512()` via a macro.
- `freezero` provided by the glue header; SHA512 failures return -1 (no abort); on any error the
  output key is zeroed (no RNG dependency) and intermediates are wiped.
- Symbols prefixed via macros (`klang_bcrypt_pbkdf`, `klang_Blowfish_*`, `klang_blf_*`); Blowfish
  declarations in `blf.h` have hidden visibility.

Integration contract:
- Symbol (C name `klang_bcrypt_pbkdf`, source name `bcrypt_pbkdf`): `int bcrypt_pbkdf(const char *pass, size_t passlen, const uint8_t *salt,
  size_t saltlen, uint8_t *key, size_t keylen, unsigned int rounds)`; 0 on success, -1 on error.
- Header: `klang_bcrypt_compat.h` (declares it with C linkage). Needs OpenSSL libcrypto, glibc >= 2.25.
- Sources to compile: `bcrypt_pbkdf.c`, `blowfish.c` with `-I src/compat`.
- Test: `tests/test-bcrypt-pbkdf.cpp` (OpenBSD regress known-answer vectors).
