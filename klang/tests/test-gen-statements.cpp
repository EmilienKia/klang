/*
 * K Language compiler
 *
 * Copyright 2023-2026 Emilien Kia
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

#include "helpers.hpp"

#include "../src/errors.hpp"
#include "../src/common/logger.hpp"

//
// If-then-else
//

TEST_CASE("If-then-else", "[gen][if-else]") {
    auto jit = gen_jit(R"SRC(
        module gen_statements_01;
        min(a: int, b: int) : int {
            if(a<b)
                return a;
            else
                return b;
        }
        max(a: int, b: int) : int {
            if(a>b) {
                return a;
            } else {
                return b;
            }
        }
        fibo(i: unsigned short) : unsigned long {
            if(i==0) return 1;
            else if(i==1) return 1;
            return fibo(i-1) + fibo(i-2);
        }
        )SRC");
    REQUIRE(jit);

    SECTION("if-then-else simple return statement") {
        auto min = jit->lookup_symbol<int(*)(int,int)>("min");
        REQUIRE(min != nullptr);
        REQUIRE(min(4,2) == 2);
        REQUIRE(min(2,4) == 2);
    }

    SECTION("if-then-else with blocks") {
        auto max = jit->lookup_symbol<int(*)(int,int)>("max");
        REQUIRE(max != nullptr);
        REQUIRE(max(4,2) == 4);
        REQUIRE(max(2,4) == 4);
    }

    SECTION("if-then-else with nested if and no else") {
        auto fibo = jit->lookup_symbol<uint64_t(*)(unsigned short)>("fibo");
        REQUIRE(fibo != nullptr);
        REQUIRE(fibo(0) == 1);
        REQUIRE(fibo(1) == 1);
        REQUIRE(fibo(2) == 2);
        REQUIRE(fibo(3) == 3);
        REQUIRE(fibo(4) == 5);
        REQUIRE(fibo(5) == 8);
    }
}

//
// While
//

TEST_CASE("While", "[gen][while]") {
    auto jit = gen_jit(R"SRC(
        module gen_statements_02;
        cumul(i : int) : int {
            r : int;
            r = 0;
            while(i>0) {
                r += i;
                --i;
            }
            return r;
        }
        )SRC");
    REQUIRE(jit);

    SECTION("while simple statement") {
        auto cumul = jit->lookup_symbol<int(*)(int)>("cumul");
        REQUIRE(cumul != nullptr);
        REQUIRE(cumul(0) == 0);
        REQUIRE(cumul(1) == 1);
        REQUIRE(cumul(2) == 3);
        REQUIRE(cumul(3) == 6);
        REQUIRE(cumul(4) == 10);
        REQUIRE(cumul(5) == 15);
    }
}

//
// For
//

TEST_CASE("For", "[gen][for]") {
    auto jit = gen_jit(R"SRC(
        module gen_statements_03;
        sum(i : short) : int {
            r : int;
            r = 0;
            for (n: short = 0; n<i; ++n) {
                r += n;
            }
            return r;
        }
        )SRC");
    REQUIRE(jit);

    SECTION("for simple statement") {
        auto sum = jit->lookup_symbol<int(*)(short)>("sum");
        REQUIRE(sum != nullptr);
        REQUIRE(sum(0) == 0);
        REQUIRE(sum(1) == 0);
        REQUIRE(sum(2) == 1);
        REQUIRE(sum(3) == 3);
        REQUIRE(sum(4) == 6);
        REQUIRE(sum(5) == 10);
    }
}

//
// Break
//

TEST_CASE("Break in while loop", "[gen][break]") {
    auto jit = gen_jit(R"SRC(
        module gen_statements_04;
        find_first_ge(limit : int) : int {
            i : int = 0;
            while(i < 100) {
                if(i >= limit) {
                    break;
                }
                ++i;
            }
            return i;
        }
        sum_until(limit : int) : int {
            r : int = 0;
            i : int = 0;
            while(i < 100) {
                if(i >= limit) {
                    break;
                }
                r += i;
                ++i;
            }
            return r;
        }
        )SRC");
    REQUIRE(jit);

    SECTION("break exits while loop early") {
        auto find_first_ge = jit->lookup_symbol<int(*)(int)>("find_first_ge");
        REQUIRE(find_first_ge != nullptr);
        REQUIRE(find_first_ge(0) == 0);
        REQUIRE(find_first_ge(5) == 5);
        REQUIRE(find_first_ge(10) == 10);
        REQUIRE(find_first_ge(200) == 100);
    }

    SECTION("break in while loop with accumulator") {
        auto sum_until = jit->lookup_symbol<int(*)(int)>("sum_until");
        REQUIRE(sum_until != nullptr);
        REQUIRE(sum_until(0) == 0);
        REQUIRE(sum_until(1) == 0);
        REQUIRE(sum_until(3) == 3);
        REQUIRE(sum_until(5) == 10);
    }
}

TEST_CASE("Break in for loop", "[gen][break]") {
    auto jit = gen_jit(R"SRC(
        module gen_statements_05;
        sum_until_for(limit : int) : int {
            r : int = 0;
            for (i : int = 0; i < 100; ++i) {
                if(i >= limit) {
                    break;
                }
                r += i;
            }
            return r;
        }
        )SRC");
    REQUIRE(jit);

    SECTION("break exits for loop early") {
        auto sum_until_for = jit->lookup_symbol<int(*)(int)>("sum_until_for");
        REQUIRE(sum_until_for != nullptr);
        REQUIRE(sum_until_for(0) == 0);
        REQUIRE(sum_until_for(1) == 0);
        REQUIRE(sum_until_for(3) == 3);
        REQUIRE(sum_until_for(5) == 10);
    }
}

TEST_CASE("Break in nested loops", "[gen][break]") {
    auto jit = gen_jit(R"SRC(
        module gen_statements_06;
        nested_break(n : int) : int {
            total : int = 0;
            i : int = 0;
            while(i < n) {
                j : int = 0;
                while(j < n) {
                    if(j >= 3) {
                        break;
                    }
                    ++total;
                    ++j;
                }
                ++i;
            }
            return total;
        }
        )SRC");
    REQUIRE(jit);

    SECTION("break only exits innermost loop") {
        auto nested_break = jit->lookup_symbol<int(*)(int)>("nested_break");
        REQUIRE(nested_break != nullptr);
        // n=1: outer runs 1 time, inner runs min(1,3)=1 -> total=1
        REQUIRE(nested_break(1) == 1);
        // n=2: outer runs 2 times, inner runs min(2,3)=2 each -> total=4
        REQUIRE(nested_break(2) == 4);
        // n=3: outer runs 3 times, inner runs min(3,3)=3 each -> total=9
        REQUIRE(nested_break(3) == 9);
        // n=5: outer runs 5 times, inner breaks at 3 each -> total=15
        REQUIRE(nested_break(5) == 15);
        // n=10: outer runs 10 times, inner breaks at 3 each -> total=30
        REQUIRE(nested_break(10) == 30);
    }
}

TEST_CASE("Break outside loop is an error", "[gen][break]") {
    SECTION("break in function body (not in loop)") {
        REQUIRE_THROWS(gen_jit_throws(R"SRC(
            module gen_statements_07;
            bad() : int {
                break;
                return 0;
            }
        )SRC"));
    }

    SECTION("break in if (not in loop)") {
        REQUIRE_THROWS(gen_jit_throws(R"SRC(
            module gen_statements_08;
            bad(x : int) : int {
                if(x > 0) {
                    break;
                }
                return 0;
            }
        )SRC"));
    }
}

//
// Continue
//

TEST_CASE("Continue in while loop", "[gen][continue]") {
    auto jit = gen_jit(R"SRC(
        module gen_statements_09;
        sum_odd(n : int) : int {
            r : int = 0;
            i : int = 0;
            while(i < n) {
                ++i;
                if(i % 2 == 0) {
                    continue;
                }
                r += i;
            }
            return r;
        }
        )SRC");
    REQUIRE(jit);

    SECTION("continue skips even numbers in while loop") {
        auto sum_odd = jit->lookup_symbol<int(*)(int)>("sum_odd");
        REQUIRE(sum_odd != nullptr);
        REQUIRE(sum_odd(0) == 0);
        REQUIRE(sum_odd(1) == 1);
        REQUIRE(sum_odd(2) == 1);
        REQUIRE(sum_odd(3) == 4);
        REQUIRE(sum_odd(4) == 4);
        REQUIRE(sum_odd(5) == 9);
        REQUIRE(sum_odd(10) == 25);
    }
}

TEST_CASE("Continue in for loop", "[gen][continue]") {
    auto jit = gen_jit(R"SRC(
        module gen_statements_10;
        sum_skip_multiples(n : int, skip : int) : int {
            r : int = 0;
            for (i : int = 0; i < n; ++i) {
                if(i % skip == 0) {
                    continue;
                }
                r += i;
            }
            return r;
        }
        )SRC");
    REQUIRE(jit);

    SECTION("continue skips multiples in for loop") {
        auto sum_skip = jit->lookup_symbol<int(*)(int,int)>("sum_skip_multiples");
        REQUIRE(sum_skip != nullptr);
        // skip multiples of 3 in 0..5: skip 0,3 -> sum 1+2+4 = 7
        REQUIRE(sum_skip(5, 3) == 7);
        // skip multiples of 2 in 0..6: skip 0,2,4 -> sum 1+3+5 = 9
        REQUIRE(sum_skip(6, 2) == 9);
        // skip multiples of 1 (all): sum = 0
        REQUIRE(sum_skip(5, 1) == 0);
    }
}

TEST_CASE("Continue in for loop preserves step", "[gen][continue]") {
    auto jit = gen_jit(R"SRC(
        module gen_statements_11;
        count_non_multiples(n : int, skip : int) : int {
            count : int = 0;
            for (i : int = 1; i <= n; ++i) {
                if(i % skip == 0) {
                    continue;
                }
                ++count;
            }
            return count;
        }
        )SRC");
    REQUIRE(jit);

    SECTION("continue executes step expression before next iteration") {
        auto count = jit->lookup_symbol<int(*)(int,int)>("count_non_multiples");
        REQUIRE(count != nullptr);
        // 1..10, skip multiples of 3 (3,6,9) -> 7 non-multiples
        REQUIRE(count(10, 3) == 7);
        // 1..10, skip multiples of 2 (2,4,6,8,10) -> 5 non-multiples
        REQUIRE(count(10, 2) == 5);
        // 1..1, skip multiples of 1 (1) -> 0
        REQUIRE(count(1, 1) == 0);
    }
}

TEST_CASE("Continue in nested loops", "[gen][continue]") {
    auto jit = gen_jit(R"SRC(
        module gen_statements_12;
        nested_continue(n : int) : int {
            total : int = 0;
            i : int = 0;
            while(i < n) {
                j : int = 0;
                while(j < n) {
                    ++j;
                    if(j % 2 == 0) {
                        continue;
                    }
                    ++total;
                }
                ++i;
            }
            return total;
        }
        )SRC");
    REQUIRE(jit);

    SECTION("continue only affects innermost loop") {
        auto nested = jit->lookup_symbol<int(*)(int)>("nested_continue");
        REQUIRE(nested != nullptr);
        // n=1: outer 1 iter, inner j=1(odd,+1) -> total=1
        REQUIRE(nested(1) == 1);
        // n=2: outer 2 iters, inner j=1(odd,+1),j=2(even,skip) -> 1 per outer -> total=2
        REQUIRE(nested(2) == 2);
        // n=4: outer 4 iters, inner j=1(+1),j=2(skip),j=3(+1),j=4(skip) -> 2 per outer -> total=8
        REQUIRE(nested(4) == 8);
    }
}

TEST_CASE("Continue outside loop is an error", "[gen][continue]") {
    SECTION("continue in function body (not in loop)") {
        REQUIRE_THROWS(gen_jit_throws(R"SRC(
            module gen_statements_13;
            bad() : int {
                continue;
                return 0;
            }
        )SRC"));
    }

    SECTION("continue in if (not in loop)") {
        REQUIRE_THROWS(gen_jit_throws(R"SRC(
            module gen_statements_14;
            bad(x : int) : int {
                if(x > 0) {
                    continue;
                }
                return 0;
            }
        )SRC"));
    }
}

TEST_CASE("Break and continue cannot cross a lambda boundary", "[gen][break][continue][lambda]") {
    SECTION("break in a lambda declared inside a loop") {
        try {
            gen_jit_throws(R"SRC(
                module gen_statements_15;
                bad() : int {
                    i : int = 0;
                    while (i < 3) {
                        ++i;
                        callback : *(int):int = [](x : int):int { break; return x; };
                    }
                    return i;
                }
            )SRC");
            FAIL("Expected a break diagnostic inside a lambda");
        } catch (const k::log::compiler_error& error) {
            CHECK(error.get_diagnostic().code == static_cast<unsigned int>(k::diag::model_diag::ERR_BREAK_NOT_IN_LOOP));
        }
    }

    SECTION("continue in a lambda declared inside a loop") {
        try {
            gen_jit_throws(R"SRC(
                module gen_statements_16;
                bad() : int {
                    i : int = 0;
                    while (i < 3) {
                        ++i;
                        callback : *(int):int = [](x : int):int { continue; return x; };
                    }
                    return i;
                }
            )SRC");
            FAIL("Expected a continue diagnostic inside a lambda");
        } catch (const k::log::compiler_error& error) {
            CHECK(error.get_diagnostic().code == static_cast<unsigned int>(k::diag::model_diag::ERR_CONTINUE_NOT_IN_LOOP));
        }
    }
}


//
// Switch
//

namespace {

template<typename Code>
void expect_switch_diag(const char* src, Code code)
{
    const auto expected = static_cast<unsigned int>(code);
    try {
        gen_jit_throws(src);
        FAIL("Expected a compiler_error with code " << std::hex << expected);
    } catch (const k::log::compiler_error& e) {
        CHECK(e.get_diagnostic().code == expected);
    }
}

} // anonymous namespace

TEST_CASE("Switch: dispatch, fallthrough, consecutive labels and default anywhere", "[gen][switch]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_01;
        basic(x : int) : int {
            r : int = 0;
            switch(x) {
                case 1: r = 10; break;
                case 2: r = 20; break;
                default: r = -1;
            }
            return r;
        }
        fallthrough(x : int) : int {
            r : int = 0;
            switch(x) {
                case 1: r += 1;
                case 2: r += 2;
                case 3: r += 4; break;
                case 4: r += 8;
            }
            return r;
        }
        consecutive(x : int) : int {
            switch(x) {
                case 1:
                case 2:
                case 3:
                    return 1;
                case 4:
                    return 2;
            }
            return 0;
        }
        default_middle(x : int) : int {
            r : int = 0;
            switch(x) {
                case 1: r += 1; break;
                default: r += 100;
                case 2: r += 2; break;
                case 3: r += 3; break;
            }
            return r;
        }
        no_match(x : int) : int {
            r : int = 7;
            switch(x) { case 1: r = 1; }
            return r;
        }
        )SRC");
    REQUIRE(jit);

    auto basic = jit->lookup_symbol<int(*)(int)>("basic");
    REQUIRE(basic != nullptr);
    CHECK(basic(1) == 10);
    CHECK(basic(2) == 20);
    CHECK(basic(3) == -1);

    auto fallthrough = jit->lookup_symbol<int(*)(int)>("fallthrough");
    REQUIRE(fallthrough != nullptr);
    CHECK(fallthrough(1) == 7);
    CHECK(fallthrough(2) == 6);
    CHECK(fallthrough(3) == 4);
    CHECK(fallthrough(4) == 8);
    CHECK(fallthrough(5) == 0);

    auto consecutive = jit->lookup_symbol<int(*)(int)>("consecutive");
    REQUIRE(consecutive != nullptr);
    CHECK(consecutive(1) == 1);
    CHECK(consecutive(3) == 1);
    CHECK(consecutive(4) == 2);
    CHECK(consecutive(9) == 0);

    auto default_middle = jit->lookup_symbol<int(*)(int)>("default_middle");
    REQUIRE(default_middle != nullptr);
    CHECK(default_middle(1) == 1);
    CHECK(default_middle(2) == 2);
    CHECK(default_middle(3) == 3);
    CHECK(default_middle(9) == 102);

    auto no_match = jit->lookup_symbol<int(*)(int)>("no_match");
    REQUIRE(no_match != nullptr);
    CHECK(no_match(1) == 1);
    CHECK(no_match(2) == 7);
}

TEST_CASE("Switch: selector is evaluated exactly once", "[gen][switch]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_02;
        g_calls : int = 0;
        next() : int { ++g_calls; return 2; }
        run() : int {
            r : int = 0;
            switch(next()) {
                case 1: r = 1; break;
                case 2: r = 2; break;
                case 3: r = 3; break;
                default: r = 9;
            }
            return r;
        }
        calls() : int { return g_calls; }
        )SRC");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    auto calls = jit->lookup_symbol<int(*)()>("calls");
    REQUIRE(run != nullptr);
    REQUIRE(calls != nullptr);
    CHECK(run() == 2);
    CHECK(calls() == 1);
}

TEST_CASE("Switch: constant case values (enum, const, arithmetic, negative, unsigned, bool)", "[gen][switch]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_03;
        enum Color { RED = 1; GREEN; BLUE; }
        const BASE : int = 40;
        by_enum(c : Color) : int {
            switch(c) {
                case Color::RED: return 10;
                case Color::GREEN: return 20;
                case Color::BLUE: return 30;
            }
            return 0;
        }
        by_const(x : int) : int {
            switch(x) {
                case BASE: return 1;
                case BASE + 2: return 2;
                case -5: return 3;
                case 3 * 4: return 4;
            }
            return 0;
        }
        by_unsigned(x : unsigned byte) : int {
            switch(x) {
                case 200: return 1;
                case 255: return 2;
            }
            return 0;
        }
        by_bool(b : bool) : int {
            switch(b) {
                case true: return 1;
                case false: return 2;
            }
            return 0;
        }
        enum_with_int(x : int) : int {
            switch(x) {
                case Color::BLUE: return 3;
                default: return 0;
            }
        }
        )SRC");
    REQUIRE(jit);

    auto by_enum = jit->lookup_symbol<int(*)(int)>("by_enum");
    REQUIRE(by_enum != nullptr);
    CHECK(by_enum(1) == 10);
    CHECK(by_enum(2) == 20);
    CHECK(by_enum(3) == 30);
    CHECK(by_enum(4) == 0);

    auto by_const = jit->lookup_symbol<int(*)(int)>("by_const");
    REQUIRE(by_const != nullptr);
    CHECK(by_const(40) == 1);
    CHECK(by_const(42) == 2);
    CHECK(by_const(-5) == 3);
    CHECK(by_const(12) == 4);
    CHECK(by_const(0) == 0);

    auto by_unsigned = jit->lookup_symbol<int(*)(unsigned char)>("by_unsigned");
    REQUIRE(by_unsigned != nullptr);
    CHECK(by_unsigned(200) == 1);
    CHECK(by_unsigned(255) == 2);
    CHECK(by_unsigned(1) == 0);

    auto by_bool = jit->lookup_symbol<int(*)(bool)>("by_bool");
    REQUIRE(by_bool != nullptr);
    CHECK(by_bool(true) == 1);
    CHECK(by_bool(false) == 2);

    auto enum_with_int = jit->lookup_symbol<int(*)(int)>("enum_with_int");
    REQUIRE(enum_with_int != nullptr);
    CHECK(enum_with_int(3) == 3);
    CHECK(enum_with_int(1) == 0);
}

TEST_CASE("Switch: labels nested in other statements (Duff's device) belong to the nearest switch", "[gen][switch]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_04;
        duff(n : int) : int {
            r : int = 0;
            i : int = 0;
            switch(n % 4) {
                case 0:
                    while(i < n) {
                        r += 10;
                        case 3: r += 1;
                        case 2: r += 1;
                        case 1: r += 1;
                        i += 4;
                    }
            }
            return r;
        }
        in_if(x : int, y : int) : int {
            r : int = 0;
            switch(x) {
                case 1:
                    if(y > 0) {
                        r += 1;
                        case 2:
                        r += 10;
                    }
                    r += 100;
                    break;
                default: r = -1;
            }
            return r;
        }
        inner_outer(x : int, y : int) : int {
            r : int = 0;
            switch(x) {
                case 1:
                    switch(y) {
                        case 1: r += 1; break;
                        default: r += 2;
                    }
                    r += 10;
                    break;
                case 2: r += 100;
            }
            return r;
        }
        )SRC");
    REQUIRE(jit);

    auto duff = jit->lookup_symbol<int(*)(int)>("duff");
    REQUIRE(duff != nullptr);
    CHECK(duff(0) == 0);
    CHECK(duff(1) == 1);
    CHECK(duff(3) == 3);
    CHECK(duff(4) == 13);
    CHECK(duff(6) == 15);

    auto in_if = jit->lookup_symbol<int(*)(int, int)>("in_if");
    REQUIRE(in_if != nullptr);
    CHECK(in_if(1, 1) == 111);
    CHECK(in_if(1, 0) == 100);
    CHECK(in_if(2, 0) == 110);
    CHECK(in_if(5, 0) == -1);

    auto inner_outer = jit->lookup_symbol<int(*)(int, int)>("inner_outer");
    REQUIRE(inner_outer != nullptr);
    CHECK(inner_outer(1, 1) == 11);
    CHECK(inner_outer(1, 7) == 12);
    CHECK(inner_outer(2, 1) == 100);
}

TEST_CASE("Switch: break targets the switch, continue targets the enclosing loop", "[gen][switch][break][continue]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_05;
        loop_continue() : int {
            r : int = 0;
            for(i : int = 0; i < 6; ++i) {
                switch(i) {
                    case 1: continue;
                    case 2: break;
                    default: r += 10;
                }
                r += 1;
            }
            return r;
        }
        while_continue() : int {
            r : int = 0;
            i : int = 0;
            while(i < 4) {
                ++i;
                switch(i) {
                    case 2: continue;
                    default: r += i;
                }
                r += 100;
            }
            return r;
        }
        loop_break_in_switch() : int {
            r : int = 0;
            switch(1) {
                case 1:
                    while(true) {
                        ++r;
                        if(r > 2) break;
                    }
                    r += 100;
                    break;
                case 2: r = -1;
            }
            return r;
        }
        loop_break_switch_break() : int {
            r : int = 0;
            i : int = 0;
            while(i < 10) {
                ++i;
                switch(i) {
                    case 3: break;
                    default: r += 1;
                }
                if(i == 5) break;
            }
            return r * 100 + i;
        }
        )SRC");
    REQUIRE(jit);

    auto loop_continue = jit->lookup_symbol<int(*)()>("loop_continue");
    REQUIRE(loop_continue != nullptr);
    CHECK(loop_continue() == 45);

    auto while_continue = jit->lookup_symbol<int(*)()>("while_continue");
    REQUIRE(while_continue != nullptr);
    CHECK(while_continue() == 1 + 100 + 3 + 100 + 4 + 100);

    auto loop_break_in_switch = jit->lookup_symbol<int(*)()>("loop_break_in_switch");
    REQUIRE(loop_break_in_switch != nullptr);
    CHECK(loop_break_in_switch() == 103);

    auto loop_break_switch_break = jit->lookup_symbol<int(*)()>("loop_break_switch_break");
    REQUIRE(loop_break_switch_break != nullptr);
    CHECK(loop_break_switch_break() == 405);
}

TEST_CASE("Switch: break and continue run scope cleanup and finally blocks", "[gen][switch][lifecycle][finally]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_06;
        g_ctors : int = 0;
        g_dtors : int = 0;
        g_finally : int = 0;

        struct Guard {
            Guard()  { ++g_ctors; }
            ~Guard() { ++g_dtors; }
        }

        scoped(x : int) : int {
            switch(x) {
                case 1: {
                    g : Guard;
                    break;
                }
                case 2: {
                    g : Guard;
                }
                default: break;
            }
            return g_dtors;
        }

        with_finally(x : int) : int {
            r : int = 0;
            switch(x) {
                case 1:
                    try {
                        r = 1;
                        break;
                    } finally {
                        ++g_finally;
                    }
                case 2:
                    r = 2;
            }
            return r;
        }

        loop_with_guard() : int {
            for(i : int = 0; i < 3; ++i) {
                switch(i) {
                    case 1: {
                        g : Guard;
                        continue;
                    }
                    default: break;
                }
            }
            return g_dtors;
        }

        ctors()   : int { return g_ctors; }
        dtors()   : int { return g_dtors; }
        finally_count() : int { return g_finally; }
        )SRC");
    REQUIRE(jit);

    auto scoped = jit->lookup_symbol<int(*)(int)>("scoped");
    auto with_finally = jit->lookup_symbol<int(*)(int)>("with_finally");
    auto loop_with_guard = jit->lookup_symbol<int(*)()>("loop_with_guard");
    auto ctors = jit->lookup_symbol<int(*)()>("ctors");
    auto dtors = jit->lookup_symbol<int(*)()>("dtors");
    auto finally_count = jit->lookup_symbol<int(*)()>("finally_count");
    REQUIRE(scoped != nullptr);
    REQUIRE(with_finally != nullptr);
    REQUIRE(loop_with_guard != nullptr);

    scoped(1);
    CHECK(ctors() == 1);
    CHECK(dtors() == 1);
    scoped(2);
    CHECK(ctors() == 2);
    CHECK(dtors() == 2);
    scoped(3);
    CHECK(ctors() == 2);

    CHECK(with_finally(1) == 1);
    CHECK(finally_count() == 1);
    CHECK(with_finally(2) == 2);
    CHECK(finally_count() == 1);

    loop_with_guard();
    CHECK(ctors() == 3);
    CHECK(dtors() == 3);
}

TEST_CASE("Switch: usable in a template function body", "[gen][switch][template]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_07;
        template<typename T>
        classify(x : T) : int {
            switch(x) {
                case 1: return 10;
                case 2:
                case 3: return 20;
                default: return 0;
            }
            return -1;
        }
        test() : int {
            return classify<int>(1) + classify<int>(3) + classify<int>(9);
        }
        )SRC");
    REQUIRE(jit);
    auto test_fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test_fn != nullptr);
    CHECK(test_fn() == 30);
}

TEST_CASE("Switch: rejected selector and case values", "[gen][switch][error]") {
    using k::diag::statement_diag;

    SECTION("float selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_01;
            f(x : float) : int { switch(x) { case 1: return 1; } return 0; }
        )SRC", statement_diag::ERR_SWITCH_SELECTOR_NOT_INTEGRAL);
    }
    SECTION("struct selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_02;
            struct S { a : int = 0; }
            f(x : S&) : int { switch(x) { case 1: return 1; } return 0; }
        )SRC", statement_diag::ERR_SWITCH_SELECTOR_NOT_INTEGRAL);
    }
    SECTION("non constant case value") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_03;
            f(x : int, y : int) : int { switch(x) { case y: return 1; } return 0; }
        )SRC", statement_diag::ERR_CASE_VALUE_NOT_CONSTANT);
    }
    SECTION("non integral case value") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_04;
            f(x : int) : int { switch(x) { case 1.5: return 1; } return 0; }
        )SRC", statement_diag::ERR_CASE_VALUE_NOT_INTEGRAL);
    }
    SECTION("case value out of range of the promoted selector type") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_05;
            f(x : int) : int { switch(x) { case 4294967296L: return 1; } return 0; }
        )SRC", statement_diag::ERR_CASE_VALUE_OUT_OF_RANGE);
    }
    SECTION("negative case value for an unsigned int selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_06;
            f(x : unsigned int) : int { switch(x) { case -1: return 1; } return 0; }
        )SRC", statement_diag::ERR_CASE_VALUE_OUT_OF_RANGE);
    }
    SECTION("duplicate case values") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_07;
            f(x : int) : int { switch(x) { case 1: return 1; case 2: return 2; case 1: return 3; } return 0; }
        )SRC", statement_diag::ERR_CASE_DUPLICATE_VALUE);
    }
    SECTION("duplicate case values after enum conversion") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_08;
            enum Color { RED = 1; GREEN; }
            f(x : int) : int { switch(x) { case Color::RED: return 1; case 1: return 2; } return 0; }
        )SRC", statement_diag::ERR_CASE_DUPLICATE_VALUE);
    }
    SECTION("enum entry of another enum") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_09;
            enum A { X; }
            enum B { Y; }
            f(x : A) : int { switch(x) { case B::Y: return 1; } return 0; }
        )SRC", statement_diag::ERR_CASE_VALUE_ENUM_MISMATCH);
    }
    SECTION("duplicate default") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_10;
            f(x : int) : int { switch(x) { default: return 1; case 1: return 2; default: return 3; } return 0; }
        )SRC", statement_diag::ERR_SWITCH_DUPLICATE_DEFAULT);
    }
    SECTION("nested switches may each have a default") {
        auto jit = gen_jit(R"SRC(
            module gen_switch_err_11;
            f(x : int, y : int) : int {
                switch(x) {
                    default:
                        switch(y) { default: return 1; }
                }
                return 0;
            }
        )SRC");
        REQUIRE(jit);
    }
}

TEST_CASE("Switch: misplaced labels, jumps and break/continue", "[gen][switch][error]") {
    using k::diag::model_diag;
    using k::diag::statement_diag;

    SECTION("case outside a switch") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_20;
            f(x : int) : int { case 1: return 1; return 0; }
        )SRC", model_diag::ERR_CASE_LABEL_NOT_IN_SWITCH);
    }
    SECTION("default outside a switch") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_21;
            f(x : int) : int { default: return 1; return 0; }
        )SRC", model_diag::ERR_DEFAULT_LABEL_NOT_IN_SWITCH);
    }
    SECTION("continue directly in a switch without loop") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_22;
            f(x : int) : int { switch(x) { case 1: continue; } return 0; }
        )SRC", model_diag::ERR_CONTINUE_NOT_IN_LOOP);
    }
    SECTION("break outside loop and switch") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_23;
            f(x : int) : int { if(x > 0) break; return 0; }
        )SRC", model_diag::ERR_BREAK_NOT_IN_LOOP);
    }
    SECTION("jump bypassing a labeled declaration") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_24;
            f(x : int) : int {
                switch(x) {
                    case 1: y : int = 1; return y;
                    case 2: return 2;
                }
                return 0;
            }
        )SRC", statement_diag::ERR_SWITCH_JUMP_BYPASSES_INIT);
    }
    SECTION("case label inside a lambda of a switch") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_24b;
            f(x : int) : int {
                switch(x) { default: { cb : !() = []() { case 1: return; }; cb(); } }
                return 0;
            }
        )SRC", model_diag::ERR_CASE_LABEL_NOT_IN_SWITCH);
    }
    SECTION("break inside a lambda of a switch") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_24c;
            f(x : int) : int {
                switch(x) { default: { cb : !() = []() { break; }; cb(); } }
                return 0;
            }
        )SRC", model_diag::ERR_BREAK_NOT_IN_LOOP);
    }
    SECTION("continue inside a lambda of a loop") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_24d;
            f() : int {
                i : int = 0;
                while(i < 3) { cb : !() = []() { continue; }; cb(); ++i; }
                return i;
            }
        )SRC", model_diag::ERR_CONTINUE_NOT_IN_LOOP);
    }
    SECTION("jump bypassing a variable initialization in the switch body") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_25;
            f(x : int) : int {
                switch(x) {
                    y : int = 1;
                    case 1: return y;
                }
                return 0;
            }
        )SRC", statement_diag::ERR_SWITCH_JUMP_BYPASSES_INIT);
    }
    SECTION("jump bypassing a variable initialization in a nested block") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_26;
            f(x : int) : int {
                switch(x) {
                    case 1: {
                        y : int = 1;
                        case 2: return y;
                    }
                }
                return 0;
            }
        )SRC", statement_diag::ERR_SWITCH_JUMP_BYPASSES_INIT);
    }
    SECTION("jump into a try body") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_27;
            f(x : int) : int {
                switch(x) {
                    case 1:
                        try {
                            case 2: return 1;
                        } finally {
                        }
                }
                return 0;
            }
        )SRC", statement_diag::ERR_SWITCH_JUMP_INTO_TRY);
    }
    SECTION("a switch inside a try body with its own labels is valid") {
        auto jit = gen_jit(R"SRC(
            module gen_switch_err_28;
            f(x : int) : int {
                try {
                    switch(x) { case 1: return 1; default: return 2; }
                } finally {
                }
                return 0;
            }
        )SRC");
        REQUIRE(jit);
    }
}

TEST_CASE("Switch: integral promotion of the selector", "[gen][switch]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_08;
        wide(x : unsigned byte) : int {
            switch(x) {
                case 256: return 1;
                case -1: return 2;
                case 255: return 3;
                default: return 0;
            }
            return -2;
        }
        flag(b : bool) : int {
            switch(b) { case 0: return 10; case 1: return 20; }
            return 0;
        }
        test() : int {
            return wide(255) * 100 + wide(0) * 10 + flag(true) + flag(false);
        }
        )SRC");
    REQUIRE(jit);
    auto test_fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test_fn != nullptr);
    CHECK(test_fn() == 330);
}

TEST_CASE("Switch: variable declaration directly after a label", "[gen][switch]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_09;
        f(x : int) : int {
            r : int = 0;
            switch(x) {
                default: r = 99; break;
                case 2: r += 1;
                case 1: y : int = 5; r += y;
            }
            return r;
        }
        g(x : int) : int {
            switch(x) {
                default: z : int = 7; return z;
            }
            return 0;
        }
        test() : int { return f(1) * 1000 + f(2) * 100 + f(3) + g(0); }
        )SRC");
    REQUIRE(jit);
    auto test_fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test_fn != nullptr);
    CHECK(test_fn() == 5000 + 600 + 99 + 7);
}

TEST_CASE("Switch: labeled static local", "[gen][switch][label-decl]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_11a;
        f(x : int) : int {
            r : int = 0;
            switch(x) {
                case 1: static s : int = 10;
                case 2: s += 1; r = s; break;
                default: r = 7;
            }
            return r;
        }
        test() : int { return f(1) * 100 + f(2) * 10 + f(3); }
        )SRC");
    REQUIRE(jit);
    auto test_fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test_fn != nullptr);
    CHECK(test_fn() == 11 * 100 + 12 * 10 + 7);
}

TEST_CASE("Switch: labeled threadlocal local", "[gen][switch][label-decl]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_11b;
        f(x : int) : int {
            r : int = 0;
            switch(x) {
                case 1: threadlocal t : int = 4;
                case 2: t += 1; r = t; break;
                default: r = 7;
            }
            return r;
        }
        test() : int { return f(1) * 100 + f(2) * 10 + f(3); }
        )SRC");
    REQUIRE(jit);
    auto test_fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test_fn != nullptr);
    CHECK(test_fn() == 5 * 100 + 6 * 10 + 7);
}

TEST_CASE("Switch: labeled alias", "[gen][switch][label-decl]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_11c;
        f(x : int) : int {
            r : int = 0;
            switch(x) {
                case 1: alias Num : int;
                case 2: { n : Num = 3; r = n; } break;
                default: r = 7;
            }
            return r;
        }
        test() : int { return f(1) * 100 + f(2) * 10 + f(3); }
        )SRC");
    REQUIRE(jit);
    auto test_fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test_fn != nullptr);
    CHECK(test_fn() == 3 * 100 + 3 * 10 + 7);
}

TEST_CASE("Switch: labeled using directive", "[gen][switch][label-decl]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_11d;
        namespace util { five() : int { return 5; } }
        f(x : int) : int {
            r : int = 0;
            switch(x) {
                case 1: using namespace util;
                case 2: r = five(); break;
                default: r = 7;
            }
            return r;
        }
        test() : int { return f(1) * 100 + f(2) * 10 + f(3); }
        )SRC");
    REQUIRE(jit);
    auto test_fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test_fn != nullptr);
    CHECK(test_fn() == 5 * 100 + 5 * 10 + 7);
}

TEST_CASE("Switch: labeled default declarations", "[gen][switch][label-decl]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_11e;
        f(x : int) : int {
            r : int = 0;
            switch(x) {
                case 1: r = 1; break;
                default: static d : int = 9; r = d;
            }
            return r;
        }
        test() : int { return f(1) * 100 + f(2) * 10 + f(3); }
        )SRC");
    REQUIRE(jit);
    auto test_fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test_fn != nullptr);
    CHECK(test_fn() == 1 * 100 + 9 * 10 + 9);
}

TEST_CASE("Switch: break and continue inside a nested lambda keep their own targets", "[gen][switch]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_10;
        test() : int {
            total : int = 0;
            for(i : int = 0; i < 3; ++i) {
                switch(i) {
                    case 1: {
                        cb : !() = []() {
                            n : int = 0;
                            while(true) { ++n; if(n == 2) { break; } }
                            switch(n) { case 2: break; default: n = 100; }
                        };
                        cb();
                        total += 10;
                        break;
                    }
                    default: total += 1;
                }
            }
            return total;
        }
        )SRC");
    REQUIRE(jit);
    auto test_fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test_fn != nullptr);
    CHECK(test_fn() == 12);
}

TEST_CASE("Switch: malformed syntax is rejected by the parser", "[gen][switch][error]") {
    using k::diag::parser_diag;

    SECTION("missing open parenthesis") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_30;
            f(x : int) : int { switch x { } return 0; }
        )SRC", parser_diag::ERR_SWITCH_EXPECT_OPEN_PAREN);
    }
    SECTION("case without colon") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_31;
            f(x : int) : int { switch(x) { case 1 return 1; } return 0; }
        )SRC", parser_diag::ERR_CASE_EXPECT_COLON);
    }
    SECTION("default without colon") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_32;
            f(x : int) : int { switch(x) { default return 1; } return 0; }
        )SRC", parser_diag::ERR_DEFAULT_LABEL_EXPECT_COLON);
    }
}

TEST_CASE("Switch: 128-bit selector keeps the full bit pattern of case values", "[gen][switch][width]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_13a;
        f(x : long long) : int {
            switch(x) {
                case -1LL: return 1;
                case 18446744073709551615ull: return 2;
                case 9223372036854775807L: return 3;
                case 0: return 4;
                default: return 9;
            }
        }
        g(x : unsigned long long) : int {
            switch(x) {
                case 18446744073709551615ull: return 1;
                case 0: return 2;
                case 5: return 3;
                default: return 9;
            }
        }
        t_minus_one() : int { v : long long = -1LL; return f(v); }
        t_u64_max() : int { v : long long = 18446744073709551615ull; return f(v); }
        t_i64_max() : int { v : long long = 9223372036854775807L; return f(v); }
        t_zero() : int { v : long long = 0; return f(v); }
        t_other() : int { v : long long = 7; return f(v); }
        t_u_max() : int { v : unsigned long long = 18446744073709551615ull; return g(v); }
        t_u_zero() : int { v : unsigned long long = 0; return g(v); }
        t_u_five() : int { v : unsigned long long = 5; return g(v); }
        t_u_other() : int { v : unsigned long long = 6; return g(v); }
        )SRC");
    REQUIRE(jit);
    auto call = [&](const char* name) {
        auto fn = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(fn != nullptr);
        return fn();
    };
    CHECK(call("t_minus_one") == 1);
    CHECK(call("t_u64_max") == 2);
    CHECK(call("t_i64_max") == 3);
    CHECK(call("t_zero") == 4);
    CHECK(call("t_other") == 9);
    CHECK(call("t_u_max") == 1);
    CHECK(call("t_u_zero") == 2);
    CHECK(call("t_u_five") == 3);
    CHECK(call("t_u_other") == 9);
}

TEST_CASE("Switch: case values at the width boundaries of every selector type", "[gen][switch][width]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_13b;
        fb(x : byte) : int {
            switch(x) { case 127: return 1; case -128: return 2; case 128: return 3; default: return 9; }
        }
        fu(x : unsigned byte) : int {
            switch(x) { case 255: return 1; case 0: return 2; case 256: return 3; default: return 9; }
        }
        fi(x : int) : int {
            switch(x) { case 2147483647: return 1; case -2147483647 - 1: return 2; default: return 9; }
        }
        fui(x : unsigned int) : int {
            switch(x) { case 4294967295u: return 1; case 0: return 2; default: return 9; }
        }
        fl(x : long) : int {
            switch(x) { case 9223372036854775807L: return 1; case -9223372036854775807L - 1L: return 2; default: return 9; }
        }
        ful(x : unsigned long) : int {
            switch(x) { case 18446744073709551615ull: return 1; case 0: return 2; default: return 9; }
        }
        t1() : int { v : byte = 127; return fb(v); }
        t2() : int { v : byte = -128; return fb(v); }
        t3() : int { v : unsigned byte = 255; return fu(v); }
        t4() : int { v : unsigned byte = 0; return fu(v); }
        t5() : int { v : int = 2147483647; return fi(v); }
        t6() : int { v : int = -2147483647 - 1; return fi(v); }
        t7() : int { v : unsigned int = 4294967295u; return fui(v); }
        t8() : int { v : long = 9223372036854775807L; return fl(v); }
        t9() : int { v : long = -9223372036854775807L - 1L; return fl(v); }
        t10() : int { v : unsigned long = 18446744073709551615ull; return ful(v); }
        t11() : int { v : unsigned long = 0; return ful(v); }
        )SRC");
    REQUIRE(jit);
    auto call = [&](const char* name) {
        auto fn = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(fn != nullptr);
        return fn();
    };
    CHECK(call("t1") == 1);
    CHECK(call("t2") == 2);
    CHECK(call("t3") == 1);
    CHECK(call("t4") == 2);
    CHECK(call("t5") == 1);
    CHECK(call("t6") == 2);
    CHECK(call("t7") == 1);
    CHECK(call("t8") == 1);
    CHECK(call("t9") == 2);
    CHECK(call("t10") == 1);
    CHECK(call("t11") == 2);
}

TEST_CASE("Switch: 128-bit selector rejected case values", "[gen][switch][width][error]") {
    using k::diag::statement_diag;

    SECTION("negative value on unsigned long long selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_40;
            f(x : unsigned long long) : int { switch(x) { case -1: return 1; } return 0; }
        )SRC", statement_diag::ERR_CASE_VALUE_OUT_OF_RANGE);
    }
    SECTION("duplicate value written with different literal types") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_41;
            f(x : long long) : int { switch(x) { case 5LL: return 1; case 5: return 2; } return 0; }
        )SRC", statement_diag::ERR_CASE_DUPLICATE_VALUE);
    }
    SECTION("duplicate negative value on long long selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_42;
            f(x : long long) : int { switch(x) { case -1: return 1; case -1LL: return 2; } return 0; }
        )SRC", statement_diag::ERR_CASE_DUPLICATE_VALUE);
    }
    SECTION("unsigned 64-bit maximum on a signed long selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_43;
            f(x : long) : int { switch(x) { case 18446744073709551615ull: return 1; } return 0; }
        )SRC", statement_diag::ERR_CASE_VALUE_OUT_OF_RANGE);
    }
    SECTION("negative value on unsigned long selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_44;
            f(x : unsigned long) : int { switch(x) { case -1L: return 1; } return 0; }
        )SRC", statement_diag::ERR_CASE_VALUE_OUT_OF_RANGE);
    }
}

TEST_CASE("Switch: labeled threadlocal side-effecting initializer runs on first access", "[gen][switch][label-decl]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_12;
        calls : int;
        make() : int { ++calls; return 10; }
        f(x : int) : int {
            r : int = 0;
            switch(x) {
                case 3: r = 1;
                case 1: threadlocal t : int = make(); r += t; break;
                case 2: r = 100; break;
                default: r = 7;
            }
            return r;
        }
        g(x : int) : int {
            r : int = 0;
            switch(x) {
                case 1: threadlocal u : int = make(); break;
                case 2: r = 5; break;
            }
            return r;
        }
        count() : int { return calls; }
        )SRC");
    REQUIRE(jit);
    auto f = jit->lookup_symbol<int(*)(int)>("f");
    auto g = jit->lookup_symbol<int(*)(int)>("g");
    auto count = jit->lookup_symbol<int(*)()>("count");
    REQUIRE(f != nullptr);
    REQUIRE(g != nullptr);
    REQUIRE(count != nullptr);
    CHECK(f(2) == 100);
    CHECK(f(0) == 7);
    CHECK(count() == 0);
    CHECK(g(2) == 5);
    CHECK(count() == 0);
    CHECK(f(3) == 11);
    CHECK(count() == 1);
    CHECK(f(1) == 10);
    CHECK(count() == 1);
    CHECK(g(1) == 0);
    CHECK(count() == 2);
}

TEST_CASE("Switch: 128-bit case values are matched exactly", "[gen][switch][width]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_14a;
        f(x : long long) : int {
            switch(x) {
                case 1ll << 100: return 1;
                case -(1ll << 100): return 2;
                case 170141183460469231731687303715884105727ll: return 3;
                case -170141183460469231731687303715884105728ll: return 4;
                case (1ll << 64) + 5ll: return 5;
                case 5ll: return 6;
                case -1ll: return 7;
                case 18446744073709551615ull: return 8;
                default: return 9;
            }
        }
        g(x : unsigned long long) : int {
            switch(x) {
                case 340282366920938463463374607431768211455ull: return 1;
                case 1ull << 127: return 2;
                case 1ull << 64: return 3;
                case 18446744073709551615ull: return 4;
                case 0: return 5;
                default: return 9;
            }
        }
        t1() : int { v : long long = 1ll << 100; return f(v); }
        t2() : int { v : long long = -(1ll << 100); return f(v); }
        t3() : int { v : long long = 170141183460469231731687303715884105727ll; return f(v); }
        t4() : int { v : long long = -170141183460469231731687303715884105728ll; return f(v); }
        t5() : int { v : long long = (1ll << 64) + 5ll; return f(v); }
        t6() : int { v : long long = 5ll; return f(v); }
        t7() : int { v : long long = -1ll; return f(v); }
        t8() : int { v : long long = 18446744073709551615ull; return f(v); }
        t9() : int { v : long long = 1ll << 101; return f(v); }
        u1() : int { v : unsigned long long = 340282366920938463463374607431768211455ull; return g(v); }
        u2() : int { v : unsigned long long = 1ull << 127; return g(v); }
        u3() : int { v : unsigned long long = 1ull << 64; return g(v); }
        u4() : int { v : unsigned long long = 18446744073709551615ull; return g(v); }
        u5() : int { v : unsigned long long = 0; return g(v); }
        u6() : int { v : unsigned long long = 1ull << 65; return g(v); }
        )SRC");
    REQUIRE(jit);
    auto call = [&](const char* name) {
        auto fn = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(fn != nullptr);
        return fn();
    };
    for(int i = 1; i <= 9; ++i) {
        INFO("t" << i);
        const int expected[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
        CHECK(call(("t" + std::to_string(i)).c_str()) == expected[i]);
    }
    CHECK(call("u1") == 1);
    CHECK(call("u2") == 2);
    CHECK(call("u3") == 3);
    CHECK(call("u4") == 4);
    CHECK(call("u5") == 5);
    CHECK(call("u6") == 9);
}

TEST_CASE("Switch: 128-bit case values range and duplicates", "[gen][switch][width][error]") {
    using k::diag::statement_diag;

    SECTION("128-bit unsigned maximum on a long long selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_50;
            f(x : long long) : int { switch(x) { case 340282366920938463463374607431768211455ull: return 1; } return 0; }
        )SRC", statement_diag::ERR_CASE_VALUE_OUT_OF_RANGE);
    }
    SECTION("negative 128-bit value on an unsigned long long selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_51;
            f(x : unsigned long long) : int { switch(x) { case -(1ll << 100): return 1; } return 0; }
        )SRC", statement_diag::ERR_CASE_VALUE_OUT_OF_RANGE);
    }
    SECTION("128-bit value on a long selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_52;
            f(x : long) : int { switch(x) { case 1ll << 100: return 1; } return 0; }
        )SRC", statement_diag::ERR_CASE_VALUE_OUT_OF_RANGE);
    }
    SECTION("duplicate wide values") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_53;
            f(x : long long) : int { switch(x) { case 1ll << 100: return 1; case 1267650600228229401496703205376ll: return 2; } return 0; }
        )SRC", statement_diag::ERR_CASE_DUPLICATE_VALUE);
    }
    SECTION("duplicate after conversion to the selector width") {
        expect_switch_diag(R"SRC(
            module gen_switch_err_54;
            f(x : unsigned long long) : int { switch(x) { case 7: return 1; case 7ull: return 2; } return 0; }
        )SRC", statement_diag::ERR_CASE_DUPLICATE_VALUE);
    }
}

TEST_CASE("Switch: variables declared directly under labels are destroyed at block exit", "[gen][switch][label-decl][lifecycle]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_15;
        g_ctors : int = 0;
        g_dtors : int = 0;

        struct Guard {
            Guard()  { ++g_ctors; }
            ~Guard() { ++g_dtors; }
        }
        struct Res {
            Res() { ++g_ctors; }
            ~Res() { ++g_dtors; }
        }
        class Boom : public Exception {
        public:
            Boom() : Exception(7) {}
        }

        reset() : int { g_ctors = 0; g_dtors = 0; return 0; }
        ctors() : int { return g_ctors; }
        dtors() : int { return g_dtors; }

        fall(x : int) : int {
            switch(x) {
                case 3: break;
                case 1:
                case 2: g : Guard; r : Res;
                    break;
            }
            return 0;
        }

        nested(x : int) : int {
            switch(x) {
                default: break;
                case 1:
                case 2: p : Res! = new Res();
                    break;
            }
            return 0;
        }

        early_return(x : int) : int {
            switch(x) {
                case 2: break;
                case 1: g : Guard;
                    return 5;
            }
            return 0;
        }

        in_loop() : int {
            for(i : int = 0; i < 3; ++i) {
                switch(i) {
                    default: break;
                    case 1: g : Guard;
                        continue;
                }
            }
            return 0;
        }

        thrown(x : int) : int {
            try {
                switch(x) {
                    case 2: break;
                    case 1: g : Guard;
                        throw Boom();
                }
            } catch (e : Boom&) {
                return 1;
            }
            return 0;
        }
        )SRC");
    REQUIRE(jit);
    auto call0 = [&](const char* name) {
        auto fn = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(fn != nullptr);
        return fn();
    };
    auto call1 = [&](const char* name, int arg) {
        auto fn = jit->lookup_symbol<int(*)(int)>(name);
        REQUIRE(fn != nullptr);
        return fn(arg);
    };

    // Consecutive labels share one declaration; every entering label destroys it.
    call0("reset");
    call1("fall", 1);
    CHECK(call0("ctors") == 2);
    CHECK(call0("dtors") == 2);
    call0("reset");
    call1("fall", 2);
    CHECK(call0("ctors") == 2);
    CHECK(call0("dtors") == 2);
    call0("reset");
    call1("fall", 3);
    CHECK(call0("ctors") == 0);
    CHECK(call0("dtors") == 0);

    // Consecutive labels, then an owner declared under a default label.
    call0("reset");
    call1("nested", 1);
    CHECK(call0("ctors") == 1);
    CHECK(call0("dtors") == 1);
    call0("reset");
    call1("nested", 2);
    CHECK(call0("ctors") == 1);
    CHECK(call0("dtors") == 1);
    call0("reset");
    call1("nested", 9);
    CHECK(call0("ctors") == 0);
    CHECK(call0("dtors") == 0);

    // return, continue and exception exits.
    call0("reset");
    CHECK(call1("early_return", 1) == 5);
    CHECK(call0("ctors") == 1);
    CHECK(call0("dtors") == 1);
    call0("reset");
    CHECK(call1("early_return", 2) == 0);
    CHECK(call0("dtors") == 0);
    call0("reset");
    call0("in_loop");
    CHECK(call0("ctors") == 1);
    CHECK(call0("dtors") == 1);
    call0("reset");
    CHECK(call1("thrown", 1) == 1);
    CHECK(call0("ctors") == 1);
    CHECK(call0("dtors") == 1);
    call0("reset");
    CHECK(call1("thrown", 2) == 0);
    CHECK(call0("dtors") == 0);
}

TEST_CASE("Switch: labeled variable declarations in a template function body", "[gen][switch][label-decl][template]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_16;
        g_dtors : int = 0;
        struct Guard {
            v : int = 1;
            ~Guard() { ++g_dtors; }
        }

        template<typename T>
        pick(x : T) : int {
            r : int = 0;
            switch(x) {
                default: r = 7;
                    break;
                case 1:
                case 2: b : int = 20; r = b + 1;
                    break;
            }
            return r;
        }
        template<typename T>
        pick_guard(x : T) : int {
            r : int = 0;
            switch(x) {
                default: r = 7;
                    break;
                case 3:
                case 4: g : Guard; r = g.v + 100;
                    break;
            }
            return r;
        }
        test() : int {
            return pick<int>(1) + pick<int>(2) + pick<int>(9)
                + pick_guard<int>(3) + pick_guard<int>(4) + pick_guard<int>(9);
        }
        dtors() : int { return g_dtors; }
        )SRC");
    REQUIRE(jit);
    auto test_fn = jit->lookup_symbol<int(*)()>("test");
    auto dtors = jit->lookup_symbol<int(*)()>("dtors");
    REQUIRE(test_fn != nullptr);
    REQUIRE(dtors != nullptr);
    CHECK(test_fn() == 21 + 21 + 7 + 101 + 101 + 7);
    CHECK(dtors() == 2);
}
