# X.509 certificate parsing and inspection

`k::crypto` provides immutable X.509 (RFC 5280) certificate parsing and
inspection. This stage reads certificates only. It must not be used as
signature verification, validity checking against a clock, revocation checking,
name checking or chain validation, and it makes no trust decision. A
successfully loaded certificate is structurally well-formed, nothing more.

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

## Certificate accessors

| Accessor | Result |
|---|---|
| `version()` | 1, 2 or 3 |
| `serialNumber()`, `serialNumberIsNegative()` | Raw INTEGER content octets (two's complement) |
| `signatureAlgorithmOid/Name/Der()` | Dotted OID, short name (empty if unknown), exact `AlgorithmIdentifier` |
| `signatureAlgorithmsMatch()` | TBS and outer algorithm identifiers are byte-identical |
| `signature()` | BIT STRING octets (the zero unused-bits octet is omitted) |
| `issuerDer()`, `subjectDer()`, `issuer()`, `subject()` | Exact Name DER, or an `X509Name` |
| `notBefore()`, `notAfter()` | Seconds since 1970-01-01T00:00:00Z |
| `notBeforeText()`, `notAfterText()` | The encoded time text |
| `coversTime(seconds)` | `notBefore <= seconds <= notAfter`; the caller supplies the instant |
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
`X509Name::parse(der)` validates a standalone Name. Equality is byte equality;
no canonical comparison is performed.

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
and `issuerAltNames()` (`X509GeneralNames`). Other extensions (name constraints,
policies, CRL distribution points, authority information access, ...) are
exposed raw only.

`X509GeneralNames` provides `size()`, `type(i)` (`X509GeneralNameType`, ordinal
equal to the tag number), raw `value(i)`, `text(i)` (RFC 822, DNS, URI, IP,
registered ID, directory name) and `directoryName(i)`.

## Limitations

Not provided in this stage: signature verification, chain building, trust
stores, hostname checks, revocation (CRL/OCSP), certificate creation or
self-signing, CSRs, PKCS#12 certificate bags, PEM bundles (one certificate per
input), fingerprints (hash `der()` instead), name canonicalization and
internationalized-name processing.

See also [serialization](crypto-serialization.md) and the [crypto reference](crypto.md).
