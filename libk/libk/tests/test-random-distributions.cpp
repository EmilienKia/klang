/*
 * K Language standard library — random distribution tests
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

#include <catch2/catch_all.hpp>

#include "../../klang/tests/helpers.hpp"

#ifndef LIBK_KDI_DIR
#error "LIBK_KDI_DIR not defined — set via CMake target_compile_definitions"
#endif
#ifndef LIBK_LIB_DIR
#error "LIBK_LIB_DIR not defined — set via CMake target_compile_definitions"
#endif

namespace {

std::unique_ptr<k::model::gen::jit> jit_k(std::string_view src) {
    return gen_jit_with_stdlib(src, LIBK_KDI_DIR, LIBK_LIB_DIR);
}

// Scripted source: yields `value` for every 64-bit draw, 32-bit draws take its low word.
const char *SCRIPTED_SOURCE = R"SRC(
    class ScriptedSource : public k::random::RandomSource {
        _value : unsigned long;
        _calls : int;
    public:
        ScriptedSource(v: unsigned long) : _value(v), _calls(0) {}
        calls() : int { return _calls; }
        override fill(buffer: unsigned byte[], offset: unsigned int, length: unsigned int) : void throws(k::random::RandomException) {
            throw k::random::RandomException();
        }
        override nextUInt32() : unsigned int throws(k::random::RandomException) {
            ++_calls;
            return (unsigned int) (_value & 0xFFFFFFFFuL);
        }
        override nextUInt64() : unsigned long throws(k::random::RandomException) {
            ++_calls;
            return _value;
        }
    }
    )SRC"
    R"SRC(
    class PhasedSource : public k::random::RandomSource {
        _first : unsigned long;
        _second : unsigned long;
        _firstCount : int;
        _calls : int;
    public:
        PhasedSource(first: unsigned long, count: int, second: unsigned long) : _first(first), _second(second), _firstCount(count), _calls(0) {}
        calls() : int { return _calls; }
        override fill(buffer: unsigned byte[], offset: unsigned int, length: unsigned int) : void throws(k::random::RandomException) {
            throw k::random::RandomException();
        }
        override nextUInt32() : unsigned int throws(k::random::RandomException) {
            return (unsigned int) nextUInt64();
        }
        override nextUInt64() : unsigned long throws(k::random::RandomException) {
            ++_calls;
            if (_calls <= _firstCount) {
                return _first;
            }
            return _second;
        }
    }
)SRC";

std::string with_script(std::string_view name, std::string_view body) {
    return "module " + std::string(name) + ";\n" + SCRIPTED_SOURCE + "\n" + std::string(body);
}

} // anonymous namespace

TEST_CASE("Uniform integers: inclusive bounds, degenerate and full width", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_int__", R"SRC(
        test() : int throws(k::random::RandomException) {
            res : int = 0;
            rng : k::random::Pcg32(42uL, 54uL);

            a : k::random::UniformInt32(rng, -3, 3);
            seen : int = 0;
            ok : bool = true;
            i : int = 0;
            while (i < 400) {
                v : int = a.next();
                if (v < -3 || v > 3) { ok = false; }
                seen = seen | (1 << (v + 3));
                ++i;
            }
            if (ok && seen == 127) { res += 1; }

            d : k::random::UniformInt64(rng, 77L, 77L);
            if (d.next() == 77L && d.next() == 77L) { res += 2; }

            f : k::random::UniformUInt32(rng, 0u, 0xFFFFFFFFu);
            f.next();
            f64 : k::random::UniformUInt64(rng, 0uL, 0xFFFFFFFFFFFFFFFFuL);
            f64.next();
            fi : k::random::UniformInt64(rng, -9223372036854775807L - 1L, 9223372036854775807L);
            fi.next();
            res += 4;

            // Extremes of a full-width draw map 1:1 from the source word.
            s : ScriptedSource(0xFFFFFFFFFFFFFFFFuL);
            m : k::random::UniformInt64(s, -9223372036854775807L - 1L, 9223372036854775807L);
            // Full width: word 0xFFFF...FFFF maps to INT64_MIN + (2^64 - 1) = INT64_MAX.
            if (m.next() == 9223372036854775807L) { res += 8; }

            u : k::random::UniformUInt32(rng, 5u, 9u);
            ok2 : bool = true;
            i = 0;
            while (i < 200) {
                x : unsigned int = u.next();
                if (x < 5u || x > 9u) { ok2 = false; }
                ++i;
            }
            if (ok2) { res += 16; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 31);
}

TEST_CASE("Uniform integers: rejection avoids modulo bias and bad ranges throw", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_reject__", R"SRC(
        test() : int throws(k::random::RandomException) {
            res : int = 0;
            // span 3 -> threshold (2^32 - 3) % 3 = 1: word 1 is the first accepted value.
            r : ScriptedSource(1uL);
            u2 : k::random::UniformUInt32(r, 10u, 12u);
            if (u2.next() == 11u && r.calls() == 1) { res += 1; }

            // Word 0 is below the threshold and rejected; the second draw (1) is accepted.
            ph : PhasedSource(0uL, 1, 1uL);
            u3 : k::random::UniformUInt32(ph, 0u, 2u);
            if (u3.next() == 1u && ph.calls() == 2) { res += 8; }
            ph64 : PhasedSource(0uL, 1, 1uL);
            u4 : k::random::UniformUInt64(ph64, 0uL, 2uL);
            if (u4.next() == 1uL && ph64.calls() == 2) { res += 16; }

            rng : k::random::Pcg32! = new k::random::Pcg32(1uL, 1uL);
            try {
                bad : k::random::UniformInt32(rng, 2, 1);
            } catch (e: k::random::RandomInvalidInputException&) { res += 2; }
            try {
                bad64 : k::random::UniformUInt64(rng, 2uL, 1uL);
            } catch (e: k::random::RandomInvalidInputException&) { res += 4; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 31);
}

TEST_CASE("UniformReal: half-open endpoints and validation", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_real__", R"SRC(
        test() : int throws(k::random::RandomException) {
            res : int = 0;
            // Max source word: unit value is 1 - 2^-53, rounding must not reach high.
            top : ScriptedSource(0xFFFFFFFFFFFFFFFFuL);
            r : k::random::UniformReal(top, 1.0d, 1.0000000000000002d);
            v : double = r.next();
            if (v >= 1.0d && v < 1.0000000000000002d) { res += 1; }
            r2 : k::random::UniformReal(top, 0.0d, 10.0d);
            v2 : double = r2.next();
            if (v2 < 10.0d && v2 > 9.99d) { res += 2; }

            zero : ScriptedSource(0uL);
            r3 : k::random::UniformReal(zero, -2.5d, 4.0d);
            if (r3.next() == -2.5d) { res += 4; }

            rng : k::random::Pcg32(7uL, 3uL);
            try {
                b1 : k::random::UniformReal(rng, 1.0d, 1.0d);
            } catch (e: k::random::RandomInvalidInputException&) { res += 8; }
            try {
                b2 : k::random::UniformReal(rng, 2.0d, 1.0d);
            } catch (e: k::random::RandomInvalidInputException&) { res += 16; }
            try {
                nan : double = 0.0d / 0.0d;
                b3 : k::random::UniformReal(rng, nan, 1.0d);
            } catch (e: k::random::RandomInvalidInputException&) { res += 32; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 63);
}

TEST_CASE("UniformReal: extreme finite bounds with overflowing width", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_real_wide__", R"SRC(
        test() : int throws(k::random::RandomException) {
            res : int = 0;
            lo : double = -1.7e308d;
            hi : double = 1.7e308d;
            zero : ScriptedSource(0uL);
            r0 : k::random::UniformReal(zero, lo, hi);
            if (r0.next() == lo) { res += 1; }
            top : ScriptedSource(0xFFFFFFFFFFFFFFFFuL);
            r1 : k::random::UniformReal(top, lo, hi);
            v1 : double = r1.next();
            if (v1 < hi && v1 > 1.6e308d) { res += 2; }
            mid : ScriptedSource(0x8000000000000000uL);
            r2 : k::random::UniformReal(mid, lo, hi);
            if (r2.next() == 0.0d) { res += 4; }
            // Adjacent doubles: the only value in [low, high) is low.
            nxt : double = 1.0000000000000002d;
            r3 : k::random::UniformReal(top, 1.0d, nxt);
            if (r3.next() == 1.0d) { res += 8; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 15);
}

TEST_CASE("Bernoulli: exact extremes, validation and determinism", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_bern__", R"SRC(
        test() : int throws(k::random::RandomException) {
            res : int = 0;
            s : ScriptedSource(0xFFFFFFFFFFFFFFFFuL);
            never : k::random::Bernoulli(s, 0.0d);
            always : k::random::Bernoulli(s, 1.0d);
            if (!never.next() && always.next()) { res += 1; }
            z : ScriptedSource(0uL);
            half : k::random::Bernoulli(z, 0.5d);
            if (half.next()) { res += 2; }
            half2 : k::random::Bernoulli(s, 0.5d);
            if (!half2.next()) { res += 4; }

            rng : k::random::Pcg32(9uL, 9uL);
            try {
                b : k::random::Bernoulli(rng, 1.5d);
            } catch (e: k::random::RandomInvalidInputException&) { res += 8; }
            try {
                nan : double = 0.0d / 0.0d;
                b2 : k::random::Bernoulli(rng, nan);
            } catch (e: k::random::RandomInvalidInputException&) { res += 16; }

            g1 : k::random::Pcg32(5uL, 5uL);
            g2 : k::random::Pcg32(5uL, 5uL);
            x1 : k::random::Bernoulli(g1, 0.3d);
            x2 : k::random::Bernoulli(g2, 0.3d);
            same : bool = true;
            i : int = 0;
            while (i < 64) {
                if (x1.next() != x2.next()) { same = false; }
                ++i;
            }
            if (same) { res += 32; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 63);
}

TEST_CASE("Exponential: log1p inverse transform", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_exp__", R"SRC(
        test() : int throws(k::random::RandomException) {
            res : int = 0;
            z : ScriptedSource(0uL);
            e0 : k::random::Exponential(z, 2.0d);
            if (e0.next() == 0.0d) { res += 1; }

            // Unit value is 1 - 2^-53 -> -log1p(-u) = 53 ln 2, finite.
            top : ScriptedSource(0xFFFFFFFFFFFFFFFFuL);
            e1 : k::random::Exponential(top, 1.0d);
            v : double = e1.next();
            if (v > 36.7d && v < 36.8d) { res += 2; }

            rng : k::random::Pcg32(11uL, 2uL);
            e2 : k::random::Exponential(rng, 4.0d);
            sum : double = 0.0d;
            ok : bool = true;
            i : int = 0;
            while (i < 4000) {
                x : double = e2.next();
                if (x < 0.0d) { ok = false; }
                sum += x;
                ++i;
            }
            mean : double = sum / 4000.0d;
            if (ok && mean > 0.2d && mean < 0.3d) { res += 4; }

            try {
                b : k::random::Exponential(rng, 0.0d);
            } catch (e: k::random::RandomInvalidInputException&) { res += 8; }
            // Result overflow is explicit, never clamped.
            tiny : k::random::Exponential(top, 1e-320d);
            try {
                tiny.next();
            } catch (e: k::random::RandomNumericException&) { res += 16; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 31);
}

TEST_CASE("Normal: polar cache, reset and moments", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_normal__", R"SRC(
        test() : int throws(k::random::RandomException) {
            res : int = 0;
            g : k::random::Pcg32(3uL, 4uL);
            n : k::random::Normal(g, 10.0d, 2.0d);
            n.next();
            c0 : unsigned long = 0uL;
            // The second value of a pair is served without drawing from the source.
            probe : ScriptedSource(0x3FFFFFFFFFFFFFFFuL);
            np : k::random::Normal(probe, 0.0d, 1.0d);
            np.next();
            before : int = probe.calls();
            np.next();
            if (probe.calls() == before) { res += 1; }
            np.next();
            if (probe.calls() > before) { res += 2; }

            // reset drops the cache: same-state generators diverge in consumption.
            a : k::random::Pcg32(8uL, 8uL);
            b : k::random::Pcg32(8uL, 8uL);
            na : k::random::Normal(a, 0.0d, 1.0d);
            nb : k::random::Normal(b, 0.0d, 1.0d);
            na.next();
            nb.next();
            nb.reset();
            x : double = na.next();
            y : double = nb.next();
            if (x != y) { res += 4; }

            m : k::random::Normal(g, 5.0d, 3.0d);
            sum : double = 0.0d;
            sq : double = 0.0d;
            i : int = 0;
            while (i < 6000) {
                v : double = m.next() - 5.0d;
                sum += v;
                sq += v * v;
                ++i;
            }
            mean : double = sum / 6000.0d;
            variance : double = sq / 6000.0d;
            if (mean > -0.3d && mean < 0.3d && variance > 7.5d && variance < 10.5d) { res += 8; }

            zeroSrc : ScriptedSource(0x3FFFFFFFFFFFFFFFuL);
            zero : k::random::Normal(zeroSrc, 1.5d, 0.0d);
            if (zero.next() == 1.5d && zero.next() == 1.5d && zeroSrc.calls() == 0) { res += 16; }
            try {
                bad : k::random::Normal(g, 0.0d, -1.0d);
            } catch (e: k::random::RandomInvalidInputException&) { res += 32; }
            overflowing : k::random::Normal(probe, -1.7e308d, 1.7e308d);
            try {
                overflowing.next();
            } catch (e: k::random::RandomNumericException&) { res += 64; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 127);
}

TEST_CASE("Poisson: edge lambdas, both algorithms and range checks", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_poisson__", R"SRC(
        mean(p: k::random::Poisson+, n: int) : double throws(k::random::RandomException) {
            sum : double = 0.0d;
            i : int = 0;
            while (i < n) {
                v : long = p->next();
                sum += (double) v;
                ++i;
            }
            return sum / (double) n;
        }

        test() : int throws(k::random::RandomException) {
            res : int = 0;
            rng : k::random::Pcg32(21uL, 6uL);

            z : k::random::Poisson(rng, 0.0d);
            if (z.next() == 0L && z.next() == 0L) { res += 1; }

            small : k::random::Poisson(rng, 3.0d);
            m1 : double = mean(small, 4000);
            if (m1 > 2.8d && m1 < 3.2d) { res += 2; }

            large : k::random::Poisson(rng, 50.0d);
            m2 : double = mean(large, 4000);
            if (m2 > 49.0d && m2 < 51.0d) { res += 4; }

            huge : k::random::Poisson(rng, 1000000000.0d);
            hv : long = huge.next();
            if (hv > 999000000L && hv < 1001000000L) { res += 8; }

            try {
                b1 : k::random::Poisson(rng, -1.0d);
            } catch (e: k::random::RandomInvalidInputException&) { res += 16; }
            try {
                b2 : k::random::Poisson(rng, 1000000000.5d);
            } catch (e: k::random::RandomInvalidInputException&) { res += 32; }
            try {
                nan : double = 0.0d / 0.0d;
                b3 : k::random::Poisson(rng, nan);
            } catch (e: k::random::RandomInvalidInputException&) { res += 64; }

            // PTRS endpoint U = -0.5 (us == 0) is skipped, then U = 0, V = 0.5 accepts k = 50.
            ph : PhasedSource(0uL, 2, 0x8000000000000000uL);
            pe : k::random::Poisson(ph, 50.0d);
            if (pe.next() == 50L && ph.calls() == 4) { res += 128; }
            // A finite-bit tail candidate outside long must fail, never clamp.
            tail : PhasedSource(0xFFFFFFFFFFFFFFFFuL, 1, 0uL);
            overflow : k::random::Poisson(tail, 1000000000.0d);
            try {
                overflow.next();
            } catch (e: k::random::RandomNumericException&) { res += 256; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 511);
}

TEST_CASE("Distributions propagate source failures", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_fail__", R"SRC(
        class FailingSource : public k::random::RandomSource {
        public:
            FailingSource() {}
            override fill(buffer: unsigned byte[], offset: unsigned int, length: unsigned int) : void throws(k::random::RandomException) {
                throw k::random::RandomOperationException(5);
            }
        }

        test() : int throws(k::random::RandomException) {
            res : int = 0;
            f : FailingSource;
            n : k::random::Normal(f, 0.0d, 1.0d);
            try {
                n.next();
            } catch (e: k::random::RandomOperationException&) { res += 1; }
            u : k::random::UniformInt32(f, 0, 9);
            try {
                u.next();
            } catch (e: k::random::RandomOperationException&) { res += 2; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 3);
}

TEST_CASE("Binomial and Geometric: endpoints, validation and moments", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_discrete__", R"SRC(
        test() : int throws(k::random::RandomException) {
            res : int = 0;
            zero : ScriptedSource(0uL);
            top : ScriptedSource(0xFFFFFFFFFFFFFFFFuL);

            b0 : k::random::Binomial(zero, 5L, 0.0d);
            b1 : k::random::Binomial(zero, 5L, 1.0d);
            bn : k::random::Binomial(zero, 0L, 0.5d);
            if (b0.next() == 0L && b1.next() == 5L && bn.next() == 0L && zero.calls() == 0) { res += 1; }

            // Zero unit values make every trial a success; the symmetric branch mirrors it.
            lo : k::random::Binomial(zero, 5L, 0.3d);
            hi : k::random::Binomial(zero, 5L, 0.7d);
            if (lo.next() == 5L && hi.next() == 0L) { res += 2; }
            // A maximal unit value skips far past n: no success.
            miss : k::random::Binomial(top, 5L, 0.3d);
            if (miss.next() == 0L) { res += 4; }

            rng : k::random::Pcg32(21uL, 4uL);
            bin : k::random::Binomial(rng, 50L, 0.3d);
            sum : long = 0;
            ok : bool = true;
            i : int = 0;
            while (i < 2000) {
                x : long = bin.next();
                if (x < 0L || x > 50L) { ok = false; }
                sum += x;
                ++i;
            }
            mean : double = (double) sum / 2000.0d;
            if (ok && mean > 14.5d && mean < 15.5d) { res += 8; }

            big : k::random::Binomial(rng, 9007199254740992L, 0.0d);
            if (big.next() == 0L) { res += 16; }
            bad : int = 0;
            try { b : k::random::Binomial(rng, -1L, 0.5d); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
            try { b : k::random::Binomial(rng, 9007199254740993L, 0.5d); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
            try { b : k::random::Binomial(rng, 5L, 1.5d); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
            try { nan : double = 0.0d / 0.0d; b : k::random::Binomial(rng, 5L, nan); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
            if (bad == 4) { res += 32; }

            g0 : k::random::Geometric(zero, 0.5d);
            g1 : k::random::Geometric(top, 1.0d);
            if (g0.next() == 0L && g1.next() == 0L) { res += 64; }
            gt : k::random::Geometric(top, 0.5d);
            v : long = gt.next();
            if (v >= 52L && v <= 53L) { res += 128; }
            gp : k::random::Geometric(rng, 0.25d);
            gsum : long = 0;
            i = 0;
            while (i < 4000) { gsum += gp.next(); ++i; }
            gmean : double = (double) gsum / 4000.0d;
            if (gmean > 2.8d && gmean < 3.2d) { res += 256; }
            gtiny : k::random::Geometric(top, 1e-320d);
            try { gtiny.next(); } catch (e: k::random::RandomNumericException&) { res += 512; }
            gbad : int = 0;
            try { g : k::random::Geometric(rng, 0.0d); } catch (e: k::random::RandomInvalidInputException&) { ++gbad; }
            try { g : k::random::Geometric(rng, 1.5d); } catch (e: k::random::RandomInvalidInputException&) { ++gbad; }
            if (gbad == 2) { res += 1024; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 2047);
}

TEST_CASE("LogNormal and Weibull: endpoints, numeric failures and moments", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_positive__", R"SRC(
        test() : int throws(k::random::RandomException) {
            res : int = 0;
            zero : ScriptedSource(0uL);
            top : ScriptedSource(0xFFFFFFFFFFFFFFFFuL);
            rng : k::random::Pcg32(31uL, 5uL);

            ln0 : k::random::LogNormal(zero, 0.0d, 0.0d);
            if (ln0.next() == 1.0d && zero.calls() == 0) { res += 1; }
            ok : bool = true;
            sum : double = 0.0d;
            ln : k::random::LogNormal(rng, 0.0d, 0.5d);
            i : int = 0;
            while (i < 4000) {
                x : double = ln.next();
                if (!(x > 0.0d)) { ok = false; }
                sum += x;
                ++i;
            }
            lmean : double = sum / 4000.0d;
            if (ok && lmean > 1.08d && lmean < 1.19d) { res += 2; }
            huge : k::random::LogNormal(zero, 1000.0d, 0.0d);
            try { huge.next(); } catch (e: k::random::RandomNumericException&) { res += 4; }
            small : k::random::LogNormal(zero, -1000.0d, 0.0d);
            try { small.next(); } catch (e: k::random::RandomNumericException&) { res += 8; }
            lbad : int = 0;
            try { l : k::random::LogNormal(rng, 0.0d, -1.0d); } catch (e: k::random::RandomInvalidInputException&) { ++lbad; }
            try { nan : double = 0.0d / 0.0d; l : k::random::LogNormal(rng, nan, 1.0d); } catch (e: k::random::RandomInvalidInputException&) { ++lbad; }
            if (lbad == 2) { res += 16; }

            w0 : k::random::Weibull(zero, 2.0d, 3.0d);
            if (w0.next() == 0.0d) { res += 32; }
            wt : k::random::Weibull(top, 1.0d, 2.0d);
            wv : double = wt.next();
            if (wv > 73.0d && wv < 73.8d) { res += 64; }
            wsum : double = 0.0d;
            w : k::random::Weibull(rng, 2.0d, 1.0d);
            i = 0;
            while (i < 4000) { wsum += w.next(); ++i; }
            wmean : double = wsum / 4000.0d;
            if (wmean > 0.86d && wmean < 0.91d) { res += 128; }
            wover : k::random::Weibull(top, 1.0d, 1e308d);
            try { wover.next(); } catch (e: k::random::RandomNumericException&) { res += 256; }
            // Unit value 2^-53 with shape 0.01 underflows a positive result: explicit error.
            tinyUnit : ScriptedSource(0x800uL);
            wunder : k::random::Weibull(tinyUnit, 0.01d, 1.0d);
            try { wunder.next(); } catch (e: k::random::RandomNumericException&) { res += 512; }
            wbad : int = 0;
            try { x : k::random::Weibull(rng, 0.0d, 1.0d); } catch (e: k::random::RandomInvalidInputException&) { ++wbad; }
            try { x : k::random::Weibull(rng, 1.0d, 0.0d); } catch (e: k::random::RandomInvalidInputException&) { ++wbad; }
            if (wbad == 2) { res += 1024; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 2047);
}

TEST_CASE("Gamma, Beta, ChiSquared, StudentT: ranges, extreme parameters and moments", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_gamma_family__", R"SRC(
        mean(count: int, sum: double) : double { return sum / (double) count; }

        test() : int throws(k::random::RandomException) {
            res : int = 0;
            rng : k::random::Pcg32(41uL, 9uL);

            g3 : k::random::Gamma(rng, 3.0d, 2.0d);
            g5 : k::random::Gamma(rng, 0.5d, 1.0d);
            s3 : double = 0.0d;
            s5 : double = 0.0d;
            i : int = 0;
            while (i < 4000) { s3 += g3.next(); s5 += g5.next(); ++i; }
            if (mean(4000, s3) > 5.8d && mean(4000, s3) < 6.2d && mean(4000, s5) > 0.46d && mean(4000, s5) < 0.54d) { res += 1; }

            gh : k::random::Gamma(rng, 1000000000.0d, 1.0d);
            hv : double = gh.next();
            if (hv > 999500000.0d && hv < 1000500000.0d) { res += 2; }
            gover : k::random::Gamma(rng, 1000000000.0d, 1e308d);
            try { gover.next(); } catch (e: k::random::RandomNumericException&) { res += 4; }

            // Tiny shapes either give a finite positive value or an explicit numeric error.
            gt : k::random::Gamma(rng, 0.01d, 1.0d);
            bt : k::random::Beta(rng, 0.01d, 0.01d);
            bh : k::random::Beta(rng, 1000000000.0d, 0.01d);
            clean : bool = true;
            i = 0;
            while (i < 300) {
                try { v : double = gt.next(); if (!(v > 0.0d)) { clean = false; } } catch (e: k::random::RandomNumericException&) { }
                try { v : double = bt.next(); if (!(v > 0.0d && v <= 1.0d)) { clean = false; } } catch (e: k::random::RandomNumericException&) { }
                try { v : double = bh.next(); if (!(v > 0.0d && v <= 1.0d)) { clean = false; } } catch (e: k::random::RandomNumericException&) { }
                ++i;
            }
            if (clean) { res += 8; }

            b25 : k::random::Beta(rng, 2.0d, 5.0d);
            bs : double = 0.0d;
            i = 0;
            while (i < 4000) { bs += b25.next(); ++i; }
            if (mean(4000, bs) > 0.275d && mean(4000, bs) < 0.296d) { res += 16; }
            bb : k::random::Beta(rng, 1000000000.0d, 1000000000.0d);
            bv : double = bb.next();
            if (bv > 0.499d && bv < 0.501d) { res += 32; }

            c4 : k::random::ChiSquared(rng, 4.0d);
            cs : double = 0.0d;
            i = 0;
            while (i < 4000) { cs += c4.next(); ++i; }
            if (mean(4000, cs) > 3.85d && mean(4000, cs) < 4.15d) { res += 64; }

            t30 : k::random::StudentT(rng, 30.0d);
            ts : double = 0.0d;
            i = 0;
            while (i < 4000) { ts += t30.next(); ++i; }
            tm : double = mean(4000, ts);
            if (tm > -0.08d && tm < 0.08d) { res += 128; }
            heavy : k::random::StudentT(rng, 0.02d);
            tclean : bool = true;
            i = 0;
            while (i < 200) {
                try { v : double = heavy.next(); if (v != v) { tclean = false; } } catch (e: k::random::RandomNumericException&) { }
                ++i;
            }
            if (tclean) { res += 256; }

            bad : int = 0;
            try { x : k::random::Gamma(rng, 0.0d, 1.0d); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
            try { x : k::random::Gamma(rng, 2.0d, 0.0d); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
            try { x : k::random::Gamma(rng, 2000000000.0d, 1.0d); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
            try { x : k::random::Beta(rng, 0.0d, 1.0d); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
            try { x : k::random::ChiSquared(rng, 0.0d); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
            try { x : k::random::StudentT(rng, 3000000000.0d); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
            try { nan : double = 0.0d / 0.0d; x : k::random::StudentT(rng, nan); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
            if (bad == 7) { res += 512; }

            // Same seed, same sequence.
            r1 : k::random::Pcg32(5uL, 5uL);
            r2 : k::random::Pcg32(5uL, 5uL);
            d1 : k::random::Gamma(r1, 0.7d, 1.5d);
            d2 : k::random::Gamma(r2, 0.7d, 1.5d);
            same : bool = true;
            i = 0;
            while (i < 50) {
                if (d1.next() != d2.next()) { same = false; }
                ++i;
            }
            if (same) { res += 1024; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 2047);
}

TEST_CASE("Gamma-family calculations preserve tiny shapes and representable ratios", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_log_edges__", R"SRC(
        test() : int throws(k::random::RandomException) {
            res : int = 0;
            source : ScriptedSource(0xc000000000000000uL);
            tiny : k::random::Gamma(source, 0.001d, 1.0d);
            try { tiny.next(); } catch (e: k::random::RandomNumericException&) { res += 1; }
            equal : k::random::Beta(source, 0.001d, 0.001d);
            if (equal.next() == 0.5d) { res += 2; }
            subnormal : k::random::Beta(source, 0.00098d, 0.002d);
            ratio : double = subnormal.next();
            if (ratio > 0.0d && ratio < 1e-308d) { res += 4; }
            unrepresentable : k::random::Beta(source, 1e-320d, 1e-320d);
            try { unrepresentable.next(); } catch (e: k::random::RandomNumericException&) { res += 8; }
            // x = 0, y = 0.5 gives an exact zero normal; the chi draw is still consumed.
            zeroNormal : PhasedSource(0x8000000000000000uL, 1, 0xc000000000000000uL);
            t : k::random::StudentT(zeroNormal, 0.001d);
            if (t.next() == 0.0d && zeroNormal.calls() > 2) { res += 16; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 31);
}

TEST_CASE("New distributions propagate source failures", "[libk][random][distributions]") {
    auto jit = jit_k(with_script("__test_dist_fail_more__", R"SRC(
        class FailingSource : public k::random::RandomSource {
        public:
            FailingSource() {}
            override fill(buffer: unsigned byte[], offset: unsigned int, length: unsigned int) : void throws(k::random::RandomException) {
                throw k::random::RandomOperationException(5);
            }
        }

        test() : int throws(k::random::RandomException) {
            res : int = 0;
            f : FailingSource;
            b : k::random::Binomial(f, 10L, 0.5d);
            try { b.next(); } catch (e: k::random::RandomOperationException&) { res += 1; }
            g : k::random::Gamma(f, 0.5d, 1.0d);
            try { g.next(); } catch (e: k::random::RandomOperationException&) { res += 2; }
            t : k::random::StudentT(f, 5.0d);
            try { t.next(); } catch (e: k::random::RandomOperationException&) { res += 4; }
            return res;
        }
    )SRC"));
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 7);
}

// Guide example (doc/guides/random.md), promoted verbatim apart from the checker.
TEST_CASE("Random guide example for further distributions runs", "[libk][random][distributions]") {
    auto jit = jit_k(R"SRC(
        module statistics;

        sample() : double throws(k::random::RandomException) {
            source : k::random::StandardRandomSource(7uL, 11uL);
            hits : k::random::Binomial(source, 20L, 0.25d);
            wait : k::random::Geometric(source, 0.5d);
            share : k::random::Beta(source, 2.0d, 5.0d);
            t : k::random::StudentT(source, 5.0d);
            return (double) (hits.next() + wait.next()) + share.next() + t.next();
        }

        test() : int throws(k::random::RandomException) {
            v : double = sample();
            if (v == v && v == sample()) { return 1; }
            return 0;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}
