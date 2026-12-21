# X.509 serial allocation and request approval callbacks

`k::crypto` lets an issuer supply certificate serial numbers and approve certification
requests through synchronous callbacks. This extends `X509CertificateBuilder` (see
[crypto-x509.md](crypto-x509.md)); the default issuance behavior, the typed extension rules and
the raw extension API are unchanged. Approving a request is an application decision, not a trust
or chain validation.

## Lifetime and threading

Every callback is **operation-scoped**: it is borrowed by reference for one `sign*` or
`fromRequest` call, invoked synchronously on the calling thread, and never stored by the builder
or retained by a certificate. The caller owns it and may destroy it as soon as the call returns.
Signing never modifies the builder.

## Serial allocation

```
interface X509SerialAllocator {
    allocate(request: const X509SerialRequest&) : unsigned byte[]! throws(CryptoException);
}
```

`X509SerialRequest` offers `issuerDer()`, `subjectDer()` (DER `Name`; both equal for a
self-signed certificate), `isSelfSigned()` and `isCertificateAuthority()`; they are copies valid
for the call.

Each `selfSign*` / `sign*` method has an overload with a trailing `X509SerialAllocator&`
(`selfSignEdDsa`, `selfSignEcdsa`, `selfSignRsaPss`, `selfSignRsaPkcs1`, `signEdDsa`, `signEcdsa`,
`signRsaPss`, `signRsaPkcs1`).

- The allocator is called **once** per signing call, after the builder policy and the
  issuer/key checks succeeded and before the certificate is encoded and signed. A request
  refused by those checks never reaches it. A failure after the call (invalid returned serial,
  encoding, signing or reloading error) still occurs after the serial was allocated: the
  allocator is not told, and a stateful allocator must treat the serial as consumed.
- The result is a big-endian magnitude of 1 to 20 octets, non-zero (leading zero octets are
  dropped; the 20-octet form needs a clear top bit). Null, empty, all-zero, too long or
  negative-looking values throw `CryptoInvalidInputException`.
- An exception thrown by the allocator propagates unchanged.
- An explicit `serial()` combined with an allocator is ambiguous and throws
  `CryptoInvalidInputException` before the allocator is called.
- The methods without allocator keep the previous serial behavior (explicit serial, otherwise
  158 random bits).

## Certification request approval

```
interface X509CertificateRequestApproval {
    approve(request: const X509CertificateRequest&) : bool throws(CryptoException);
}
```

`X509CertificateBuilder::fromRequest(request, policy, approval)` runs the checks of
`fromRequest(request, policy)` in the same order (request signature, key loading, policy) and
then calls `approve` once, before any builder field changes.

- `false` throws `X509IssuanceDeniedException` (a `CryptoException`).
- A thrown exception propagates unchanged.
- On denial, exception or any earlier refusal, the builder is unchanged.
- `fromRequest(request, policy)` behaves as before.

## Encrypted signing keys

No new password API exists. Load an encrypted signing key with the existing
`AsymmetricKeySerialization::load*Private(data, options, callback)` (or with
`EncryptionInputs` plus a callback), using an `EncryptionInputCallback` that answers the
`EncryptionInputKind::Password` request, then pass the key to `sign*`. That callback has the
same operation-scoped lifetime; its failures (`CryptoMissingInputException`,
`CryptoInputCancelledException`, thrown exceptions) surface at key loading, before any
allocator is invoked.
