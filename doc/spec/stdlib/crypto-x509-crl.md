# X.509 certificate revocation lists (direct complete CRLs)

Module `k::crypto`.

This page specifies RFC 5280 section 5 *direct, complete* CRLs only: a full list issued and
signed by the CA whose certificates it covers. Everything else must be refused (see
[Fail-closed semantics](#fail-closed-semantics)).

## Non-claims

* No trust decision. Loading, verifying or looking up a CRL does not trust the issuer
  certificate, validate its chain or its validity period, or build any path.
* No network. CRLs are never fetched; CRL distribution points are not read.
* "Not revoked" means only "not listed in this verified, fresh list".
* The instant is always supplied by the caller; the library never reads a clock.

## Dates

All dates are `k::time::Instant` values on K's continuous timeline, never epoch `long`s. CRL
times are encoded as POSIX seconds; they are converted with the leap-second table, so an instant
built from a POSIX second differs from a raw epoch-second instant by the leap-second offset.
Comparisons (`thisUpdate <= at <= nextUpdate`) are exact, nanoseconds included: one nanosecond
before `thisUpdate` or after `nextUpdate` is stale. When encoding (builder `updates`, `revoke`),
an instant with a non-zero nanosecond part or an inserted leap second cannot be represented in a
CRL time and is refused with `CryptoInvalidInputException`, as is a year outside 1 to 9999 and a
`nextUpdate` not after `thisUpdate`; nothing is rounded or truncated. Dates before 1970 are valid
(negative POSIX seconds; UTCTime for 1950 to 2049, GeneralizedTime otherwise). Decoded dates are whole-second instants.

## Loading: `X509Crl`

`X509Crl::load(data)` or `load(data, encoding, policy)` accepts one strict DER CRL or one PEM
`X509 CRL` block. The whole structure (every entry and extension) is validated at load; the exact
DER is kept and accessors are views of it. A loaded CRL is **unverified**.

Accessors: `der`, `pem`, `tbsDer`, `sameEncodingAs`, `version` (1 or 2), `signatureAlgorithmDer`,
`signatureAlgorithmOid`, `signatureAlgorithmsMatch` (TBS and outer algorithm identical),
`signature`, `issuerDer`, `issuer`, `thisUpdate`, `hasNextUpdate`/`nextUpdate` (`Instant`),
`hasCrlNumber`/`crlNumber`, `hasAuthorityKeyIdentifier`, `hasAuthorityKeyId`/`authorityKeyId`,
`extensionCount`/`extensionOid`/`extensionIsCritical`/`extensionValue`, `entryCount`,
`entrySerial`, `entryRevocationTime`, `entryHasReason`/`entryReason`,
`entryHasInvalidityDate`/`entryInvalidityDate`, `semantics`, `isDirectComplete` and
`verifySignature(issuer)` (signature only, no other check).

Load rejects: malformed or trailing DER, empty issuer, an empty `revokedCertificates` list,
explicit version 0, v1 with extensions, negative or non-minimal serials, serials longer than
20 octets, duplicate extensions, critical `cRLNumber` or `authorityKeyIdentifier`, reason code 7
or above 10, non-GeneralizedTime `invalidityDate`, and more than 65536 entries.

## Fail-closed semantics

`semantics()` returns `DirectComplete`, `DeltaCrl` (deltaCRLIndicator present),
`IssuingDistributionPoint` (the extension is present at all) or `UnknownCriticalExtension`
(an unrecognised critical list extension). Lists with a `certificateIssuer` entry extension
(indirect CRLs), an unrecognised critical entry extension, or a `removeFromCRL` entry are
likewise not direct complete. Verification must accept only `DirectComplete` and throws
`CryptoUnsupportedException` otherwise. Unknown non-critical extensions are ignored.

## Verification: `X509VerifiedCrl::verify(crl, issuer, at)`

Checks, in order, each failing closed:

1. direct complete semantics (`CryptoUnsupportedException`);
2. the CRL issuer Name matches the issuer certificate subject per `X509Name::compare` (`CryptoUnsupportedException` when undecidable), the issuer is a CA
   (`basicConstraints` cA), asserts `cRLSign` when it has `keyUsage`, and has a non-empty subject
   (`CryptoInvalidInputException`);
3. TBS and outer signature algorithms match (`CryptoMalformedInputException`);
4. the CRL authorityKeyIdentifier keyIdentifier, if present, equals the issuer subject key
   identifier, or the SHA-1 of its key bits (`CryptoKeyMismatchException`);
5. the signature verifies with the issuer public key (`CryptoAuthenticationException`);
6. `nextUpdate` exists and `thisUpdate <= at <= nextUpdate`, `at` an `Instant` (`CryptoStateException`).

Only the resulting `X509VerifiedCrl` offers lookup; it cannot be constructed directly.

The verified CRL keeps the `CryptoLoadPolicy` the source CRL was loaded with (`loadPolicy()` on both
classes); `crl()` and lookup use it, not the defaults. CRLs built by `X509CrlBuilder` are loaded under
the default policy.

## Lookup: `X509VerifiedCrl::lookup(certificate, at)`

Freshness is re-checked at `at` (`CryptoStateException`). The certificate issuer Name must match the
CRL issuer per `X509Name::compare` (`CryptoInvalidInputException`; `CryptoUnsupportedException` when undecidable); a certificate authorityKeyIdentifier keyIdentifier must
equal the verified issuer key identifier (`CryptoKeyMismatchException`); a negative or
out-of-range serial is refused. The result `X509CrlLookup` has `isRevoked`, `revocationTime`,
`hasReason` and `reason`. `revocationTime` throws `CryptoInvalidInputException` unless
`isRevoked()`; no placeholder date is returned. A listed serial is revoked whatever its date; `certificateHold` counts as
revoked. Lookup does not validate the certificate itself.

```k
crl: X509Crl! = X509Crl::load(data);
verified: X509VerifiedCrl! = X509VerifiedCrl::verify(crl, issuerCertificate, now);
status: X509CrlLookup = verified.lookup(certificate, now);
if (status.isRevoked()) { /* reject */ }
```

## Building: `X509CrlBuilder`

`updates(thisUpdate, nextUpdate)` (`Instant`s, next after this), `crlNumber(magnitude)` (1 to 20 octets,
non-zero), `revoke(serial, revokedAt[, reason])` (`Instant`) (serial magnitude 1 to 20 octets, non-zero, listed at
most once, at most 1024 entries), then `signEdDsa(issuer, key)`, `signEcdsa(issuer, key, digest)`
or `signRsaPss(issuer, key, digest)` / `signRsaPkcs1(issuer, key, digest)` (SHA-224/256/384/512).

The issuer certificate and private key are explicit. Signing refuses a key not matching the issuer
certificate (`CryptoKeyMismatchException`) and an issuer that is not a CA, lacks `cRLSign` when it
has `keyUsage`, or has an empty subject (`CryptoInvalidInputException`). The output is a v2 CRL with
non-critical `authorityKeyIdentifier` and `cRLNumber`, and a `reasonCode` entry extension only when
a reason is given.

## Reasons

`X509CrlReason`: `Unspecified`, `KeyCompromise`, `CaCompromise`, `AffiliationChanged`,
`Superseded`, `CessationOfOperation`, `CertificateHold`, `PrivilegeWithdrawn`, `AaCompromise`.
Code 7 is invalid; code 8 (`removeFromCRL`) is delta-only and fails closed.

## Limitations

No delta CRLs, indirect CRLs, issuing distribution points, partitioned CRLs, CRL distribution
point matching, OCSP, issuer-certificate validity or path validation, or revocation policy.
