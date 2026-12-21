# X.509 certificate parsing, inspection, creation and requests

`k::crypto` provides immutable X.509 (RFC 5280) certificate parsing and
inspection, and v3 certificate creation (see [Creating certificates](#creating-certificates)) and PKCS#10 certification
requests (see [Certification requests](#certification-requests)).
Parsing must not be used as signature verification, validity checking against a
clock, revocation checking, name checking or chain validation, and it makes no
trust decision. A successfully loaded certificate is structurally well-formed,
nothing more. Explicit signature and direct-issuer checks are available separately
(see [Signature and direct issuer checks](#signature-and-direct-issuer-checks)); they
are not trust or chain validation either.

## Dates

Every public certificate date and evaluation input is a `k::time::Instant`
(`k::time::Duration` for spans); no API takes or returns epoch numbers. Instants live on
the continuous timeline, which counts inserted leap seconds, so a certificate time read as
POSIX second `S` is `Instant::fromPosixTimestamp(PosixTimestamp::ofSeconds(S))`, not
`Instant::ofEpochSecond(S)` (they differ by the number of leap seconds inserted since 1972).

- **Reading.** Certificate times are whole UTC seconds without a second 60, so
  `notBefore()` and `notAfter()` always have a zero nanosecond adjustment.
- **Comparison.** `coversTime(at)` and the direct checks compare instants exactly:
  `notAfter + 1 ns` and `notBefore - 1 ns` are outside the period, a fraction of a second
  after `notAfter` is outside it, and an inserted leap second (`23:59:60`) after a
  `23:59:59` `notAfter` is outside it. Nothing is truncated or rounded.
- **Encoding.** `X509CertificateBuilder::validity(notBefore, notAfter)` refuses, with
  `CryptoInvalidInputException`, an instant that has a fraction of a second or that is an
  inserted leap second (it is neither truncated, rounded nor folded into 23:59:59), and a
  `notAfter` before `notBefore`. A refused call leaves the previous validity unchanged.
  Years outside 0001-9999 are refused when the certificate is built.
- **Leap-second table.** Conversions use the runtime leap-second table in both directions.

## Loading

```k
X509Certificate::load(data: const unsigned byte[]) : X509Certificate!
X509Certificate::load(data, encoding: CryptoEncoding, policy: CryptoLoadPolicy)
```

- Exactly one certificate per input: strict DER, or a single PEM block with the
  label `CERTIFICATE`. `CryptoEncoding::Auto` selects PEM when the first
  non-whitespace character is `-`. `Der` and `Pem` force the encoding; other
  values throw `CryptoInvalidInputException`.
- The exact DER is retained and every accessor is a view of it. `der()`
  returns the loaded bytes, `pem()` re-armors them (64-column lines), and
  `tbsDer()` returns the signed `TBSCertificate`.
- `CryptoLoadPolicy` bounds the input size, decoded size and ASN.1 depth
  (defaults: 1 MiB, 1 MiB, 16). Exceeded limits throw `CryptoLimitException`.
- Input must be rejected with `CryptoMalformedInputException` when it has:
  trailing data, BER/indefinite or non-minimal lengths, multi-byte tags,
  truncation, several PEM blocks, encapsulated PEM headers, an explicit
  version 1, a version above 3, a non-minimal or empty serial number, unique IDs
  below version 2, extensions below version 3, an empty extension list, a
  non-canonical boolean or explicit-`FALSE` criticality, a non-zero signature
  unused-bits octet, or times that are not `Z`-terminated UTCTime/GeneralizedTime
  of exact length. A serial number over 64 octets throws `CryptoLimitException`;
  a PEM block with another label throws `CryptoUnsupportedException`.
- At most 1024 extensions, name items, general names or OIDs are accepted per
  structure.

## PEM certificate bundles

```k
X509CertificateBundle::load(data: const unsigned byte[]) : X509CertificateBundle!
X509CertificateBundle::load(data, policy: CryptoLoadPolicy)
X509CertificateBundle::create() / create(policy)   // empty, for export
bundle.size() : unsigned int
bundle.at(index: unsigned int) : X509Certificate!  // new independent owner
bundle.add(certificate: const X509Certificate&) : X509CertificateBundle&
bundle.pem() : unsigned byte[]!                    // canonical PEM, in order
```

A bundle is an ordered list, not a chain and not a trust store. Loading and exporting
perform no signature, name, validity, ordering, duplicate or trust check; order and
duplicates are preserved exactly. Validating a chain remains the explicit job of the
caller (see the direct checks below).

- Input is PEM only (DER and `CryptoEncoding` are not accepted). It must consist of
  one or more `CERTIFICATE` blocks separated only by whitespace (LF or CRLF); every
  block is loaded with `X509Certificate::load(block, Pem, policy)`, so each block is
  as strict as a single certificate. The first failing block rejects the whole bundle;
  nothing is skipped or partially returned.
- `CryptoMalformedInputException`: empty or whitespace-only input, text outside a
  block, an unterminated or nested block, or a malformed certificate.
  `CryptoUnsupportedException`: a block with another label (private key, CRL,
  `TRUSTED CERTIFICATE`, ...); mixed bundles are refused, never filtered.
  `CryptoLimitException`: input above `maxInput` (1 MiB by default) or more than
  `maxEntries` blocks (64 by default; `CryptoLoadPolicy::withMaxEntries`), also
  applied by `add`, which then leaves the bundle unchanged. On load, `maxInput` bounds
  the input text only: the canonical text kept by the bundle may be slightly larger
  (long base64 lines are re-wrapped) and `at` still works on it. `add` bounds the
  canonical export text by `maxInput`.
- `pem()` concatenates the canonical `X509Certificate::pem()` text of each
  certificate in order; an empty bundle throws `CryptoInvalidInputException`, as does
  an out-of-range `at`. `X509Certificate::load` keeps rejecting multi-block input.

## Certificate accessors

| Accessor | Result |
|---|---|
| `version()` | 1, 2 or 3 |
| `serialNumber()`, `serialNumberIsNegative()` | Raw INTEGER content octets (two's complement) |
| `signatureAlgorithmOid/Name/Der()` | Dotted OID, short name (empty if unknown), exact `AlgorithmIdentifier` |
| `signatureAlgorithmsMatch()` | TBS and outer algorithm identifiers are byte-identical |
| `signature()` | BIT STRING octets (the zero unused-bits octet is omitted) |
| `issuerDer()`, `subjectDer()`, `issuer()`, `subject()` | Exact Name DER, or an `X509Name` |
| `notBefore()`, `notAfter()` | `k::time::Instant` (see [Dates](#dates)) |
| `notBeforeText()`, `notAfterText()` | The encoded time text |
| `coversTime(at)` | `notBefore <= at <= notAfter` on `k::time::Instant`, exactly (nanosecond precision); the caller supplies the instant |
| `subjectPublicKeyInfoDer()`, `publicKeyAlgorithmOid()` | Exact SPKI, key algorithm OID |
| `publicKey()` | New `PublicKey` owner; unsupported key types throw `CryptoUnsupportedException` |
| `hasIssuerUniqueId()`, `issuerUniqueId()`, `hasSubjectUniqueId()`, `subjectUniqueId()` | BIT STRING content including the unused-bits octet |
| `sameEncodingAs(other)` | Byte-for-byte DER equality |

Certificates are immutable, non-copyable owners; the destructor releases the
native handle.

## Names

`X509Name` keeps the exact DER of a Name. Access is by RDN index and attribute
index in encoding order, so multi-valued RDNs and unknown attribute types stay
visible: `rdnCount()`, `attributeCount(rdn)`, `attributeOid/Tag/Value/Text`,
`toRfc4514()`, `hasAttribute(oid)`, `firstAttributeText(oid)`,
`sameEncodingAs`. `attributeValue` is the raw content; `attributeText` decodes
UTF8String, PrintableString, IA5String, VisibleString, NumericString, BMPString
and UniversalString. Invalid encodings and embedded NUL are malformed input;
other types, including TeletexString, throw `CryptoUnsupportedException`.
`X509Name::parse(der)` validates a standalone Name. `sameEncodingAs` is byte
equality of the retained DER.

### Name comparison

`compare(other)` returns `X509NameMatch` (`Match`, `NoMatch`, `Unsupported`);
`matches(other)` returns a bool and throws `CryptoUnsupportedException` for
`Unsupported`. `Unsupported` means equality is undecided and must be treated as
not equal; it never means equal. Following RFC 5280 section 7.1:

- Byte-identical Names match, with or without ICU.
- RDNs are compared by position; the attributes of an RDN as an unordered set, paired
  by attribute type. A different RDN count, attribute type set, or value after
  preparation is `NoMatch`.
- Implemented rules, applied after RFC 4518 preparation (the ICU
  `USPREP_RFC4518_LDAP_CI` profile performs Map, case folding, NFKC and Prohibit; insignificant
  space handling of section 2.6.1 is implemented by libk): caseIgnoreMatch for
  commonName, surname, serialNumber, countryName, localityName, stateOrProvinceName,
  streetAddress, organizationName, organizationalUnitName, title, name, givenName,
  initials, generationQualifier, dnQualifier and pseudonym (UTF8String, PrintableString,
  BMPString, UniversalString; string types may differ); caseIgnoreIA5Match for
  domainComponent and emailAddress (IA5String only).
- `Unsupported` also covers: attribute types without an implemented rule whose encodings
  differ, other value types (TeletexString, NumericString, ...), values with prohibited or
  unassigned code points, and builds or hosts without ICU for any non-identical value.
  Malformed values throw `CryptoMalformedInputException`.
- Linkage callers (direct checks, CRL, OCSP, builder) use this comparison and fail closed:
  `NoMatch` is a mismatch (`CryptoInvalidInputException` for CRL and OCSP), `Unsupported`
  throws `CryptoUnsupportedException` (CRL, OCSP) or counts as not self-issued (direct checks,
  builder path length). No trust or policy decision is added.
- `X509Name::isStringMatchingAvailable()` reports whether the ICU profile is usable.

ICU is optional at build time (`KLANG_HAVE_ICU`); `libk.crypto` then links `icuuc`,
`icui18n` and `icudata`. Compatibility of the ICU Unicode data version and of the
`USPREP_RFC4518_LDAP_CI` profile with RFC 4518 was reviewed against ICU 74.2 sources
(`release-74-2` `usprep.cpp` and `data/sprep/rfc4518ci.txt`): ICU restricts NFKC to characters of
age 3.2 or earlier but normalizes with its current data, the unassigned (Table A.1), C.3, C.4, C.5
and C.8 data and the section 2.2 mappings are present, and the profile does not prohibit U+FFFD,
which libk therefore rejects itself (`Unsupported`). Because the current data differs from Unicode
3.2 for U+2F868, U+2F874, U+2F91F, U+2F95F and U+2F9BF (Corrigendum 4), libk applies their Unicode
3.2 decompositions (U+2136A, U+5F33, U+43AB, U+7AAE, U+4D57) before ICU. The source data lists
U+200E, U+200F, U+202A-U+202E and U+206A-U+206F as both mapped to nothing and prohibited; the
`[x509-name]` builder case checks that all of them are mapped to nothing. Other ICU versions and
data builds are not tested, and full conformance of the ICU profile data is not proven. Rules such as numericString, telephoneNumber and caseExact matching, and
substring or ordering rules, are not implemented.

## Extensions

Extensions are listed in encoding order and always available raw:
`extensionCount()`, `extensionOid(i)`, `extensionIsCritical(i)`,
`extensionValue(i)` (the `extnValue` content), `extensionDer(i)`,
`indexOfExtension(oid)`. Unknown and duplicated extensions are preserved; a
lookup by OID matching several extensions throws
`CryptoMalformedInputException`. Criticality is reported; no policy is applied
to unknown critical extensions.

Typed decoders each have a `hasX()` test; the getter throws
`CryptoInvalidInputException` when the extension is absent:
`basicConstraints()` (`X509BasicConstraints`), `keyUsage()` (`X509KeyUsage`, bit
`i` is the RFC bit `i`), `extendedKeyUsageCount/Oid`, `subjectKeyIdentifier()`,
`authorityKeyIdentifier()` (`X509AuthorityKeyIdentifier`), `subjectAltNames()`
and `issuerAltNames()` (`X509GeneralNames`). Authority and subject information
access also have [typed decoders and builders](crypto-x509-info-access.md), as
do [CRL distribution points and freshest CRL](crypto-x509-crl-distribution-points.md).
The [certificate policy extensions](crypto-x509-certificate-policies.md) and
[name constraints](crypto-x509-name-constraints.md) are also typed. Other
extensions remain available raw.

`X509GeneralNames` provides `size()`, `type(i)` (`X509GeneralNameType`, ordinal
equal to the tag number), raw `value(i)`, `text(i)` (RFC 822, DNS, URI, IP,
registered ID, directory name) and `directoryName(i)`.

## Creating certificates

`X509NameBuilder`, `X509GeneralNamesBuilder` and `X509CertificateBuilder` build
DER structures and return the same immutable types the parser produces
(`X509Name`, `X509GeneralNames`, `X509Certificate`). Setters return the builder
for chaining and throw `CryptoInvalidInputException` for refused values;
builders are non-copyable. The signed certificate is re-parsed through
`X509Certificate::load` before it is returned.

**Names.** `add(oid, text)` starts a new RDN; `addToCurrentRdn` makes the last
RDN multi-valued (a DER SET OF sorted by encoding). `country`, `organization`,
`organizationalUnit` and `commonName` are shortcuts. Text is UTF8String, except
countryName (exactly 2 characters), serialNumber and dnQualifier
(PrintableString) and domainComponent (IA5String); values the string type
cannot represent and empty values are refused. `addRaw` /
`addRawToCurrentRdn` take an explicit string tag and raw content octets without
transcoding. `build()` may return the empty Name.

**General names.** `addDns`, `addEmail`, `addUri` (non-empty ASCII), `addIp`
(IPv4/IPv6 text), `addIpOctets` (4 or 16 octets), `addRegisteredId`,
`addDirectoryName` and `addOtherName`; `build()` requires one entry.

**Certificates.** Configure `subject`, `validity(notBefore, notAfter)` (`k::time::Instant`
values; UTCTime for 1950-2049, otherwise GeneralizedTime), `subjectPublicKey`,
`certificateAuthority([pathLength])` or `endEntity`, `keyUsage`,
`addExtendedKeyUsage`, `subjectKeyIdentifier(bool)`, `subjectAltNames`,
`issuerAltNames` and opaque `addExtension(oid, critical, value)`, then sign.

| Signing | Methods |
|---|---|
| Self-signed | `selfSignEdDsa(key)`, `selfSignEcdsa(key, digest)`, `selfSignRsaPss(key, digest)`, `selfSignRsaPkcs1(key, digest)` |
| Issued by a CA certificate | `signEdDsa(issuer, key)`, `signEcdsa(issuer, key, digest)`, `signRsaPss(issuer, key, digest)`, `signRsaPkcs1(issuer, key, digest)` |

Algorithms: Ed25519, Ed448, ECDSA with SHA-224/256/384/512 and RSASSA-PSS with
SHA-224/256/384/512 (MGF1 with the same digest, salt length equal to the digest
size, parameters encoded explicitly) or RSASSA-PKCS1-v1_5 with SHA-224/256/384/512
(`sha*WithRSAEncryption` OID with explicit NULL parameters). Other digests, including
SHA-1, throw `CryptoUnsupportedException`. The same algorithms apply to CRLs.

Signing overloads can obtain a serial synchronously from an
[`X509SerialAllocator`](crypto-x509-issuance.md#serial-allocation).

Defaults and checks:

- The serial is 158 random bits (20 octets, positive, never zero) unless
  `serial(magnitude)` gives 1 to 20 non-zero octets.
- A subjectKeyIdentifier (SHA-1 of the key bits) is added unless disabled;
  issued certificates carry an authorityKeyIdentifier with the issuer key id
  only.
- CA certificates get a critical basicConstraints. keyUsage is critical, never
  empty, and contains keyCertSign exactly for CA certificates.
- An empty subject requires a critical subjectAltName.
- The signing key must match the subject key (self-signed; an explicit
  `subjectPublicKey` must equal it) or the issuer certificate key, otherwise
  `CryptoKeyMismatchException`. An issuer must carry basicConstraints cA,
  keyCertSign when it has keyUsage, and a pathLenConstraint of 0 forbids CA
  subjects. Issuing requires an explicit `subjectPublicKey`.
- Extensions are never duplicated; opaque extensions cannot reuse the OIDs the
  builder manages (basicConstraints, keyUsage, extendedKeyUsage, SKI, AKI,
  subjectAltName, issuerAltName).

Creation does not validate chains, compare issuer and subject validity
periods, consult a clock, or enforce name constraints or policies.
`X509KeyUsage::none()` and `with(bit)` build the keyUsage value.

## Certification requests

`X509CertificateRequest` (RFC 2986) is an immutable, parsed PKCS#10 request.
`load(bytes)` / `load(bytes, encoding, policy)` accept one strict DER request or one PEM
block labelled `CERTIFICATE REQUEST` (or `NEW CERTIFICATE REQUEST`); another label throws
`CryptoUnsupportedException`. Version 0 is the only version, and the subject, key info,
attributes and the extensionRequest are validated. More than one extensionRequest
attribute, or a duplicated requested extension, is `CryptoMalformedInputException`.

Accessors: `der()`, `pem()`, `infoDer()`, `subject()`/`subjectDer()`,
`subjectPublicKeyInfoDer()`, `publicKey()`, `signatureAlgorithmOid()`/`Der()`,
`signature()`, raw attributes (`attributeCount/Oid/Values`) and the requested extensions
(`requestedExtensionCount/Oid/IsCritical/Value/Der`, `indexOfRequestedExtension`, and typed
`requestedBasicConstraints`, `requestedKeyUsage`, `requestedExtendedKeyUsage*`,
`requestedSubjectAltNames`).

`verifySignature()` checks the signature over the CertificationRequestInfo with the key the
request carries and returns `false` for a wrong signature. It is a proof of possession of
that key, nothing more: it neither identifies the requester nor approves anything requested.

`X509CertificateRequestBuilder` sets `subject`, `certificateAuthority` / `endEntity`,
`keyUsage`, `addExtendedKeyUsage`, `subjectAltNames` and opaque `addExtension`, then signs
with `signEdDsa(key)`, `signEcdsa(key, digest)` or `signRsaPss(key, digest)` (the algorithm
encodings of the certificate builder). The signing key is the requested subject key. The
request is loaded back and verified before it is returned; an empty subject requires a
subjectAltName, and the typed extension OIDs cannot be added as opaque extensions.

### Issuing from a request

`X509CertificateBuilder::fromRequest(request, policy)` takes the key of a request whose
signature verifies (`CryptoAuthenticationException` otherwise). Requested data is never
trusted: with a default `X509CertificateRequestPolicy` nothing but the key is used, and
every request for anything else is refused with `CryptoInvalidInputException`:

| Requested | Granted only when the policy |
|-----------|------------------------------|
| subject | `copySubject(true)` |
| subjectAltName entries | `allowSubjectAltName(kind)` for each entry kind |
| basicConstraints cA | `allowCertificateAuthority(maxPathLength)` or `allowCertificateAuthorityWithoutPathLimit()`; a longer path is refused, an absent one is capped to the maximum |
| keyUsage | every bit is in `allowKeyUsage(bit)` |
| extendedKeyUsage | every purpose is in `allowExtendedKeyUsage(oid)` |
| other extension | `allowExtension(oid)`; copied unchanged with its criticality |

Requested subjectKeyIdentifier, authorityKeyIdentifier and issuerAltName are always refused
(the builder computes its own), as are reserved OIDs in `allowExtension`. Validation is
two-pass: a refusal leaves the builder unchanged. Other request attributes (for example
challengePassword) are ignored. Signing still applies every builder rule: the signing key
must match the issuer (`CryptoKeyMismatchException`), the issuer must be a CA with
keyCertSign and a path length allowing the subject, a CA subject needs keyCertSign, and an
empty subject needs a critical subjectAltName. The subject, validity and serial remain the
caller's choice (set the subject yourself unless `copySubject` is granted).

An optional synchronous
[`X509CertificateRequestApproval`](crypto-x509-issuance.md#certification-request-approval)
can deny a request after these checks and before the builder is changed.

Requests can also be signed with RSASSA-PKCS1-v1_5 and SHA-224/256/384/512
(`signRsaPkcs1(key, digest)`, same encoding as certificates).

Limitations: no SHA-1 request creation (a loaded request is verified by
OpenSSL, which may accept more algorithms than the builder produces); only the
extensionRequest attribute is interpreted; no trust, chain or subject-name policy beyond
the table above.

## Signature and direct issuer checks

Provided by `src/x509_verify.k` and `X509Certificate`. **This is not certificate
path validation and makes no trust decision**: no trust store, no chain building, no
revocation (see [direct complete CRLs](crypto-x509-crl.md) and [offline OCSP checks](crypto-x509-ocsp.md) for explicit revocation checks), no implicit clock, no network access.

### Bare signature verification

`cert.verifySignature(issuerSpkiDer)` and `cert.verifySignatureBy(issuer)` return
`X509SignatureStatus` (`Valid`, `Invalid`, `Unsupported`). They check only that the
signature was made by the given key over the certificate's TBS bytes (OpenSSL
`X509_verify`). `Valid` says nothing about the issuer, validity period or names.
A malformed certificate or key throws `CryptoException`.

### Direct checks

`X509DirectCheckPolicy::atTime(at)` creates a policy; the evaluation time (a
`k::time::Instant`, for example from `SystemClock`) is mandatory and never defaulted. Optional requirements:
`expectDnsName(name)`, `expectInternationalizedDnsName(name)`, `expectIpAddress(text)`, `requirePurpose(X509Purpose)`, and
`clearSignatureAlgorithms()` / `allowSignatureAlgorithm(X509SignatureAlgorithm)` to
restrict algorithms (all 14 supported algorithms are allowed by default); RSASSA-PKCS1-v1_5 (`RsaSha224`..`RsaSha512`) and RSASSA-PSS are distinct entries, so allowing one never allows the other.

`X509DirectCheckResult::evaluate(subject, issuer, policy)` evaluates a candidate
issuer for a subject and records one `X509CheckStatus` (`NotChecked`, `Passed`,
`Failed`) per `X509DirectCheck`, readable with `status(check)`. `hasFailures()` and
`satisfiesPolicy()` summarise it; `satisfiesPolicy()` is true only when every
mandatory check plus every requested check (Identity, Purpose) passed. `NotChecked` is
never a success. Local failures are recorded, never thrown, and any internal error
fails the check (fail closed).

| Check | Passes when |
|---|---|
| SignatureAlgorithm | The outer and TBS algorithms are identical, canonically encoded, supported and allowed by the policy (SHA-1/MD5 are not representable). |
| Signature | The issuer key verifies the signature (only evaluated if the algorithm passed). |
| SubjectValidity / IssuerValidity | The evaluation instant lies within notBefore..notAfter (inclusive, exact comparison) of each certificate. |
| IssuerName | The issuer Name is non-empty and `compare`s as `Match` to the subject's issuer field (undecided counts as failure). |
| IssuerKeyIdentifier | AKI keyIdentifier/serial agree with the issuer's SKI/serial where both sides carry them. |
| IssuerCa | The issuer is v3 with basicConstraints cA=true. |
| IssuerKeyUsage | The issuer has no keyUsage, or it includes keyCertSign. |
| IssuerPathLength | pathLenConstraint 0 does not cover a non-self-issued CA subject (self-issued uses `compare`; undecided counts as not self-issued). |
| Extensions | Every critical extension of both certificates is processed (basicConstraints, keyUsage, extendedKeyUsage, subjectAltName, SKI, AKI), decodes, and appears once. Any other critical extension fails. A critical extendedKeyUsage on either certificate also fails unless a purpose is requested, since nothing else would enforce it. |
| Identity | (requested only) The DNS name matches a subjectAltName dNSName, or the IP equals an iPAddress entry. The Common Name is never used. |
| Purpose | (requested only) The extendedKeyUsage of both the subject and the issuer (when present) contains the purpose or anyExtendedKeyUsage, and the subject keyUsage (when present) allows it. |

DNS matching is case-insensitive; a wildcard is accepted only as the whole leftmost
label (`*.example.org`), matching exactly one non-empty label and requiring at least
two labels after it.

`expectDnsName` is unchanged: ASCII text only (letters, digits, `-`, `_`, `.`), never
converted, so a U-label host is refused with `CryptoInvalidInputException`.
`expectInternationalizedDnsName(name)` is the opt-in variant. It accepts a U-label,
A-label or mixed host name, converts it with `X509DnsName::toAscii`, and then matches
exactly as above. Presented dNSName values are never transcoded or normalized: a
certificate must carry A-labels, so raw UTF-8 or a U-label never matches. A matching
presented name must also be a canonical A-label name (each `xn--` label decodes to a valid
U-label and re-encodes to the same text). The wildcard rule is unchanged and a wildcard
host is refused. A refused name (`CryptoMalformedInputException`,
`CryptoLimitException`, `CryptoUnsupportedException`) leaves the policy unchanged;
a later `expectDnsName` replaces the internationalized requirement. Underscores are
refused by the internationalized path (STD3 rules). This adds no trust, policy or network
decision.

### Internationalized DNS names

`X509DnsName` is a stateless text conversion (no certificate involved):
`toAscii(name)` returns the lowercase A-label form of a U-label, A-label or mixed name,
`toUnicode(name)` the NFC lowercase U-label form, `isValidAscii(name)` whether an ASCII
name is a canonical A-label name, and `isAvailable()` whether conversion is usable.

Profile: Unicode UTS #46 non-transitional processing as implemented by ICU
(`UIDNA_NONTRANSITIONAL_TO_ASCII`/`_TO_UNICODE`, `UIDNA_USE_STD3_RULES`,
`UIDNA_CHECK_BIDI`, `UIDNA_CHECK_CONTEXTJ`; unassigned code points refused), so `faß.de`
becomes `xn--fa-hia.de`, and mapping covers case, NFC and the ideographic full stop.
Any ICU error refuses the whole name (`CryptoMalformedInputException`): empty name or
label, root label (trailing dot), wildcard, hyphen violations, forbidden or unassigned code
points, bidi or ContextJ violations, invalid or non-canonical `xn--` labels, labels over 63
or names over 253 octets in A-label form, NUL and invalid UTF-8. Input over 1024 UTF-8
bytes gives `CryptoLimitException`.

Without ICU (`KLANG_HAVE_ICU` off, optional at build time; same ICU build flags as Name
comparison) every call throws `CryptoUnsupportedException` and `isAvailable()` is false:
there is no ASCII-only fallback or approximation, and `expectDnsName` keeps working. The
result depends on the Unicode version of the ICU in use.

Limitations: name constraints, certificate policies and RSA minimum key size are not
evaluated; Name comparison is used for issuer/subject linkage in the direct checks, direct CRL verification and lookup, local OCSP issuer checks and the builder self-issued path-length decision, but not for DER hashing (OCSP CertID), key identifiers or `sameEncodingAs`; a non-critical issuer
extendedKeyUsage is enforced only when a purpose is requested; a critical subjectAltName
is only validated, not enforced, unless a name is requested.

## Limitations

Not provided: chain building and path validation, trust stores, revocation
beyond [direct complete CRLs](crypto-x509-crl.md) and
[offline OCSP checks](crypto-x509-ocsp.md) (delta and indirect CRLs, OCSP
transport, delegated responders and response issuance), SCEP/EST/ACME
enrollment, SHA-1/SHA-3 signature algorithms, PKCS#12
certificate bags, fingerprints (hash
`der()` instead), IDNA/internationalized DNS-name processing and Name matching rules other than those listed under Name comparison.

See also [serialization](crypto-serialization.md) and the [crypto reference](crypto.md).
