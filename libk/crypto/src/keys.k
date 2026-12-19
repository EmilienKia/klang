/*
 * K Language standard library -- crypto module
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
module k::crypto;

/**
 * Base interface for all cryptographic keys.
 */
interface Key : CryptoObject {
}

/** Name of an elliptic curve as reported by the provider (for example "P-256"). */
public alias EllipticCurve : String;

/**
 * Asymmetric key families recognized by capability discovery.
 * Discovery reports only the families listed here that the active providers
 * can serve.
 */
public enum AsymmetricKeyType {
    Rsa;
    Ec;
    X25519;
    X448;
    Ed25519;
    Ed448;
}

/**
 * Typed category of a key parameter, as reported by the provider.
 * Unsigned integer parameters are big-endian magnitudes (for example RSA moduli).
 * Parameters of other provider types are not reported.
 */
public enum AsymmetricKeyParameterType {
    Integer;
    UnsignedInteger;
    Utf8String;
    OctetString;
}

/**
 * Common model for asymmetric keys, public or private.
 *
 * Parameters are addressed by provider name (for example "n" or "group").
 * Each typed accessor throws CryptoException when the parameter is absent or
 * when its type does not match the accessor. Discovered descriptors for a key
 * type are available from CryptoCapabilities::asymmetricKeyParameters().
 */
public interface AsymmetricKey : Key {
    /** The asymmetric key family of this key. */
    const keyType() : AsymmetricKeyType;

    /** Signed integer parameter value; the value must fit in a long. */
    const integerParameter(name: const String&) : long throws(CryptoException);

    /** Unsigned integer parameter value as a big-endian magnitude without leading zeros. */
    const unsignedIntegerParameter(name: const String&) : unsigned byte[]! throws(CryptoException);

    /** UTF-8 string parameter value. */
    const utf8Parameter(name: const String&) : String throws(CryptoException);

    /** Octet string parameter value. */
    const octetParameter(name: const String&) : unsigned byte[]! throws(CryptoException);
}

/**
 * Interface representing a public key in asymmetric cryptography.
 */
interface PublicKey : AsymmetricKey {
}

/**
 * Interface representing a private key in asymmetric cryptography.
 */
interface PrivateKey : AsymmetricKey {
}

/**
 * Common view of a generated asymmetric keypair. Specialized pairs add typed
 * privateKey() / publicKey() accessors; the generic ones are named separately
 * because K has no covariant return types. Each call returns a new independent
 * owner, and the public key is always public-only.
 */
public interface AsymmetricKeyPair : CryptoObject {
    const keyType() : AsymmetricKeyType;
    const asymmetricPrivateKey() : PrivateKey! throws(CryptoException);
    const asymmetricPublicKey() : PublicKey! throws(CryptoException);
}
