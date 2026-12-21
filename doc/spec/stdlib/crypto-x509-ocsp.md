# X.509 basic offline OCSP (issuer-signed responses)

Module `k::crypto`.

This page specifies RFC 6960 *basic* OCSP, handled as a local check: building and parsing
requests, parsing responses and verifying responses signed by the issuing CA itself. Producing
(signing) responses is out of scope. Everything else must be
refused (see [Unsupported](#unsupported)).

## Non-claims

* No trust decision. Loading or verifying a response does not trust the issuer certificate,
  validate its chain or its validity period, or build any path.
* No network. Responders are never contacted; AIA OCSP URLs are not read.
* No system trust store and no implicit I/O. The instant is always supplied by the caller as a
  `k::time::Instant`; the library never reads a clock.
* The nonce is caller-supplied; the library never generates random data.
* "Good" means only "this verified, fresh response from the issuer says good".

## Requests: `X509OcspRequest`

* `load(data)` / `load(data, policy)` accepts one strict DER `OCSPRequest` (no PEM) with exactly
  one request entry and a supported CertID hash (SHA-1, SHA-256, SHA-384, SHA-512).
* `build(certificate, issuer[, digest[, nonce]])` builds an unsigned request. The default digest
  is SHA-256. The nonce is optional; when present it must be 1 to 32 octets (RFC 8954). The
  certificate must be issued by `issuer`, and `issuer` must be a CA. "Issued by" means the issuer
  DN matches the issuer's subject DN under `X509Name::compare` (an undecidable comparison throws `CryptoUnsupportedException`), and the certificate signature verifies with the
  issuer public key (else `CryptoAuthenticationException`, or `CryptoUnsupportedException` for an
  unsupported algorithm or key). That signature check is the only proof of issuance: it does not
  evaluate validity periods, chains, revocation or trust.
* Accessors: `der`, `sameEncodingAs`, `semantics`, `isSupported`, `certIdDer`, `digest`,
  `issuerNameHash`, `issuerKeyHash`, `serialNumber`, `hasNonce`/`nonce`, `isSigned`,
  `matches(certificate, issuer)` and `isIssuedBy(issuer)`.
* An `optionalSignature` loads (`isSigned`) but is never checked.

## Responses: `X509OcspResponse`

`load` accepts one strict DER `OCSPResponse`. A loaded response is **unverified**. Accessors:
`der`, `sameEncodingAs`, `status`, `isSuccessful`, `semantics`, `producedAt`, `thisUpdate`,
`hasNextUpdate`/`nextUpdate`, `certificateStatus`, `revocationTime`,
`hasRevocationReason`/`revocationReason`, `hasNonce`/`nonce`, `responderIsKeyHash`/`responderId`,
`certIdDer`, `signatureAlgorithmDer`, `signature`, `embeddedCertificateCount`, `matches`,
`isRespondedBy(issuer)` and `verifySignature(issuer)`. `producedAt`, `thisUpdate`, `nextUpdate` and
`revocationTime` are `k::time::Instant` values converted from the encoded GeneralizedTime (`Z`
form, whole seconds, no fractions) as POSIX seconds, so they carry no sub-second part; a
leap-second or sub-second encoding is refused. Embedded certificates are counted and otherwise ignored.

Supported signature algorithms: EdDSA, ECDSA with SHA-2, RSA PKCS#1 v1.5 with SHA-2 and RSA-PSS
with SHA-2.

## Verification: `X509OcspVerifiedResponse::verify`

`verify(response, certificate, issuer, policy)` checks, in this order, failing at the first:

1. the response status is `Successful` (else `CryptoStateException`);
2. the semantics are supported (else `CryptoUnsupportedException`);
3. `certificate` is issued by `issuer`, which is a CA: issuer DN matching the issuer subject (`X509Name::compare`), non-negative serial
   (else `CryptoInvalidInputException`), then the certificate signature verifies with the issuer public
   key (else `CryptoAuthenticationException`, or `CryptoUnsupportedException` for an unsupported
   algorithm or key). No validity period, chain, revocation or trust is evaluated;
4. the responder ID names `issuer`, by subject name or SHA-1 of its key (else
   `CryptoUnsupportedException`);
5. the signature verifies with the issuer public key (else `CryptoAuthenticationException`);
6. the CertID matches `certificate` and `issuer` (else `CryptoInvalidInputException`);
7. the nonce policy holds (else `CryptoAuthenticationException`);
8. the response is fresh (else `CryptoStateException`).

`X509OcspVerifyPolicy::atTime(instant)` supplies the evaluation `k::time::Instant`;
`skew(duration)` and `maxAge(duration)` take non-negative `k::time::Duration` values and are
optional (negative durations are `CryptoInvalidInputException`). `requireNonce(n)` requires the response to echo `n`; `acceptNonce(n)`
accepts a missing nonce but refuses a different one; the default (`Ignore`) does not examine the
nonce. Nonces are 1 to 32 octets.

Freshness is inclusive and nanosecond-precise: `at + skew >= thisUpdate`,
`at - skew <= nextUpdate`, `at + skew >= producedAt` (a response produced in the future is
refused) and, when set, `at <= thisUpdate + maxAge + skew`. If forming any bound overflows the
time range, verification fails closed with `CryptoStateException`; it never wraps or saturates.
A response without `nextUpdate` is never fresh.

The result exposes `certificateStatus` (`Good`, `Revoked`, `Unknown`), `isGood`, `isRevoked`,
`isUnknown`, `revocationTime`, `hasRevocationReason`/`revocationReason`, `producedAt`,
`thisUpdate`, `nextUpdate` (all `k::time::Instant`), `hasNonce` and `response`. `response()`
reloads an independent copy under the same `CryptoLoadPolicy` the response was loaded with (a
response loaded with a nondefault policy, see `X509OcspResponse::loadPolicy`, keeps it).

```k
request: X509OcspRequest! = X509OcspRequest::build(leaf, issuer, X509OcspDigest::Sha256, nonce);
// ... exchange request and response bytes by caller-owned means ...
response: X509OcspResponse! = X509OcspResponse::load(responseDer);
policy: X509OcspVerifyPolicy! = X509OcspVerifyPolicy::atTime(now); // now: k::time::Instant
policy.requireNonce(nonce);
verified: X509OcspVerifiedResponse! = X509OcspVerifiedResponse::verify(response, leaf, issuer, policy);
if (verified.isRevoked()) { /* caller decision */ }
```

A response signed by a delegated responder fails with `CryptoUnsupportedException`.

## Unsupported

Response issuance is not provided. Refused with `CryptoUnsupportedException`: delegated responders (responder ID naming another
entity), critical extensions other than the nonce, several `SingleResponse` entries, several
request entries, unsupported CertID hashes and unsupported signature algorithms. Signed-request
signatures are not validated.

## Errors and limits

Input sizes follow `CryptoLoadPolicy`. Malformed or non-strict DER is `CryptoMalformedInputException`;
invalid arguments are `CryptoInvalidInputException`; a key not matching the signature algorithm is
`CryptoKeyMismatchException`; resource limits are `CryptoLimitException`. Serial numbers are at
most 20 octets.
