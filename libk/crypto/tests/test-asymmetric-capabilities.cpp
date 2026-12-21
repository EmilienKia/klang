/*
 * K Language asymmetric capability discovery integration tests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */

#include <catch2/catch_all.hpp>

#include "crypto_test_helpers.hpp"
#include "../src/x509_verify_core.h"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/evperr.h>
#include <openssl/provider.h>
#include <openssl/proverr.h>
#include <openssl/x509.h>

#include <cerrno>
#include <dlfcn.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

using XsigDiscover = void*(*)(int*);
using XsigCount = unsigned int(*)(const void*);
using XsigState = unsigned int(*)(const void*, unsigned int);
using XsigRelease = void(*)(void*);
using XsigClassify = int(*)(unsigned long);
using XsigDrain = int(*)();

int childExitCode(pid_t child) {
    int status = 0;
    pid_t waited;
    do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    return waited == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

constexpr auto prelude = R"K(
    module __asymmetric_capabilities_test__;
    import k::crypto;

    hasKeyType(seq: const Sequence<k::crypto::AsymmetricKeyType>&,
            keyType: k::crypto::AsymmetricKeyType) : bool {
        it: ConstIterator<k::crypto::AsymmetricKeyType>! = seq.constIterator();
        cur: OptionalConstRef<k::crypto::AsymmetricKeyType> = it.next();
        while (cur.hasValue()) {
            if (cur.get() == keyType) return true;
            cur = it.next();
        }
        return false;
    }

    hasText(seq: const Sequence<String>&, value: const String&) : bool {
        it: ConstIterator<String>! = seq.constIterator();
        cur: OptionalConstRef<String> = it.next();
        while (cur.hasValue()) {
            if (cur.get() == value) return true;
            cur = it.next();
        }
        return false;
    }

    isEmpty(seq: const Sequence<String>&) : bool {
        it: ConstIterator<String>! = seq.constIterator();
        return !it.next().hasValue();
    }

    hasGettableParameter(seq: const Sequence<k::crypto::AsymmetricKeyParameter>&,
            name: const String&, valueType: k::crypto::AsymmetricKeyParameterType) : bool {
        it: ConstIterator<k::crypto::AsymmetricKeyParameter>! = seq.constIterator();
        cur: OptionalConstRef<k::crypto::AsymmetricKeyParameter> = it.next();
        while (cur.hasValue()) {
            p: const k::crypto::AsymmetricKeyParameter& = cur.get();
            if (p.name() == name && p.parameterType() == valueType && p.isGettable())
                return true;
            cur = it.next();
        }
        return false;
    }

    // The snapshot is released when this function returns; the sequence must stay valid.
    rsaParameters() : Sequence<k::crypto::AsymmetricKeyParameter>!
            throws(k::crypto::CryptoException) {
        caps: k::crypto::CryptoCapabilities! = k::crypto::CryptoCapabilities::snapshot();
        return caps.asymmetricKeyParameters(k::crypto::AsymmetricKeyType::Rsa);
    }

    hasSensitiveUnreadable(seq: const Sequence<k::crypto::AsymmetricKeyParameter>&,
            name: const String&) : bool {
        it: ConstIterator<k::crypto::AsymmetricKeyParameter>! = seq.constIterator();
        cur: OptionalConstRef<k::crypto::AsymmetricKeyParameter> = it.next();
        while (cur.hasValue()) {
            p: const k::crypto::AsymmetricKeyParameter& = cur.get();
            if (p.name() == name && p.isGettable() && p.isSensitive() && !p.isReadable())
                return true;
            cur = it.next();
        }
        return false;
    }

    // Bit mask: 1 RSA, 2 EC, 4 RSA "n" unsigned integer, 8 EC "group" UTF-8,
    // 16 P-256 curve, 32 no curves for RSA, 64 P-256 among EC curves,
    // 128 RSA "d" is provider-gettable but sensitive and not API-readable.
    test() : int {
        try {
            caps: k::crypto::CryptoCapabilities! = k::crypto::CryptoCapabilities::snapshot();
            types: Sequence<k::crypto::AsymmetricKeyType>! = caps.asymmetricKeyTypes();
            curves: Sequence<String>! = caps.ellipticCurves();
            ecCurves: Sequence<String>! = caps.asymmetricCurves(k::crypto::AsymmetricKeyType::Ec);
            rsaCurves: Sequence<String>! = caps.asymmetricCurves(k::crypto::AsymmetricKeyType::Rsa);
            ecParameters: Sequence<k::crypto::AsymmetricKeyParameter>! =
                caps.asymmetricKeyParameters(k::crypto::AsymmetricKeyType::Ec);

            rsaParams: Sequence<k::crypto::AsymmetricKeyParameter>! = rsaParameters();
            result: int = 0;
            if (hasKeyType(*types, k::crypto::AsymmetricKeyType::Rsa)) result = result | 1;
            if (hasKeyType(*types, k::crypto::AsymmetricKeyType::Ec)) result = result | 2;
            if (hasGettableParameter(*rsaParams, String("n"),
                    k::crypto::AsymmetricKeyParameterType::UnsignedInteger)) result = result | 4;
            if (hasGettableParameter(*ecParameters, String("group"),
                    k::crypto::AsymmetricKeyParameterType::Utf8String)) result = result | 8;
            if (hasText(*curves, String("P-256"))) result = result | 16;
            if (isEmpty(*rsaCurves)) result = result | 32;
            if (hasText(*ecCurves, String("P-256"))) result = result | 64;
            if (hasSensitiveUnreadable(*rsaParams, String("d"))) result = result | 128;
            return result;
        } catch (e: k::crypto::CryptoException&) {
            return -1;
        }
    }

    stateIs(caps: const k::crypto::X509SignatureCapabilities&, keyType: k::crypto::AsymmetricKeyType,
            scheme: k::crypto::X509SignatureScheme, digest: const String&,
            operation: k::crypto::X509SignatureOperation, expected: k::crypto::X509SignatureState) : bool {
        return caps.state(keyType, scheme, digest, operation) == expected;
    }

    // Counts the configurations and checks that each is consistent with its scheme (EdDSA has
    // an empty digest, other schemes a SHA-2 digest), has at least one Supported operation and
    // agrees with the exact lookup. Returns -1 on any inconsistency.
    countConsistent(caps: const k::crypto::X509SignatureCapabilities&,
            seq: const Sequence<k::crypto::X509SignatureConfiguration>&) : int {
        count: int = 0;
        it: ConstIterator<k::crypto::X509SignatureConfiguration>! = seq.constIterator();
        cur: OptionalConstRef<k::crypto::X509SignatureConfiguration> = it.next();
        while (cur.hasValue()) {
            c: const k::crypto::X509SignatureConfiguration& = cur.get();
            edwards: bool = c.scheme() == k::crypto::X509SignatureScheme::EdDsa;
            if (edwards != (c.digestAlgorithm() == String(""))) return -1;
            if (c.signingState() != k::crypto::X509SignatureState::Supported &&
                    c.verificationState() != k::crypto::X509SignatureState::Supported) return -1;
            if (caps.state(c.keyType(), c.scheme(), c.digestAlgorithm(),
                    k::crypto::X509SignatureOperation::Sign) != c.signingState()) return -1;
            if (caps.state(c.keyType(), c.scheme(), c.digestAlgorithm(),
                    k::crypto::X509SignatureOperation::Verify) != c.verificationState()) return -1;
            ++count;
            cur = it.next();
        }
        return count;
    }

    // Bit mask: 1 Ed25519 sign+verify Supported, 2 Ed448, 4 ECDSA SHA-256, 8 PSS SHA-512,
    // 16 PKCS#1 SHA-384, 32 ECDSA SHA-1 NotProbed for both operations, 64 EdDSA with a digest
    // NotProbed, 128 RSA with ECDSA NotProbed, 256 PKCS#1 SHA-1 NotProbed, 512 two calls
    // independent and equal. The configuration count is returned above bit 16.
    x509Test() : int {
        try {
            caps: k::crypto::X509SignatureCapabilities! = k::crypto::X509SignatureCapabilities::snapshot();
            first: Sequence<k::crypto::X509SignatureConfiguration>! = caps.configurations();
            second: Sequence<k::crypto::X509SignatureConfiguration>! = caps.configurations();
            sign: k::crypto::X509SignatureOperation = k::crypto::X509SignatureOperation::Sign;
            verify: k::crypto::X509SignatureOperation = k::crypto::X509SignatureOperation::Verify;
            supported: k::crypto::X509SignatureState = k::crypto::X509SignatureState::Supported;
            notProbed: k::crypto::X509SignatureState = k::crypto::X509SignatureState::NotProbed;
            result: int = 0;
            if (stateIs(*caps, k::crypto::AsymmetricKeyType::Ed25519, k::crypto::X509SignatureScheme::EdDsa,
                    String(""), sign, supported) && stateIs(*caps, k::crypto::AsymmetricKeyType::Ed25519,
                    k::crypto::X509SignatureScheme::EdDsa, String(""), verify, supported)) result = result | 1;
            if (stateIs(*caps, k::crypto::AsymmetricKeyType::Ed448, k::crypto::X509SignatureScheme::EdDsa,
                    String(""), sign, supported) && stateIs(*caps, k::crypto::AsymmetricKeyType::Ed448,
                    k::crypto::X509SignatureScheme::EdDsa, String(""), verify, supported)) result = result | 2;
            if (stateIs(*caps, k::crypto::AsymmetricKeyType::Ec, k::crypto::X509SignatureScheme::Ecdsa,
                    String("SHA-256"), sign, supported) && stateIs(*caps, k::crypto::AsymmetricKeyType::Ec,
                    k::crypto::X509SignatureScheme::Ecdsa, String("SHA-256"), verify, supported)) result = result | 4;
            if (stateIs(*caps, k::crypto::AsymmetricKeyType::Rsa, k::crypto::X509SignatureScheme::RsaPss,
                    String("SHA-512"), sign, supported) && stateIs(*caps, k::crypto::AsymmetricKeyType::Rsa,
                    k::crypto::X509SignatureScheme::RsaPss, String("SHA-512"), verify, supported)) result = result | 8;
            if (stateIs(*caps, k::crypto::AsymmetricKeyType::Rsa, k::crypto::X509SignatureScheme::RsaPkcs1,
                    String("SHA-384"), sign, supported) && stateIs(*caps, k::crypto::AsymmetricKeyType::Rsa,
                    k::crypto::X509SignatureScheme::RsaPkcs1, String("SHA-384"), verify, supported)) result = result | 16;
            if (stateIs(*caps, k::crypto::AsymmetricKeyType::Ec, k::crypto::X509SignatureScheme::Ecdsa,
                    String("SHA-1"), sign, notProbed) && stateIs(*caps, k::crypto::AsymmetricKeyType::Ec,
                    k::crypto::X509SignatureScheme::Ecdsa, String("SHA-1"), verify, notProbed)) result = result | 32;
            if (stateIs(*caps, k::crypto::AsymmetricKeyType::Ed25519, k::crypto::X509SignatureScheme::EdDsa,
                    String("SHA-256"), verify, notProbed)) result = result | 64;
            if (stateIs(*caps, k::crypto::AsymmetricKeyType::Rsa, k::crypto::X509SignatureScheme::Ecdsa,
                    String("SHA-256"), sign, notProbed)) result = result | 128;
            if (stateIs(*caps, k::crypto::AsymmetricKeyType::Rsa, k::crypto::X509SignatureScheme::RsaPkcs1,
                    String("SHA-1"), verify, notProbed)) result = result | 256;
            count: int = countConsistent(*caps, *first);
            if (count < 0) return -2;
            if (count == countConsistent(*caps, *second)) result = result | 512;
            return result | (count << 16);
        } catch (e: k::crypto::CryptoException&) {
            return -1;
        }
    }
)K";

} // namespace

TEST_CASE("Asymmetric capability snapshots discover key types, parameters and curves",
          "[crypto][asymmetric][capabilities]") {
    auto jit = gen_jit_with_crypto(prelude);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    const int result = test();
    REQUIRE(result >= 0);
    CHECK((result & 1) != 0);
    CHECK((result & 2) != 0);
    CHECK((result & 4) != 0);
    CHECK((result & 8) != 0);
    CHECK((result & 16) != 0);
    CHECK((result & 32) != 0);
    CHECK((result & 64) != 0);
    CHECK((result & 128) != 0);
}

TEST_CASE("X.509 signature capabilities witness real sign and verify operations",
          "[crypto][asymmetric][capabilities][x509-signature]") {
    auto jit = gen_jit_with_crypto(prelude);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("x509Test");
    REQUIRE(test);
    const int result = test();
    REQUIRE(result >= 0);
    for (int bit : {1, 2, 4, 8, 16, 32, 64, 128, 256, 512}) {
        INFO("bit " << bit);
        CHECK((result & bit) != 0);
    }
    // 2 EdDSA + 4 digests each for ECDSA, PSS and PKCS#1 with the default provider; the
    // snapshot generates one RSA-2048 key, so the case is slower than plain discovery.
    CHECK((result >> 16) == 14);
}

TEST_CASE("the shared X.509 verification core round-trips DER certificates and keys",
          "[crypto][asymmetric][capabilities][x509-signature]") {
    EVP_PKEY* key = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
    REQUIRE(key);
    X509* x = X509_new();
    REQUIRE(x);
    REQUIRE(X509_set_version(x, 2) == 1);
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_NAME* name = X509_get_subject_name(x);
    REQUIRE(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                       reinterpret_cast<const unsigned char*>("core"), -1, -1, 0) == 1);
    REQUIRE(X509_set_issuer_name(x, name) == 1);
    X509_gmtime_adj(X509_getm_notBefore(x), 0);
    X509_gmtime_adj(X509_getm_notAfter(x), 3600);
    REQUIRE(X509_set_pubkey(x, key) == 1);
    REQUIRE(X509_sign(x, key, nullptr) > 0);
    unsigned char* der = nullptr;
    unsigned char* spki = nullptr;
    const int derLen = i2d_X509(x, &der);
    const int spkiLen = i2d_PUBKEY(key, &spki);
    REQUIRE(derLen > 0);
    REQUIRE(spkiLen > 0);
    ERR_clear_error();

    CHECK(k_x509_verify_der(der, derLen, spki, spkiLen) == 1);
    CHECK(k_x509_verify_der(der, derLen - 1, spki, spkiLen) == K_X509_VERIFY_MALFORMED);
    CHECK(k_x509_verify_der(nullptr, 0, spki, spkiLen) == K_X509_VERIFY_MALFORMED);
    // A flipped signature byte parses but does not verify.
    der[derLen - 1] ^= 0x01;
    CHECK(k_x509_verify_der(der, derLen, spki, spkiLen) == 0);
    der[derLen - 1] ^= 0x01;
    // An undecodable key cannot be evaluated.
    CHECK(k_x509_verify_der(der, derLen, spki, spkiLen - 1) == -1);
    ERR_clear_error();

    OPENSSL_free(der);
    OPENSSL_free(spki);
    X509_free(x);
    EVP_PKEY_free(key);
}

TEST_CASE("X.509 signature discovery handles error queues and unserved providers",
          "[crypto][asymmetric][capabilities][x509-signature][provider]") {
    auto jit = gen_jit_with_crypto(R"K(
        module __x509_signature_native_test__;
        import k::crypto;
        test() : int { return 0; }
    )K");
    REQUIRE(jit);
    auto discover = reinterpret_cast<XsigDiscover>(dlsym(RTLD_DEFAULT, "__k_cap_xsig_new"));
    auto count = reinterpret_cast<XsigCount>(dlsym(RTLD_DEFAULT, "__k_cap_xsig_count"));
    auto release = reinterpret_cast<XsigRelease>(dlsym(RTLD_DEFAULT, "__k_cap_xsig_free"));
    auto signState = reinterpret_cast<XsigState>(dlsym(RTLD_DEFAULT, "__k_cap_xsig_sign_state"));
    auto verifyState = reinterpret_cast<XsigState>(dlsym(RTLD_DEFAULT, "__k_cap_xsig_verify_state"));
    auto classify = reinterpret_cast<XsigClassify>(
        dlsym(RTLD_DEFAULT, "__k_cap_xsig_error_unavailable"));
    REQUIRE(discover);
    REQUIRE(count);
    REQUIRE(release);
    auto drain = reinterpret_cast<XsigDrain>(dlsym(RTLD_DEFAULT, "__k_cap_xsig_drain_queue"));
    REQUIRE(classify);
    REQUIRE(drain);
    REQUIRE(signState);
    REQUIRE(verifyState);

    SECTION("a missing status output is refused") {
        CHECK(discover(nullptr) == nullptr);
    }

    SECTION("only not-served fetch errors mean unavailable") {
        CHECK(classify(ERR_PACK(ERR_LIB_EVP, 0, ERR_R_UNSUPPORTED)) == 1);
        CHECK(classify(ERR_PACK(ERR_LIB_EVP, 0, ERR_R_FETCH_FAILED)) == 1);
        CHECK(classify(ERR_PACK(ERR_LIB_EVP, 0, EVP_R_OPERATION_NOT_SUPPORTED_FOR_THIS_KEYTYPE)) == 1);
        CHECK(classify(ERR_PACK(ERR_LIB_EVP, 0, ERR_R_MALLOC_FAILURE)) == 0);
        CHECK(classify(ERR_PACK(ERR_LIB_RSA, 0, ERR_R_UNSUPPORTED)) == 0);
    }

    SECTION("provider digest refusals mean unavailable but key and allocation failures do not") {
        CHECK(classify(ERR_PACK(ERR_LIB_PROV, 0, PROV_R_DIGEST_NOT_ALLOWED)) == 1);
        CHECK(classify(ERR_PACK(ERR_LIB_PROV, 0, PROV_R_INVALID_DIGEST)) == 1);
        CHECK(classify(ERR_PACK(ERR_LIB_PROV, 0, PROV_R_INVALID_MGF1_MD)) == 1);
        CHECK(classify(ERR_PACK(ERR_LIB_PROV, 0, PROV_R_NOT_SUPPORTED)) == 1);
        CHECK(classify(ERR_PACK(ERR_LIB_PROV, 0, PROV_R_NO_KEY_SET)) == 0);
        CHECK(classify(ERR_PACK(ERR_LIB_PROV, 0, ERR_R_MALLOC_FAILURE)) == 0);
        // The same reason number under an unrelated library is not a refusal.
        CHECK(classify(ERR_PACK(ERR_LIB_BN, 0, PROV_R_DIGEST_NOT_ALLOWED)) == 0);
    }

    SECTION("queue classification drains and separates refusal from failure") {
        ERR_clear_error();
        ERR_raise(ERR_LIB_PROV, PROV_R_DIGEST_NOT_ALLOWED);
        ERR_raise(ERR_LIB_EVP, ERR_R_UNSUPPORTED);
        CHECK(drain() == 0);
        CHECK(ERR_peek_error() == 0);
        ERR_raise(ERR_LIB_PROV, PROV_R_DIGEST_NOT_ALLOWED);
        ERR_raise(ERR_LIB_PROV, PROV_R_NO_KEY_SET);
        CHECK(drain() == -1);
        CHECK(ERR_peek_error() == 0);
        CHECK(drain() == -1);
    }

    SECTION("discovery leaves an empty queue empty and keeps caller errors, with real witnesses") {
        for (int queued = 0; queued != 2; ++queued) {
            INFO("queued " << queued);
            ERR_clear_error();
            unsigned long first = 0, last = 0;
            if (queued) {
                ERR_raise(ERR_LIB_USER, 98);
                first = ERR_peek_error();
                ERR_raise(ERR_LIB_USER, 99);
                last = ERR_peek_last_error();
            }
            int status = -1;
            void* caps = discover(&status);
            REQUIRE(caps != nullptr);
            CHECK(status == 0);
            CHECK(count(caps) == 14);
            for (unsigned int i = 0; i < count(caps); ++i) {
                CHECK(signState(caps, i) == 1u);
                CHECK(verifyState(caps, i) == 1u);
            }
            release(caps);
            CHECK(ERR_peek_error() == first);
            CHECK(ERR_peek_last_error() == last);
            ERR_clear_error();
        }
    }

    // Regression: OpenSSL cannot set an error mark on an empty queue, so the bridge calls
    // used to leave their fetch errors behind when the probe ran inline (child exit 86).
    SECTION("a library context serving nothing probes nothing, with or without caller errors") {
        const pid_t child = fork();
        REQUIRE(child >= 0);
        if (child == 0) {
            ERR_clear_error();
            OSSL_LIB_CTX* custom = OSSL_LIB_CTX_new();
            if (!custom) _exit(80);
            // An explicitly loaded null provider disables the automatic default provider.
            if (!OSSL_PROVIDER_load(custom, "null")) _exit(81);
            if (!OSSL_LIB_CTX_set0_default(custom)) _exit(83);
            for (int queued = 0; queued != 2; ++queued) {
                ERR_clear_error();
                unsigned long last = 0;
                if (queued) {
                    ERR_raise(ERR_LIB_USER, 98);
                    last = ERR_peek_last_error();
                }
                int status = -1;
                void* caps = discover(&status);
                if (!caps || status != 0 || count(caps) != 14) _exit(84);
                for (unsigned int i = 0; i < count(caps); ++i) {
                    if (signState(caps, i) != 2u || verifyState(caps, i) != 2u) _exit(85);
                }
                release(caps);
                if (ERR_peek_last_error() != last) _exit(86);
            }
            _exit(0);
        }
        CHECK(childExitCode(child) == 0);
    }

    SECTION("a provider selection serving no algorithm is not probed rather than unavailable") {
        const pid_t child = fork();
        REQUIRE(child >= 0);
        if (child == 0) {
            ERR_clear_error();
            OSSL_LIB_CTX* custom = OSSL_LIB_CTX_new();
            if (!custom) _exit(80);
            if (!OSSL_PROVIDER_load(custom, "default")) _exit(81);
            if (!EVP_set_default_properties(custom, "provider=klangnone")) _exit(82);
            if (!OSSL_LIB_CTX_set0_default(custom)) _exit(83);
            int status = -1;
            void* caps = discover(&status);
            if (!caps || status != 0 || count(caps) != 14) _exit(84);
            for (unsigned int i = 0; i < count(caps); ++i) {
                if (signState(caps, i) != 2u || verifyState(caps, i) != 2u) _exit(85);
            }
            release(caps);
            _exit(0);
        }
        CHECK(childExitCode(child) == 0);
    }
}
