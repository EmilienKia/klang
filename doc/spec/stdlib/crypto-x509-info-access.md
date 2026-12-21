# X.509 authority and subject information access

`k::crypto` provides typed, lossless access to the **authorityInfoAccess**
(`1.3.6.1.5.5.7.1.1`) and **subjectInfoAccess** (`1.3.6.1.5.5.7.1.11`) extensions of
RFC 5280 section 4.2.2, and builders for their values.

This is a decoding and encoding aid. It must not be read as chain validation, trust, revocation
or OCSP checking: it does not fetch anything, does not check URI schemes, and consults no trust
store. Locations are untrusted data copied from the certificate; callers must not fetch them
blindly. The extensions are also available as raw extensions (`extensionOid/Value/Der`), and both
OIDs are accepted by `X509CertificateBuilder::addExtension`.

## Encoding

Both extensions share one syntax:

```
AuthorityInfoAccessSyntax ::= SEQUENCE SIZE (1..MAX) OF AccessDescription
AccessDescription ::= SEQUENCE { accessMethod OBJECT IDENTIFIER, accessLocation GeneralName }
```

RFC 5280 requires both extensions to be non-critical.

## `X509InfoAccess`

Immutable, non-copyable decoded value. `X509InfoAccess::parse(der)` takes one extnValue (not the
whole Extension) and keeps its exact octets: `der()` returns them and every accessor is a view of
them, so unknown access methods and every GeneralName alternative are preserved.

Parsing is a bounded, strict DER structure check and throws `CryptoMalformedInputException` for:
empty input or an empty SEQUENCE, trailing data, truncation, indefinite or non-minimal lengths,
multi-byte tags, an element that is not a SEQUENCE, a method that is not a well-formed OBJECT
IDENTIFIER, an access location that is not a GeneralName (context tags 0 to 8 with the primitive
or constructed form the alternative requires), and extra or missing description elements. At most
1024 descriptions and 1 MiB are accepted; larger inputs throw `CryptoLimitException`.

| Accessor | Result |
|---|---|
| `size()` | Number of descriptions |
| `der()`, `sameEncodingAs(other)` | Exact extnValue DER, byte equality |
| `descriptionDer(i)` | The whole AccessDescription SEQUENCE |
| `methodDer(i)`, `methodOid(i)` | accessMethod OID TLV, dotted OID |
| `locationDer(i)`, `locationType(i)`, `locationValue(i)` | The GeneralName TLV, its `X509GeneralNameType`, its content octets |
| `locationText(i)`, `locationNames(i)` | Text with the rules of `X509GeneralNames::text`, or the location as a one-entry `X509GeneralNames` (use `directoryName(0)` for directory names) |
| `indexOfMethod(oid, from)`, `hasMethod(oid)` | First matching description at or after `from`, or -1 |
| `hasUri(oid)`, `firstUri(oid)` | URI location of the first description with that method; `firstUri` throws `CryptoInvalidInputException` when there is none |

`locationText` is evaluated on demand: kinds without a text form (for example otherName) throw
`CryptoUnsupportedException`, while `locationDer` and `locationValue` always work. An index out of
range throws `CryptoInvalidInputException`.

## `X509InfoAccessBuilder`

Non-copyable. Every `add*` returns the builder, keeps description order and, when it throws, leaves
the builder unchanged. Methods are arbitrary dotted OIDs.

- `addGeneralName(method, generalNameDer)`: any GeneralName as its complete TLV; structure and
  content are checked (`CryptoInvalidInputException` otherwise).
- Typed locations: `addUri`, `addDns`, `addEmail`, `addIp`, `addIpOctets`, `addRegisteredId`,
  `addDirectoryName`, `addOtherName(method, typeOid, valueDer)` (`valueDer` must be one complete
  DER value, which is wrapped in the explicit `[0]` of OtherName), with the validation and
  encoding rules of `X509GeneralNamesBuilder`.
- Method helpers with a URI location: `addOcsp` (`1.3.6.1.5.5.7.48.1`), `addCaIssuers` (`.48.2`),
  `addTimeStamping` (`.48.3`), `addCaRepository` (`.48.5`).
- `size()` and `build()`; `build()` requires at least one description. More than 1024
  descriptions throw `CryptoLimitException`.

## `X509InfoAccessExtensions`

Static utilities on top of the raw extension API; they do not change certificate or builder
semantics.

- OIDs: `authorityInfoAccessOid()`, `subjectInfoAccessOid()` and the method OIDs
  `ocspMethodOid()`, `caIssuersMethodOid()`, `timeStampingMethodOid()`, `caRepositoryMethodOid()`.
- Reading: `hasAuthorityInfoAccess(cert)`, `hasSubjectInfoAccess(cert)`,
  `authorityInfoAccess(cert)`, `subjectInfoAccess(cert)` and the matching
  `isAuthorityInfoAccessCritical(cert)` / `isSubjectInfoAccessCritical(cert)`. A getter throws
  `CryptoInvalidInputException` when the extension is absent and `CryptoMalformedInputException`
  when its value is invalid. A duplicated extension keeps the `indexOfExtension` rule
  (`CryptoMalformedInputException`).
- Installing: `addAuthorityInfoAccess(builder, info)` and `addSubjectInfoAccess(builder, info)`
  are exactly `builder.addExtension(oid, false, info.der())` and therefore always non-critical;
  a second installation is refused by the duplicate rule of `addExtension`. A different
  criticality must be set by calling `addExtension` directly.

Certificate loading does not depend on these decoders: a certificate with an invalid value still
loads and its raw extension is intact; only the typed getter throws. The direct checks of
`X509DirectCheckResult` are unchanged: a critical authorityInfoAccess or subjectInfoAccess is
still an unprocessed critical extension and fails the `Extensions` check.

## Example

```k
access: X509InfoAccessBuilder;
access.addOcsp(String("http://ocsp.example.org"));
access.addCaIssuers(String("http://ca.example.org/ca.der"));
access.addDns(String("1.3.6.1.4.1.99999.7"), String("unknown.example.org"));   // unknown method
info: X509InfoAccess! = access.build();
X509InfoAccessExtensions::addAuthorityInfoAccess(builder, info);

cert: X509Certificate! = builder.selfSignEdDsa(key);
read: X509InfoAccess! = X509InfoAccessExtensions::authorityInfoAccess(cert);
ocsp: String = read.firstUri(X509InfoAccessExtensions::ocspMethodOid());   // data only, never fetched
```

## Limitations

No network access or caching, no URI or scheme policy, no matching of locations to CRLs, OCSP
responders or issuers, no CSR helper (parse `requestedExtensionValue(i)` with
`X509InfoAccess::parse`), and no automatic copying from requests (an extension must be
allow-listed with `X509CertificateRequestPolicy::allowExtension`).

See also [X.509 certificates](crypto-x509.md), [CRLs](crypto-x509-crl.md) and
[offline OCSP](crypto-x509-ocsp.md).
