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

namespace {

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
