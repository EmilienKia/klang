/*
 * K standard library random source regression tests.
 * Copyright 2026 Emilien Kia
 * Licensed under the Apache License, Version 2.0.
 */
#include <catch2/catch_all.hpp>
#include "../../klang/tests/helpers.hpp"

TEST_CASE("Random sources preserve the PCG reference byte stream and alias",
          "[libk][random]") {
    auto jit = gen_jit_with_stdlib(R"K(
        module random_reference;
        test() : int throws(k::random::RandomException) {
            source : k::random::StandardRandomSource(42uL, 54uL);
            expected : unsigned int[6];
            expected[0u] = 0xa15c02b7u;
            expected[1u] = 0x7b47f409u;
            expected[2u] = 0xba1d3330u;
            expected[3u] = 0x83d2f293u;
            expected[4u] = 0xbfa4784bu;
            expected[5u] = 0xcbed606eu;
            i : unsigned int = 0u;
            while (i < 6u) {
                if (source.nextUInt32() != expected[i]) return 1;
                ++i;
            }
            eight : k::random::Pcg32(42uL, 54uL);
            if (eight.nextUInt64() != 0x7b47f409a15c02b7uL) return 7;
            whole : k::random::Pcg32(42uL, 54uL);
            split : k::random::Pcg32(42uL, 54uL);
            bytes : unsigned byte[24];
            whole.fill(bytes);
            if (split.nextByte() != bytes[0u]) return 2;
            part : unsigned byte[24];
            split.fill(part, 1u, 3u);
            if (split.nextUInt32() != 0x7b47f409u) return 3;
            split.fill(part, 8u, 16u);
            i = 1u;
            while (i < 4u) {
                if (bytes[i] != part[i]) return 4;
                ++i;
            }
            i = 8u;
            while (i < 24u) {
                if (bytes[i] != part[i]) return 5;
                ++i;
            }
            original : k::random::Pcg32(42uL, 54uL);
            original.nextByte();
            clone : k::random::Pcg32! = original.clone();
            try {
                if (original.nextUInt64() != clone->nextUInt64()) return 6;
            } finally {
                delete clone;
            }
            return 0;
        }
    )K", LIBK_KDI_DIR, LIBK_LIB_DIR);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

TEST_CASE("Random sources validate before consuming and preserve error types",
          "[libk][random]") {
    auto jit = gen_jit_with_stdlib(R"K(
        module random_errors;
        class FailingSource : public k::random::RandomSource {
        public:
            override fill(buffer: unsigned byte[], off: unsigned int, len: unsigned int)
                    : void throws(k::random::RandomException) {
                throw k::random::RandomInvalidInputException();
            }

        }
        ranges() : int throws(k::random::RandomException) {
            source : k::random::Pcg32(42uL, 54uL);
            buffer : unsigned byte[2];
            buffer[0u] = 17;
            buffer[1u] = 19;
            caught : bool = false;
            try {
                source.fill(buffer, 1u, 0xffffffffu);
            } catch (error: k::random::RandomInvalidInputException&) {
                caught = true;
            }
            if (!caught || buffer[0u] != 17 || buffer[1u] != 19) return 1;
            source.fill(buffer, 2u, 0u);
            if (source.nextUInt32() != 0xa15c02b7u) return 2;
            return 0;
        }
        wide() : int throws(k::random::RandomException) {
            k::random::RandomSupport::checkRange(0x100000001uL, 0xffffffffu, 2u);
            caught : bool = false;
            try {
                k::random::RandomSupport::checkRange(0x100000001uL, 0xffffffffu, 3u);
            } catch (error: k::random::RandomInvalidInputException&) {
                caught = true;
            }
            return caught ? 0 : 4;
        }
        cleanup() : int throws(k::random::RandomException) {
            failed : FailingSource;
            caught : bool = false;
            try {
                bytes : unsigned byte[]! = failed.bytes(4u);
                delete bytes;
            } catch (error: k::random::RandomInvalidInputException&) {
                caught = true;
            }
            return caught ? 0 : 3;
        }
    )K", LIBK_KDI_DIR, LIBK_LIB_DIR);
    REQUIRE(jit);
    for (const char* name : {"ranges", "wide", "cleanup"}) {
        CAPTURE(name);
        auto test = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(test);
        CHECK(test() == 0);
    }
}

TEST_CASE("Random reference and guide examples preserve source lifetimes",
          "[libk][random][examples]") {
    auto jit = gen_jit_with_stdlib(R"K(
        module random_examples;
        sample() : unsigned int throws(k::random::RandomException) {
            source : k::random::StandardRandomSource! =
                new k::random::StandardRandomSource(42uL, 54uL);
            try {
                return source->nextUInt32();
            } finally {
                delete source;
            }
        }
        roll() : unsigned int throws(k::random::RandomException) {
            source : k::random::StandardRandomSource(42uL, 54uL);
            die : k::random::UniformUInt32(source, 1u, 6u);
            return die.next();
        }
    )K", LIBK_KDI_DIR, LIBK_LIB_DIR);
    REQUIRE(jit);
    auto sample = jit->lookup_symbol<unsigned int(*)()>("sample");
    auto roll = jit->lookup_symbol<unsigned int(*)()>("roll");
    REQUIRE(sample);
    REQUIRE(roll);
    CHECK(sample() == 0xa15c02b7u);
    CHECK(roll() == 4u);
}
