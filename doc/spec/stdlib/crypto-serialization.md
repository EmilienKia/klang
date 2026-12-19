# Cryptographic object serialization

Cryptographic serialization belongs to the separately built `libk-crypto`
library. The object APIs are in `k::crypto`; the serialization I/O adapters
are in `k::crypto::io`. Existing digest, HMAC and cipher decorators in
`k::io::crypto` retain their existing behavior.

Serialization must preserve the algorithm, key role and ownership contracts
described in the [crypto reference](crypto.md). It must not make secret
components readable through generic asymmetric parameter accessors.

## Encoding, format and protection

An encoding describes the representation of a format: DER is binary ASN.1,
and PEM is textual armor. Neither PEM nor base64 provides encryption.
Protection is a separate, format-specific operation.

| Format | Objects | Protection |
|---|---|---|
| SPKI, DER or PEM `PUBLIC KEY` | Supported asymmetric public keys | None intrinsic |
| PKCS#8, DER or PEM `PRIVATE KEY` | Supported asymmetric private keys | Cleartext, explicitly requested |
| PKCS#8, DER or PEM `ENCRYPTED PRIVATE KEY` | Supported asymmetric private keys | PBES2 |
| PKCS#1 | RSA public and private keys | Traditional PEM protection in compatibility mode |
| SEC1 | Named-curve EC private keys | Traditional PEM protection in compatibility mode |
| Raw bytes | Precisely specified key material | None intrinsic |
| JWK and JWK Set | RSA, registered EC, Ed/X OKP and octet keys | JWE envelope |
| OpenSSH | RSA, supported NIST EC and Ed25519 keys | OpenSSH private-file protection |
| PKCS#12 | Private-key bags and attributes | Bag encryption and integrity MAC |
| AES-KW/KWP | Secret byte sequences | Standard key wrapping |

PKCS#1 and SEC1 DER do not contain standard embedded encryption parameters.
They must not be presented as encrypted DER formats. OpenSSH and JWK do not
represent every curve and key family accepted by PKCS#8.

## Durable objects and operations

A keypair is persisted through its private key. Loading must reconstruct a
matching independent public-only owner. A public-key loader must not silently
accept a private-key object and retain its secret components.

Raw key material is not self-describing. Loading a symmetric key requires a
trusted cipher descriptor or checked metadata; loading a raw HKDF PRK requires
its digest. An HMAC key is not intrinsically bound to one digest.

Configurations describe fresh cipher or KDF operations, not saved execution
state. Active digest/HMAC state, cipher sessions, streams, native handles and
random-generator state are not portable serialized objects. A restored
configuration must not imply that nonce-use history or replay protection has
been restored. Capability availability must be discovered again.

Ed25519 and Ed448 raw private representations are seeds, not an expanded
private-key representation or an undocumented public/private concatenation.
RFC 8410 PKCS#8 encoding includes the specified nested OCTET STRING and absent
AlgorithmIdentifier parameters. X25519 and X448 use their specified raw
octet encodings. EC public-point bytes require an explicit named curve.

### Metadata-bearing records

Where no universal object format exists, a library-specific JSON record
identifies the schema explicitly rather than masquerading as another standard:

```json
{
  "format": "k.crypto.secret",
  "version": 1,
  "kind": "hkdf-prk",
  "parameters": {"digest": "SHA-256"},
  "material": "<base64url without padding>"
}
```

Symmetric-key records identify the algorithm family, component-key size and
XTS/non-XTS identity. HMAC-key records do not assign an intrinsic digest.
Configuration records use `k.crypto.configuration` and contain no secret
material. Unknown versions and contradictory metadata are errors.

The complete secret record is the authenticated JWE payload. Cleartext
record export is explicit. Recorded configuration limits must not relax local
load limits, and provider unavailability must not substitute an algorithm.

## Encryption inputs

Inputs are optional individually, not collectively required by every format.
For each applicable input, an explicit direct value takes precedence over
the optional callback. A missing input may be requested through the callback.
An invalid direct input must fail rather than trigger an alternate source.

Callback results must distinguish absence, cancellation and an explicitly
provided empty value. Cancellation terminates the operation. Missing
required credentials must not cause cleartext output, an implicit prompt,
or generation of an unrecoverable random password.

Callbacks execute synchronously on the initiating thread and are not
retained. They receive public format and algorithm metadata, not existing
secret material. At load time, recorded KDF parameters, salts and IVs are
authoritative and must be checked against resource limits before derivation.
Caller settings must not silently replace recorded parameters.

Passwords are explicit-length bytes where the format permits them, without
implicit normalization, prehashing or truncation. PKCS#12 has format-specific
text conversion and null/empty password semantics; these are not equivalent
to arbitrary binary-password support.

## Protection and security boundaries

The interoperable PKCS#8 PBES2 profile uses PBKDF2-HMAC-SHA256, 600000
iterations, a fresh 16-byte salt, and AES-256-CBC with a fresh 16-byte IV.
Explicit profile parameters are part of the stored AlgorithmIdentifier.
Standard scrypt PBES2 is a memory-hard alternative; Argon2id is not an
implicit substitute for a standardized PBES2 or JOSE KDF.

AES-CBC encrypted PKCS#8 does **not** provide authenticated integrity.
Successful padding or ASN.1 validation is not a MAC. Likewise, traditional
PEM encryption and OpenSSH checkints must not be described as authenticated
encryption. Authenticated secret-record storage uses JWE and releases no
plaintext before tag verification.

AES-KW and AES-KWP use their standard algorithm-defined IV/AIV, not arbitrary
CBC or GCM IVs. Wrapped bytes require trusted external type metadata unless
that metadata is protected inside an authenticated record.

Secret storage must clear internal passwords, derived keys and partial
plaintext on every completion path. Caller-owned inputs and explicitly
exported ordinary byte arrays remain the caller's responsibility. Clearing
memory does not establish physical disk erasure or memory-locking guarantees.

Load policies bound input size, nesting, entry count and KDF memory/work.
Malformed input, unsupported algorithms and exceeded limits must be explicit
errors. Decryption failures must not expose padding or private ASN.1 details.
The library must not silently load legacy providers or downgrade algorithms.

## I/O and persistence

Import `k::crypto` and link `libk.crypto`. `k::crypto::io` is a sub-namespace
within that module, exported by the same library and KDI descriptor as the
other crypto classes. There is no separate `k::crypto::io` module or binary.
Do not substitute the existing `k::io::crypto` decorator module for this
namespace.

| Function | Contract |
|---|---|
| `readBounded(source, maxBytes)` | Read to EOF, accepting at most the bound; one extra byte fails |
| `readExact(source, count, maxBytes)` | Read exactly `count`; leave subsequent bytes unread |
| `readBoundedUnsigned` / `readExactUnsigned` | Equivalent results as unsigned-byte owners |
| `writeBounded(sink, bytes, maxBytes)` | Check the bound, write bounded chunks and flush |
| `loadFile(path, maxBytes)` | Load a regular file; reject a symlink or an exceeded bound |
| `loadFileUnsigned(path, maxBytes)` | Equivalent result as an unsigned-byte owner |
| `saveFileAtomic(path, bytes)` | Complete private temporary-file write and atomic replacement |
| `wipe(bytes)` | Clear a signed or unsigned byte array without releasing its owner |

Streams use `k::io::InputStream<byte>` and `OutputStream<byte>`. Path overloads
accept `const String&` or `const char[]` with an optional final terminator.
String paths are encoded as UTF-8; character-array paths must contain valid Unicode scalar
values. Empty paths, embedded NULs and excessive encoded lengths are invalid.
Writes accept signed or unsigned byte arrays.

Serialization adapters borrow streams and must not implicitly close them.
A stream write can fail after partial output; it is not transactional.

Atomic file saving uses a private same-directory temporary file and replaces
the destination only after complete writing and file synchronization.
Directory synchronization is required for an explicit durability guarantee.
Errors after replacement must be reported even if the destination already
contains the new data. Temporary-file cleanup must not hide the original
failure or remove unrelated files.

Serialization I/O failures derive from `SerializationIoException`, itself
an `IOException`. `SerializationNotDurableException` means replacement
already occurred but directory synchronization failed.
`SerializationCleanupException` reports failed cleanup after an earlier
save failure; `primaryStatus()` and `primaryErrno()` preserve that earlier
failure, and `getErrno()` describes the cleanup failure. A private temporary
file may remain in that case.

PKCS#12 key-only archives are valid, but applications may require associated
certificates. Certificate, CSR, trust-store and CMS APIs are separate object
models. Loading must not silently discard unsupported archive bags.

## Archives and OpenSSH API

`CryptoKeyArchive` is an owned builder with `size()`, `privateKey(index)`,
`publicKey(index)` and bag-attribute accessors. Keys returned by its accessors
are independent owners. `CryptoArchiveSerialization` provides:

- `inspectPkcs12`, `loadPkcs12` and `exportPkcs12`.
- `loadOpenSshPublicText` / `loadOpenSshPublicBlob`.
- `exportOpenSshPublicText` / `exportOpenSshPublicBlob`.
- `inspectOpenSshPrivate` and `loadOpenSshPrivate`.
- `exportOpenSshPrivateUnencrypted` and `exportOpenSshPrivateEncrypted`.

`Pkcs12ExportOptions` supplies encryption and MAC iteration counts plus the
archive policy. The `Password` input protects keys; `IntegrityPassword`
protects archive integrity. Both have direct/callback resolution. Set the
same secret explicitly in both slots when using one password for both
purposes. Empty PKCS#12 passwords remain distinct from missing credentials.

`OpenSshOptions` supplies limits and bcrypt rounds. Protected OpenSSH files
use `Password` and optionally `Salt`; their IV is derived by the format,
not supplied as an unrelated caller nonce. Empty passwords are not supported
by the bcrypt backend for encrypted files; use explicit unencrypted export
when cleartext is intended. Key-data result objects expose independent
public/private key owners and comments.

`TraditionalPemSerialization` is the explicit RSA/EC compatibility API.
It accepts AES-128/192/256-CBC with the traditional MD5 `EVP_BytesToKey`
derivation. It uses `Password` and optional 16-byte `Iv` inputs. Generic
asymmetric loaders continue rejecting traditional encrypted PEM.

## JWK, JWE and secret objects

`JsonWebKeySerialization` exports and loads public/private JWKs, provides
typed private-key/keypair loaders, and handles `oct` material as `SecretBytes`.
`keyType` and `keyId` inspect the record. Public loading rejects private
material; `loadPublicOf` is the explicit extraction operation. JWK annotations
do not automatically authorize operations on the restored key.

`JsonWebKeySetBuilder` builds a set; `JsonWebKeySet` owns its parsed contents
and exposes per-entry accessors. Public set export rejects an octet-secret
entry rather than publishing its material or silently dropping it.
Private and secret records have separately named unencrypted and encrypted
export/load APIs.

`JweSerialization::encrypt`, `decrypt` and `inspect` support compact and
flattened single-recipient JWE. Select `JweEncryptOptions` for writing and
`JweLoadOptions` for reading; load options specify the expected algorithm and
content type rather than negotiating them from untrusted headers.
Supported combinations are `dir`, `A256KW` or `PBES2-HS512+A256KW`, each with
`A256GCM`. Direct encryption uses `ContentKey`; wrapping uses
`KeyEncryptionKey`; password protection uses `Password`.
Unknown critical headers, compression and remote key resolution are rejected.

`AesKeyWrap::wrap` / `unwrap` use RFC 3394; `wrapPadded` / `unwrapPadded` use
RFC 5649. Both resolve a `KeyEncryptionKey`. The payload's type is external
trusted metadata, not part of the wrapping algorithm.

`SecretKeySerialization` provides raw and metadata-bearing record persistence
for `SymmetricKey`, `HmacKey` and `HkdfPrk`, plus JWK oct and wrapping helpers.
Encrypted records use JWE. Raw symmetric loading requires the trusted cipher;
raw PRK loading requires the trusted HKDF digest. Empty HMAC keys remain valid
for raw and record persistence.

`CryptoConfigurationSerialization` exports and loads `Hkdf`, `PasswordKdf`
and `SymmetricCipher` descriptors. Password-KDF records cover PBKDF2, scrypt
and Argon2id configurations. These contain no secret or execution state and
do not invoke an encryption callback. Recorded limits are intersected with
local limits; a document cannot increase the local work budget.

## Serialization capability discovery

`CryptoSerializationCapabilities::snapshot()` creates an asymmetric format
catalogue from a fresh `CryptoCapabilities` snapshot; `snapshot(capabilities)`
reuses a supplied snapshot. `count` and `at` enumerate `SerializationCapability`
tuples: key family, curve, `SerializationRole`, format, encoding and protection.
`supportsLoad`, `supportsExport`, `formats` and `protections` query that catalogue.

The format matrix is static library support, filtered by discovered key families,
curves and the protection primitives. It is not a Cartesian product or a probe
that guarantees export of a particular provider-owned key. A provider may deny
export, an encoder may be unavailable, local limits may reject the key, or
availability may change after discovery. Querying never serializes private
material. Take a new snapshot after changing providers.

## Saving and restoring a private key

These functions use the single `k::crypto` module. The caller supplies the
password as `SecretBytes`; the direct-input container owns a separate copy.
Use the default PBES2 profile for actual storage, not the reduced iteration
counts sometimes used in tests.

```k
module serialization_example;
import k::crypto;

savePrivate(key: const OwnedPrivateKey&, path: const String&,
            password: const SecretBytes&) throws(Throwable) {
    inputs: EncryptionInputs! = new EncryptionInputs();
    inputs.setPassword(password);
    encoded: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateEncrypted(
        key, PrivateKeyExportOptions::pem(), inputs);
    k::crypto::io::saveFileAtomic(path, encoded);
}

loadPrivate(path: const String&, password: const SecretBytes&)
        : PrivateKey! throws(Throwable) {
    inputs: EncryptionInputs! = new EncryptionInputs();
    inputs.setPassword(password);
    encoded: unsigned byte[]! = k::crypto::io::loadFileUnsigned(path, 1048576u);
    return AsymmetricKeySerialization::loadPrivate(
        encoded, KeyLoadOptions::detect(), inputs);
}

savePrivateWithCallback(key: const OwnedPrivateKey&, path: const String&,
                        callback: EncryptionInputCallback&) throws(Throwable) {
    encoded: unsigned byte[]! = AsymmetricKeySerialization::exportPrivateEncrypted(
        key, PrivateKeyExportOptions::pem(), callback);
    k::crypto::io::saveFileAtomic(path, encoded);
}
```

For DER, replace `PrivateKeyExportOptions::pem()` with `::der()`.
The callback's `resolve` implementation returns
`EncryptionInputResult::provided(secret)`, `::notProvided()` or `::cancelled()`.
It should resolve only the requested input: password, salt and IV are distinct
requests. Public parameters left absent are generated by the codec. The overload
accepting both `inputs` and `callback` uses direct values first.

Public keys use `AsymmetricKeySerialization::exportPublic` with
`PublicKeyExportOptions::pem()` or `::der()`, followed by the same file helper.
For streams, export first and call `k::crypto::io::writeBounded`; use
`readBoundedUnsigned` or `readExactUnsigned` before the corresponding loader.
These operations do not close borrowed streams.
