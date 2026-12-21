# X.509 certificate policy extensions

`k::crypto` provides typed, lossless access to the policy metadata extensions of RFC 5280
section 4.2.1, and builders for their values:

| Extension | OID | Class |
|---|---|---|
| certificatePolicies | `2.5.29.32` | `X509CertificatePolicies` |
| policyMappings | `2.5.29.33` | `X509PolicyMappings` |
| policyConstraints | `2.5.29.36` | `X509PolicyConstraints` |
| inhibitAnyPolicy | `2.5.29.54` | `X509InhibitAnyPolicy` |

This is a decoding and encoding aid only. It is **not** certification path validation: there is no
policy tree, no mapping application, no `requireExplicitPolicy`/`inhibitAnyPolicy` enforcement,
no trust store and no network access. Qualifier content (CPS URIs, user notices) is untrusted data
and must not be fetched blindly. The extensions stay available as raw extensions
(`extensionOid/Value/Der`); no OID is reserved or removed and all four remain usable with
`X509CertificateBuilder::addExtension`.

## Common rules

Each value class is immutable and non-copyable. `parse(der)` takes one extnValue (not the whole
Extension) and keeps its exact octets: `der()` returns them, `sameEncodingAs(other)` compares
them, and every accessor is a view of them, so unknown OIDs and exact DER are preserved.

Parsing is a bounded, strict DER structure check. It throws `CryptoMalformedInputException` for
empty input, trailing data, truncation, indefinite or non-minimal lengths, multi-byte tags,
wrongly typed elements, malformed OBJECT IDENTIFIERs, extra or missing elements, and empty
`SEQUENCE SIZE (1..MAX)` lists. Limits throw `CryptoLimitException`: 1 MiB per value, 1024
policies or mappings, 64 qualifiers per policy, and skip counts above 2^31 - 1.

## `X509CertificatePolicies`

```
CertificatePolicies ::= SEQUENCE SIZE (1..MAX) OF PolicyInformation
PolicyInformation   ::= SEQUENCE { policyIdentifier OID, policyQualifiers SEQUENCE SIZE (1..MAX) OF PolicyQualifierInfo OPTIONAL }
PolicyQualifierInfo ::= SEQUENCE { policyQualifierId OID, qualifier ANY }
```

A qualifier value must be exactly one TLV with a minimally encoded tag (high-tag-number forms
up to five identifier octets included) and a definite minimal length; its content is never
interpreted by the parser, so any qualifier OID (known or not) and the exact value DER are kept.
Duplicate policy OIDs and `anyPolicy` are accepted and exposed as written.

| Accessor | Result |
|---|---|
| `size()`, `der()`, `sameEncodingAs(other)` | Policy count, exact extnValue DER, byte equality |
| `policyDer(i)`, `policyOidDer(i)`, `policyOid(i)` | PolicyInformation SEQUENCE, identifier OID TLV, dotted OID |
| `qualifierCount(i)` | Qualifiers of policy `i` (0 when the optional list is absent) |
| `qualifierDer(i, j)`, `qualifierOid(i, j)`, `qualifierValueDer(i, j)` | Whole qualifier SEQUENCE, dotted qualifier id, exact value TLV |
| `cpsUri(i, j)` | IA5String text of an id-qt-cps (`1.3.6.1.5.5.7.2.1`) qualifier; `CryptoInvalidInputException` otherwise |
| `indexOfPolicy(oid, from)`, `hasPolicy(oid)`, `hasAnyPolicy()` | Lookup (`-1` when absent); `anyPolicy` is `2.5.29.32.0` |

An index out of range throws `CryptoInvalidInputException`. User notice qualifiers
(`1.3.6.1.5.5.7.2.2`) are exposed through `qualifierValueDer`; they are not decoded further.

### `X509CertificatePoliciesBuilder`

Non-copyable; setters return the builder and leave it unchanged when they throw.

- `addPolicy(oid)` starts a policy (any dotted OID, `anyPolicy` included).
- `addQualifier(qualifierOid, valueDer)` appends a qualifier to the latest policy; `valueDer` is
  one complete TLV kept byte for byte (`CryptoInvalidInputException` if it is not, or if no
  policy was started).
- `addCpsQualifier(uri)` appends an id-qt-cps qualifier (IA5String, validated as for URI general
  names); `addUserNoticeText(text)` appends an id-qt-unotice qualifier with only an
  `explicitText` UTF8String (its 200-character RFC limit is not checked).
- `size()` and `build()` (at least one policy). More than 1024 policies or 64 qualifiers per
  policy throw `CryptoLimitException`.

## `X509PolicyMappings` and its builder

```
PolicyMappings ::= SEQUENCE SIZE (1..MAX) OF SEQUENCE { issuerDomainPolicy OID, subjectDomainPolicy OID }
```

Accessors: `size()`, `der()`, `sameEncodingAs`, `mappingDer(i)`, `issuerDomainPolicy(i)`,
`subjectDomainPolicy(i)`, `hasMapping(issuer, subject)`. `X509PolicyMappingsBuilder::add(issuer,
subject)` refuses `anyPolicy` on either side (RFC 5280) with `CryptoInvalidInputException`; the
parser still preserves it. `build()` requires at least one mapping.

## `X509PolicyConstraints` and its builder

```
PolicyConstraints ::= SEQUENCE { requireExplicitPolicy [0] SkipCerts OPTIONAL, inhibitPolicyMapping [1] SkipCerts OPTIONAL }
SkipCerts ::= INTEGER (0..MAX)
```

At least one field is required, in this order, each a minimally encoded non-negative primitive
implicit INTEGER up to 2^31 - 1. Accessors: `hasRequireExplicitPolicy()`,
`requireExplicitPolicy()`, `hasInhibitPolicyMapping()`, `inhibitPolicyMapping()` (the getters
throw `CryptoInvalidInputException` when absent), `der()`, `sameEncodingAs`.
`X509PolicyConstraintsBuilder` has the matching setters (values outside 0..2^31 - 1 throw
`CryptoInvalidInputException`) and `build()` requires at least one field.

## `X509InhibitAnyPolicy`

`inhibitAnyPolicy` is one `SkipCerts` INTEGER: `X509InhibitAnyPolicy::parse(der)`,
`X509InhibitAnyPolicy::of(skipCerts)`, `skipCerts()`, `der()`, `sameEncodingAs`.

## `X509PolicyExtensions`

Static utilities on top of the raw extension API:

- OIDs: `certificatePoliciesOid()`, `policyMappingsOid()`, `policyConstraintsOid()`,
  `inhibitAnyPolicyOid()`, `anyPolicyOid()`, `cpsQualifierOid()`, `userNoticeQualifierOid()`.
- Reading, per extension: `hasXxx(cert)`, `xxx(cert)`, `isXxxCritical(cert)` with `Xxx` in
  `CertificatePolicies`, `PolicyMappings`, `PolicyConstraints`, `InhibitAnyPolicy`. A getter throws
  `CryptoInvalidInputException` when absent and `CryptoMalformedInputException` when the value is
  invalid; a duplicated extension keeps the `indexOfExtension` rule.
- Installing: `addCertificatePolicies`, `addPolicyMappings`, `addPolicyConstraints` and
  `addInhibitAnyPolicy` take an explicit `critical` flag and are exactly
  `builder.addExtension(oid, critical, value.der())`; a second installation is refused by the
  duplicate rule. RFC 5280 recommends non-critical certificatePolicies and critical policyMappings,
  and requires a critical inhibitAnyPolicy; that choice is the caller's and is not enforced.

Certificate loading does not depend on these decoders. The direct checks of `X509DirectCheckResult`
are unchanged: critical policy extensions are still unprocessed critical extensions.

## Examples

```k
policies: X509CertificatePoliciesBuilder;
policies.addPolicy(String("1.3.6.1.4.1.99999.1"));
policies.addCpsQualifier(String("http://cps.example.org"));
policies.addPolicy(String("2.5.29.32.0"));
value: X509CertificatePolicies! = policies.build();
X509PolicyExtensions::addCertificatePolicies(builder, value, false);
skip: X509InhibitAnyPolicy! = X509InhibitAnyPolicy::of(0L);
X509PolicyExtensions::addInhibitAnyPolicy(builder, skip, true);
```

Refused values:

```k
X509InhibitAnyPolicy::of(-1L);                                   // CryptoInvalidInputException
X509PolicyConstraints::parse(derWithNegativeSkipCerts);          // CryptoMalformedInputException
X509PolicyMappings::parse(derWithAThreeOidMapping);              // CryptoMalformedInputException
```

## Limitations

No policy tree, mapping application or constraint enforcement; no qualifier content decoding
beyond CPS URIs; qualifier tags are limited to five identifier octets; no CSR helper (parse
`requestedExtensionValue(i)` directly) and no automatic copying from requests.

See also [X.509 certificates](crypto-x509.md).
