# X.509 name constraints

`k::crypto` provides typed, lossless access to the **nameConstraints** extension
(`2.5.29.30`, RFC 5280 section 4.2.1.10) and a builder for its value.

This is a decoding and encoding aid. It must not be read as name or chain validation: no
constraint is ever evaluated against a name or a chain, nothing is fetched, no trust store is
consulted and no trust decision is derived. The extension stays available as a raw extension
(`extensionOid/Value/Der`); the OID is not reserved or removed and remains usable with
`X509CertificateBuilder::addExtension`.

## Encoding

```
NameConstraints ::= SEQUENCE {
    permittedSubtrees [0] GeneralSubtrees OPTIONAL,
    excludedSubtrees  [1] GeneralSubtrees OPTIONAL }
GeneralSubtrees ::= SEQUENCE SIZE (1..MAX) OF GeneralSubtree
GeneralSubtree ::= SEQUENCE {
    base    GeneralName,
    minimum [0] BaseDistance DEFAULT 0,
    maximum [1] BaseDistance OPTIONAL }
```

RFC 5280 requires the extension to be critical in conforming CA certificates and at least one
list to be present.

## `X509NameConstraints`

Immutable, non-copyable decoded value. `X509NameConstraints::parse(der)` takes one extnValue (not
the whole Extension) and keeps its exact octets: `der()` returns them and every accessor is a
view of them, so every GeneralName alternative and every bound is preserved unchanged.

Parsing is a bounded, strict DER structure check and throws `CryptoMalformedInputException` for:
empty input, an empty SEQUENCE (no list), trailing data, truncation, indefinite or non-minimal
lengths, multi-byte tags, unknown or duplicated or misordered list tags, an empty list, a
subtree that is not a SEQUENCE or has no base, a base that is not a GeneralName (context tags 0
to 8 with the primitive or constructed form the alternative requires; otherName must start with
an OBJECT IDENTIFIER followed by `[0]`, directoryName must hold one SEQUENCE), a bound that is
empty, negative or non-minimal, an explicit `minimum` of 0 (the DEFAULT, which DER forbids
encoding), and misordered, duplicated or unknown elements after the base. Other GeneralName
content (including empty text, which is a valid constraint, and IP constraints of any length)
is kept as is. At most 1024 subtrees per list and 1 MiB are accepted; larger inputs throw
`CryptoLimitException`.

Subtree accessors take `excluded` (false for permitted, true for excluded) and an index; an index
out of range or an absent list throws `CryptoInvalidInputException`.

| Accessor | Result |
|---|---|
| `der()`, `sameEncodingAs(other)` | Exact extnValue DER, byte equality |
| `hasPermitted()`, `hasExcluded()`, `permittedSize()`, `excludedSize()`, `subtreeCount(excluded)` | List presence and sizes |
| `subtreesDer(excluded)` | The list re-tagged as a GeneralSubtrees SEQUENCE; entries are the original octets |
| `subtreeDer(excluded, i)` | The whole GeneralSubtree SEQUENCE |
| `baseDer`, `baseType`, `baseValue` | The base GeneralName TLV, its `X509GeneralNameType`, its content octets (an IP base is address then mask) |
| `baseNames(excluded, i)` | The base as a one-entry `X509GeneralNames`; text access can throw `CryptoUnsupportedException` or `CryptoMalformedInputException` (for example for an IP address plus mask) while `baseDer`/`baseValue` always work |
| `hasMinimum`, `hasMaximum` | Whether the bound is encoded |
| `minimumDer`, `maximumDer` | The bound TLV as encoded; `CryptoInvalidInputException` when absent |
| `minimum(excluded, i)` | Effective minimum, 0 when absent |
| `maximum(excluded, i)` | Maximum as `unsigned long`; `CryptoInvalidInputException` when absent (unbounded) |

Bounds wider than 64 bits throw `CryptoUnsupportedException` from `minimum`/`maximum`; the raw
`minimumDer`/`maximumDer` still return them.

## `X509NameConstraintsBuilder`

Non-copyable. Every `add*` returns the builder, keeps order within each list and, when it
throws, leaves the builder unchanged (`CryptoInvalidInputException`, or `CryptoLimitException`
beyond 1024 subtrees in a list).

- `addPermitted(baseDer)` / `addExcluded(baseDer)`: any GeneralName as its complete TLV.
- `addPermittedRange` / `addExcludedRange(baseDer, minimum, maximum)` and
  `addPermittedFrom` / `addExcludedFrom(baseDer, minimum)`: bounded subtrees; a minimum of 0 is
  never encoded.
- `addPermittedSubtreeDer` / `addExcludedSubtreeDer(subtreeDer)`: a complete GeneralSubtree,
  validated like a parsed one.
- Typed helpers: `addPermittedDns/Email/Uri(text)`, `addExcludedDns/Email/Uri(text)` (rules of
  `X509GeneralNamesBuilder`) and `addPermittedIp/addExcludedIp(addressAndMask)` taking 8 or 32
  octets.
- `subtreeCount(excluded)` and `build()`; `build()` requires at least one subtree and parses the
  result back.

## `X509NameConstraintsExtensions`

Static utilities over the raw extension API.

- `nameConstraintsOid()`, `hasNameConstraints(cert)`, `nameConstraints(cert)`,
  `isNameConstraintsCritical(cert)`. A getter throws `CryptoInvalidInputException` when the
  extension is absent and `CryptoMalformedInputException` when its value is invalid; a duplicated
  extension keeps the `indexOfExtension` rule.
- `addNameConstraints(builder, constraints)` is `builder.addExtension(oid, true, der)` (critical,
  as RFC 5280 requires); the three-argument overload sets another criticality. A second
  installation is refused by the duplicate rule of `addExtension`.

Certificate loading does not depend on these decoders: a certificate with an invalid value still
loads and its raw extension is intact; only the typed getter throws.

## Example

```k
limits: X509NameConstraintsBuilder;
limits.addPermittedDns(String(".example.org"));
limits.addExcludedUri(String("internal.example.org"));
constraints: X509NameConstraints! = limits.build();
X509NameConstraintsExtensions::addNameConstraints(builder, constraints);

read: X509NameConstraints! = X509NameConstraintsExtensions::nameConstraints(cert);
count: unsigned int = read.permittedSize();   // data only, never applied to any name
```

## Limitations

No evaluation of constraints against certificate names or chains, no name normalization or
matching, no IP mask validation, no CA-only check (the builder does not require the
certificate to be a CA), and no policy beyond DER structure. Direct checks of
`X509DirectCheckResult` are unchanged: a critical nameConstraints is still an unprocessed
critical extension and fails the `Extensions` check until chain support exists elsewhere.

See also [X.509 certificates](crypto-x509.md).
