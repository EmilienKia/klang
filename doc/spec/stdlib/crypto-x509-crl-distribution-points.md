# X.509 CRL distribution points and freshest CRL

`k::crypto` provides typed, lossless access to the **cRLDistributionPoints** (`2.5.29.31`) and
**freshestCRL** (`2.5.29.46`) extensions of RFC 5280 sections 4.2.1.13 and 4.2.1.15, and builders
for their values.

This is a decoding and encoding aid only. It does **not** fetch CRLs, resolve or check URIs or
schemes, consult a trust store, validate chains, or decide revocation. Locations are untrusted
data copied from the certificate; callers must not fetch them blindly. Both extensions stay
available as raw extensions (`extensionOid/Value/Der`); no OID is reserved or removed, and both
remain usable with `X509CertificateBuilder::addExtension`.

## Encoding

Both extensions share one syntax:

```
CRLDistributionPoints ::= SEQUENCE SIZE (1..MAX) OF DistributionPoint
DistributionPoint ::= SEQUENCE {
    distributionPoint [0] DistributionPointName OPTIONAL,
    reasons           [1] ReasonFlags OPTIONAL,
    cRLIssuer         [2] GeneralNames OPTIONAL }
DistributionPointName ::= CHOICE {
    fullName                [0] GeneralNames,
    nameRelativeToCRLIssuer [1] RelativeDistinguishedName }
```

RFC 5280 requires both extensions to be non-critical.

## `X509CrlDistributionPoints`

Immutable, non-copyable. `parse(der)` takes one extnValue (not the whole Extension) and keeps its
exact octets: `der()` returns them and every accessor is a view of them, so every GeneralName
alternative (including otherName, x400Address, ediPartyName and unknown inner content) is
preserved unchanged.

Parsing is a bounded, strict DER structure check. `CryptoMalformedInputException` is thrown for:
empty input or empty SEQUENCE, trailing data, truncation, indefinite or non-minimal lengths,
multi-byte tags, a point that is not a SEQUENCE, fields out of order, duplicated or unknown
fields, a `[0]` that does not wrap exactly one `[0]`/`[1]` choice, empty GeneralNames, a
GeneralName that is not a context tag 0 to 8 in its required primitive/constructed form, a
relative name that is not a non-empty set of `SEQUENCE { OID, value }`, reasons that are not a
minimal DER named bit list (empty, longer than two flag octets, unused-bit count above 7, a
trailing all-zero flag octet, or an unused-bit count that differs from the trailing zero bits of the
last octet; `81 02 07 80` is minimal, `81 03 00 80 00` is not), and a
point with neither `distributionPoint` nor `cRLIssuer` (a reasons-only point, forbidden by
RFC 5280). At most 1024 points, 1024 names per name list and 1 MiB are accepted; more throws
`CryptoLimitException`.

| Accessor | Result |
|---|---|
| `size()`, `der()`, `sameEncodingAs(o)` | Count, exact extnValue DER, byte equality |
| `pointDer(i)` | The whole DistributionPoint SEQUENCE |
| `hasDistributionPoint/FullName/RelativeName/Reasons/CrlIssuer(i)` | Field presence |
| `distributionPointNameDer(i)` | The CHOICE TLV as encoded (`[0]` or `[1]`) |
| `fullNameDer(i)`, `fullNames(i)` | fullName as a re-tagged GeneralNames SEQUENCE (original entry octets), or typed `X509GeneralNames` |
| `relativeNameDer(i)` | nameRelativeToCRLIssuer as a re-tagged RDN SET |
| `reasonsDer(i)`, `reasonsMask(i)` | The `[1]` BIT STRING as encoded; mask where named bit n is bit n |
| `crlIssuerElementDer(i)`, `crlIssuerDer(i)`, `crlIssuerNames(i)` | The `[2]` element, re-tagged GeneralNames SEQUENCE, typed names |
| `hasUri()` | Some point has a fullName holding a URI |

Absent parts and out-of-range indexes throw `CryptoInvalidInputException`. Typed access
(`fullNames`, `X509GeneralNames::text`) is evaluated on demand and may throw
`CryptoUnsupportedException`/`CryptoMalformedInputException` for names it cannot decode; the
`*Der` accessors always give the exact bytes. Reason bits beyond the nine named ones (up to bit
15) are preserved in the mask. Reason masks use `X509CrlDistributionPointsExtensions::reason*`
(keyCompromise 2, cACompromise 4, affiliationChanged 8, superseded 16, cessationOfOperation 32,
certificateHold 64, privilegeWithdrawn 128, aACompromise 256).

## Builders

`X509DistributionPointBuilder` (non-copyable, setters return the builder and leave it unchanged
when they throw `CryptoInvalidInputException`): `fullNameDer(namesDer)`, `fullName(names)`,
`fullNameUri(uri)`, `relativeNameDer(rdnSetDer)`, `reasons(mask)` (zero or bits above 15 refused;
minimal DER named bit list), `crlIssuerDer(namesDer)`, `crlIssuer(names)`, and `build()` which
returns the DistributionPoint DER and refuses a point without a name or issuer. Names are given
as complete DER so any GeneralName alternative can be emitted.

`X509CrlDistributionPointsBuilder`: `addPoint(point)`, `addUri(uri)`, `size()`, and `build()`
which requires at least one point and returns the decoded value. More than 1024 points throw
`CryptoLimitException`.

## `X509CrlDistributionPointsExtensions`

OIDs `crlDistributionPointsOid()` and `freshestCrlOid()`. For certificates: `has*`, loaders
(`crlDistributionPoints`, `freshestCrl`; `CryptoInvalidInputException` when absent,
`CryptoMalformedInputException` when invalid or duplicated) and `is*Critical`. For CRLs:
`hasFreshestCrl(crl)` and `freshestCrl(crl)` (delta-CRL locations; duplicates throw
`CryptoMalformedInputException`). Installation: `addCrlDistributionPoints` and `addFreshestCrl`
add a **non-critical** extension through `addExtension`; the builder's duplicate rule applies.

## Unsupported / out of scope

- Fetching, caching, URI/scheme policy, LDAP or HTTP access, delta-CRL processing.
- Revocation decisions and chain or trust validation.
- The issuingDistributionPoint CRL extension (`2.5.29.28`), which has a different syntax.
- Multi-byte (high-tag-number) tags, BER indefinite lengths and non-minimal lengths are refused.
- Inner GeneralName content is checked only structurally; use typed accessors for decoding.
