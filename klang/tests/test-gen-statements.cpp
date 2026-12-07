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

//
// Switch type cases
//

TEST_CASE("Switch type cases: mixed labels, source order, nullability and dynamic casts", "[gen][switch][switch-type]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_type_01;

        class Base {
            public val : int;
            public Base() : val(0) {}
            public dummy() : int { return 0; }
        }
        class DerivedA : public Base { public DerivedA() : Base() {} }
        class DerivedB : public Base { public DerivedB() : Base() {} }
        class Other { public Other() {} }

        // Most specific type first, bare name is the reference reading.
        by_ptr(p : Base*) : int {
            switch(p) {
                case DerivedA*: return 1;
                case DerivedB*: return 2;
                case Base*: return 3;
                default: return 4;
            }
        }
        // Null selector: nothing but a nullable label matches.
        nullable_last(p : Base*) : int {
            switch(p) {
                case DerivedA+: return 1;
                case Base+: return 2;
                case Base*: return 3;
                default: return 4;
            }
        }
        by_ref(b : Base&) : int {
            switch(b) {
                case DerivedA: return 1;
                case DerivedB&: return 2;
                case Base: return 3;
            }
            return 9;
        }
        // Source order wins over specificity: Base matches everything first.
        ordered(p : Base*) : int {
            switch(p) {
                case Base*: return 1;
                case DerivedA*: return 2;
                default: return 3;
            }
        }
        test_a() : int { a : DerivedA(); p : Base* = &a; r : Base& = a; return by_ptr(p) * 10 + by_ref(r); }
        test_b() : int { b : DerivedB(); p : Base* = &b; r : Base& = b; return by_ptr(p) * 10 + by_ref(r); }
        test_base() : int { b : Base(); p : Base* = &b; return by_ptr(p) * 10 + by_ref(b); }
        test_null() : int { return by_ptr(null) * 10 + nullable_last(null); }
        test_nonnull() : int { b : DerivedA(); p : Base* = &b; return nullable_last(p); }
        test_order() : int { a : DerivedA(); p : Base* = &a; return ordered(p) * 10 + ordered(null); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_a")() == 11);
    CHECK(jit->lookup_symbol<int(*)()>("test_b")() == 22);
    CHECK(jit->lookup_symbol<int(*)()>("test_base")() == 33);
    CHECK(jit->lookup_symbol<int(*)()>("test_null")() == 13);
    CHECK(jit->lookup_symbol<int(*)()>("test_nonnull")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("test_order")() == 11);
}

TEST_CASE("Switch type cases: value cases, evaluation, fallthrough, break and nesting", "[gen][switch][switch-type]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_type_02;

        calls : int = 0;

        class Base { public Base() {} public dummy() : int { return 0; } }
        class Derived : public Base { public Derived() : Base() {} }
        class Sibling : public Base { public Sibling() : Base() {} }
        enum Kind { A; B; }

        keep(p : Base*) : Base* { ++calls; return p; }

        // The selector is evaluated once, labels fall through and break leaves the switch.
        flow(p : Base*) : int {
            r : int = 0;
            switch(keep(p)) {
                case Sibling*: r += 1;
                case Derived*: r += 10;
                    break;
                case Base*: r += 100;
                default: r += 1000;
            }
            return r;
        }
        // A nested switch with an integral selector inside a type case.
        nested(p : Base*, x : int) : int {
            switch(p) {
                case Derived*:
                    switch(x) {
                        case 1: return 11;
                        case 2: return 12;
                    }
                    return 10;
                case Base*: return 20;
            }
            return 0;
        }
        // Enum constants and enum types are told apart by what the name resolves to.
        kinds(k : Kind) : int {
            switch(k) {
                case Kind::A: return 1;
                case Kind: return 2;
            }
            return 0;
        }
        test_flow() : int {
            d : Derived(); s : Sibling();
            pd : Base* = &d; ps : Base* = &s;
            return flow(pd) + flow(ps) * 1000 + flow(null) * 100000;
        }
        test_calls() : int { calls = 0; d : Derived(); pd : Base* = &d; flow(pd); flow(null); return calls; }
        test_nested() : int { d : Derived(); b : Base(); pd : Base* = &d; pb : Base* = &b; return nested(pd, 2) * 1000 + nested(pd, 3) * 100 + nested(pb, 1) + nested(null, 1); }
        test_kinds() : int { return kinds(Kind::A) * 10 + kinds(Kind::B); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_flow")() == 10 + 11 * 1000 + 11 * 100000);
    CHECK(jit->lookup_symbol<int(*)()>("test_calls")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("test_nested")() == 12 * 1000 + 10 * 100 + 20 + 11);
    CHECK(jit->lookup_symbol<int(*)()>("test_kinds")() == 12);
}

TEST_CASE("Switch type cases: constness, interfaces and templates", "[gen][switch][switch-type]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_type_03;

        interface Shape { area() : int; }
        interface Named { id() : int; }
        class Square : Shape, Named {
            public Square() {}
            override area() : int { return 4; }
            override id() : int { return 7; }
        }
        class Circle : Shape {
            public Circle() {}
            override area() : int { return 3; }
        }

        // Interface cross-cast uses the dynamic object.
        cross(s : Shape*) : int {
            switch(s) {
                case Named*: return 1;
                case Circle*: return 2;
                default: return 3;
            }
        }
        // A const selector can be matched by const labels.
        const_labels(s : const Shape*) : int {
            switch(s) {
                case const Square*: return 1;
                case const Shape*: return 2;
            }
            return 0;
        }
        template<typename T>
        is_a(s : Shape*) : int {
            switch(s) {
                case T*: return 1;
                default: return 0;
            }
        }
        test_cross() : int {
            q : Square(); c : Circle();
            pq : Shape* = &q; pc : Shape* = &c;
            return cross(pq) * 100 + cross(pc) * 10 + cross(null);
        }
        test_const() : int { q : Square(); c : Circle(); pq : const Shape* = &q; pc : const Shape* = &c; return const_labels(pq) * 10 + const_labels(pc); }
        test_template() : int {
            q : Square(); c : Circle();
            pq : Shape* = &q; pc : Shape* = &c;
            return is_a<Square>(pq) * 100 + is_a<Square>(pc) * 10 + is_a<Circle>(pc);
        }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_cross")() == 100 + 20 + 1);
    CHECK(jit->lookup_symbol<int(*)()>("test_const")() == 12);
    CHECK(jit->lookup_symbol<int(*)()>("test_template")() == 101);
}

TEST_CASE("Switch type cases: diagnostics", "[gen][switch][switch-type]") {
    SECTION("Case null with a non-nullable selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_type_err_02;
            class A { public A() {} public f() : int { return 0; } }
            t(p : A+) : int { switch(p) { case null: return 1; } return 0; }
            )SRC", k::diag::statement_diag::ERR_SWITCH_SELECTOR_NOT_INTEGRAL);
    }
    SECTION("Duplicate case null") {
        expect_switch_diag(R"SRC(
            module gen_switch_type_err_06;
            class A { public A() {} public f() : int { return 0; } }
            t(p : A*) : int { switch(p) { case null: return 1; case null: return 2; } return 0; }
            )SRC", k::diag::statement_diag::ERR_CASE_DUPLICATE_VALUE);
    }
    SECTION("Unknown bare name keeps the unresolved identifier diagnostic") {
        expect_switch_diag(R"SRC(
            module gen_switch_type_err_03;
            class A { public A() {} public f() : int { return 0; } }
            t(p : A*) : int { switch(p) { case Missing: return 1; } return 0; }
            )SRC", k::diag::symbol_diag::ERR_UNRESOLVED_IDENTIFIER);
    }
    SECTION("Unknown type with an addresser") {
        expect_switch_diag(R"SRC(
            module gen_switch_type_err_07;
            class A { public A() {} public f() : int { return 0; } }
            t(p : A*) : int { switch(p) { case Missing*: return 1; } return 0; }
            )SRC", k::diag::statement_diag::ERR_CASE_TYPE_UNRESOLVED);
    }
    SECTION("Value case with a class selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_type_err_04;
            class A { public A() {} public f() : int { return 0; } }
            t(p : A*) : int { switch(p) { case A*: return 1; case 2: return 2; } return 0; }
            )SRC", k::diag::statement_diag::ERR_SWITCH_SELECTOR_NOT_INTEGRAL);
    }
}

TEST_CASE("Switch type cases: case null, const never matching, struct values and T versus T&", "[gen][switch][switch-type]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_type_04;

        class Base { public Base() {} public dummy() : int { return 0; } }
        class Derived : public Base { public Derived() : Base() {} }

        make() : Derived { return Derived(); }
        make_base() : Base { return Base(); }

        // 'case null' mixes with type labels in source order.
        with_null(p : Base*) : int {
            switch(p) {
                case null: return 1;
                case Derived*: return 2;
                case Base*: return 3;
            }
            return 0;
        }
        null_after(p : Base*) : int {
            switch(p) {
                case Derived&: return 2;
                case null: return 1;
                default: return 3;
            }
        }
        null_view(p : Base?) : int {
            switch(p) { case null: return 1; case Base: return 2; }
            return 0;
        }
        // A const selector never matches a non-const label, whatever the dynamic type.
        const_sel(p : const Base*) : int {
            switch(p) {
                case Derived*: return 1;
                case const Derived*: return 2;
                default: return 3;
            }
        }
        // A non-const selector matches const labels.
        nonconst_sel(p : Base*) : int {
            switch(p) {
                case const Derived*: return 1;
                default: return 2;
            }
        }
        // Struct variables are matched through references; a value never matches a derived label.
        by_var(d : Derived&) : int {
            switch(d) {
                case Base: return 1;
            }
            return 0;
        }
        by_value() : int {
            switch(make()) {
                case Derived: return 1;
                case Base: return 2;
            }
            return 0;
        }
        by_base_rvalue() : int {
            switch(make_base()) {
                case Derived: return 1;
                case Base: return 2;
            }
            return 0;
        }
        by_base_value() : int {
            b : Base();
            switch(b) {
                case Derived: return 1;
                case Base: return 2;
            }
            return 0;
        }
        // 'case T' and 'case T&' are the same test.
        same_ref(p : Base*) : int {
            switch(p) {
                case Derived: return 1;
                case Derived&: return 2;
                default: return 3;
            }
        }
        test_null() : int { d : Derived(); p : Base* = &d; return with_null(null) * 100 + with_null(p) * 10 + null_after(null); }
        test_null_after() : int { d : Derived(); p : Base* = &d; return null_after(p) * 10 + null_after(null); }
        test_view() : int { d : Derived(); v : Base? = &d; n : Base? = null; return null_view(v) * 10 + null_view(n); }
        test_const() : int { d : Derived(); cp : const Base* = &d; p : Base* = &d; return const_sel(cp) * 10 + nonconst_sel(p); }
        test_var() : int { d : Derived(); return by_var(d); }
        test_value() : int { return by_value() * 100 + by_base_rvalue() * 10 + by_base_value(); }
        test_same() : int { d : Derived(); b : Base(); pd : Base* = &d; pb : Base* = &b; return same_ref(pd) * 10 + same_ref(pb); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_null")() == 100 + 20 + 1);
    CHECK(jit->lookup_symbol<int(*)()>("test_null_after")() == 21);
    CHECK(jit->lookup_symbol<int(*)()>("test_view")() == 21);
    CHECK(jit->lookup_symbol<int(*)()>("test_const")() == 21);
    CHECK(jit->lookup_symbol<int(*)()>("test_var")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("test_value")() == 122);
    CHECK(jit->lookup_symbol<int(*)()>("test_same")() == 13);
}

TEST_CASE("Switch type cases: castless types never match, default placement and single evaluation", "[gen][switch][switch-type]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_type_05;

        calls : int = 0;

        class A { public A() {} public f() : int { return 0; } }
        class B { public B() {} }
        class Child : public A { public Child() : A() {} }

        pick() : A* { ++calls; return null; }

        // Unrelated classes and different primitive types are plain non-matches.
        unrelated(p : A*) : int {
            switch(p) {
                case B*: return 1;
                case B: return 2;
                default: return 3;
            }
        }
        // No numeric conversion is applied by a type test; the integral value labels still apply.
        primitives(x : int) : int {
            switch(x) {
                case long: return 1;
                case float: return 2;
                case A: return 3;
                case 5: return 5;
                case int: return 4;
            }
            return 0;
        }
        // A default placed first only applies when nothing else matches.
        default_first(p : A*) : int {
            switch(p) {
                default: return 9;
                case B*: return 1;
                case Child*: return 2;
            }
            return 0;
        }
        // The selector expression is evaluated exactly once whatever the number of labels.
        once() : int {
            switch(pick()) {
                case B*: return 1;
                case Child*: return 2;
                case A+: return 3;
                case null: return 4;
            }
            return 0;
        }
        test_unrelated() : int { a : A(); p : A* = &a; return unrelated(p); }
        test_primitives() : int { return primitives(5) * 10 + primitives(6); }
        test_default() : int { a : A(); c : Child(); pa : A* = &a; pc : A* = &c; return default_first(pa) * 100 + default_first(pc) * 10 + default_first(null); }
        test_once() : int { calls = 0; r : int = once(); return r * 10 + calls; }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_unrelated")() == 3);
    CHECK(jit->lookup_symbol<int(*)()>("test_primitives")() == 54);
    CHECK(jit->lookup_symbol<int(*)()>("test_default")() == 900 + 20 + 2);
    CHECK(jit->lookup_symbol<int(*)()>("test_once")() == 2 * 10 + 1);
}

TEST_CASE("Switch type cases: a null selector only matches nullable labels it can be cast to", "[gen][switch][switch-type]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_type_06;

        class A { public A() {} public f() : int { return 0; } }
        class B { public B() {} }
        class Child : public A { public Child() : A() {} }

        // Unrelated label first: the null selector skips it and reaches the compatible one.
        unrelated_first(p : A*) : int {
            switch(p) {
                case B*: return 1;
                case B?: return 2;
                case Child*: return 3;
                default: return 4;
            }
        }
        unrelated_only(p : A*) : int {
            switch(p) {
                case B*: return 1;
                case B?: return 2;
                default: return 4;
            }
        }
        // A const selector is never cast to a non-const label, null or not.
        const_null(p : const A*) : int {
            switch(p) {
                case A*: return 1;
                case Child*: return 2;
                case const Child*: return 3;
                default: return 4;
            }
        }
        const_null_ok(p : const A*) : int {
            switch(p) {
                case const A*: return 1;
                default: return 4;
            }
        }
        // A non-const null selector can be cast to a const label.
        nonconst_null(p : A*) : int {
            switch(p) {
                case const A*: return 1;
                default: return 4;
            }
        }
        test_first() : int { return unrelated_first(null); }
        test_only() : int { return unrelated_only(null); }
        test_const() : int { return const_null(null) * 100 + const_null_ok(null) * 10 + nonconst_null(null); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_first")() == 3);
    CHECK(jit->lookup_symbol<int(*)()>("test_only")() == 4);
    CHECK(jit->lookup_symbol<int(*)()>("test_const")() == 300 + 10 + 1);
}

TEST_CASE("Switch type cases: unions, arrays, callables and owners are tested by identity", "[gen][switch][switch-type]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_type_07;

        union Storage { empty : byte; value : int; }
        union Other { empty : byte; value : long; }
        alias F : (int):int;
        class Res { public Res() {} public f() : int { return 0; } }

        on_union(s : Storage&) : int {
            switch(s) {
                case Other: return 1;
                case Res: return 2;
                case Storage: return 3;
            }
            return 0;
        }
        on_array() : int {
            a : int[3] {1, 2, 3};
            switch(a) {
                case int[4]: return 1;
                case long[3]: return 2;
                case int: return 3;
                case int[3]: return 4;
            }
            return 0;
        }
        on_callable(f : F) : int {
            switch(f) {
                case int: return 1;
                case Res: return 2;
                case F: return 3;
            }
            return 0;
        }
        on_owner() : int {
            o : Res! = new Res();
            switch(o) {
                case Res!: return 2;
                default: return 3;
            }
        }
        twice(x : int) : int { return x + 1; }
        test_union() : int { s : Storage; return on_union(s); }
        test_array() : int { return on_array(); }
        test_callable() : int { return on_callable(twice); }
        test_owner() : int { return on_owner(); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_union")() == 3);
    CHECK(jit->lookup_symbol<int(*)()>("test_array")() == 4);
    CHECK(jit->lookup_symbol<int(*)()>("test_callable")() == 3);
    CHECK(jit->lookup_symbol<int(*)()>("test_owner")() == 2);
}

TEST_CASE("Switch type cases: owner selectors are observed without being moved", "[gen][switch][switch-type]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_type_08;

        class Base {
            public val : int;
            public Base() : val(5) {}
            public dummy() : int { return 0; }
        }
        class Derived : public Base { public Derived() : Base() {} }
        class Other { public Other() {} }

        // Static upcast through the owner slot.
        upcast() : int {
            o : Derived! = new Derived();
            a : int = 0;
            switch(o) {
                case Other*: a = 1; break;
                case Base*: a = 2; break;
                default: a = 3;
            }
            return a * 10 + o->val;
        }
        // Dynamic downcast and exact owner identity, in source order.
        downcast() : int {
            o : Base! = new Derived();
            switch(o) {
                case Derived!: return 1;
                case Other+: return 2;
                case Derived+: return o->val + 10;
                default: return 4;
            }
        }
        // A different owner type would move the object: never a match.
        other_owner() : int {
            o : Derived! = new Derived();
            switch(o) {
                case Base!: return 1;
                case Base+: return 2;
                default: return 3;
            }
        }
        // A null owner only matches nullable labels it can be cast to.
        null_owner() : int {
            o : Base!;
            a : int = 0;
            switch(o) {
                case Base+: a = 1; break;
                case Other?: a = 2; break;
                case Base*: a = 3; break;
                default: a = 4;
            }
            return a;
        }
        // The object stays alive after the tests: it is used then destroyed once at scope exit.
        reuse() : int {
            o : Derived! = new Derived();
            r : int = 0;
            switch(o) {
                case Derived+: r = 1;
                case Base+: r += 2; break;
                default: r = 9;
            }
            return r * 10 + o->val;
        }
        const_owner() : int {
            o : const Derived! = new Derived();
            switch(o) {
                case Base*: return 1;
                case const Base*: return 2;
                default: return 3;
            }
        }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("upcast")() == 25);
    CHECK(jit->lookup_symbol<int(*)()>("downcast")() == 15);
    CHECK(jit->lookup_symbol<int(*)()>("other_owner")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("null_owner")() == 3);
    CHECK(jit->lookup_symbol<int(*)()>("reuse")() == 35);
    CHECK(jit->lookup_symbol<int(*)()>("const_owner")() == 2);
}

TEST_CASE("Switch type cases: drain selectors match like references and as-is observers", "[gen][switch][switch-type]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_type_09;

        struct Pt {
            x : int = 0;
            Pt(ax : int) { x = ax; }
        }
        struct Other { y : int = 0; Other() {} }
        struct Base { a : int = 1; Base() {} }
        struct Derived : public Base { b : int = 2; Derived() {} }

        on_drain(p : Pt#) : int {
            switch(p) {
                case Other: return 1;
                case Pt*: return 2;
                case Pt#: return 3 + p.x;
                default: return 9;
            }
        }
        on_drain_link(p : Pt#) : int {
            switch(p) {
                case Pt+: return 4 + p.x;
                default: return 9;
            }
        }
        on_ref(r : Pt&) : int {
            switch(r) {
                case Pt#: return 1;
                case Pt: return 2 + r.x;
                default: return 9;
            }
        }
        // A drain converts to a reference or a drain by struct upcast, but to a link or a view only as is.
        up_ref(d : Derived#) : int {
            switch(d) {
                case Other: return 1;
                case Base+: return 2;
                case Base?: return 3;
                case Derived?: return 4;
                default: return 9;
            }
        }
        up_ref2(d : Derived#) : int {
            switch(d) {
                case Base: return 5;
                default: return 9;
            }
        }
        up_drain(d : Derived#) : int {
            switch(d) {
                case Base#: return 6;
                default: return 9;
            }
        }
        test_up_ref() : int { d : Derived; return up_ref(#d); }
        test_up_ref2() : int { d : Derived; return up_ref2(#d); }
        test_up_drain() : int { d : Derived; return up_drain(#d); }
        test_drain() : int { pt : Pt(10); return on_drain(#pt); }
        test_drain_link() : int { pt : Pt(10); return on_drain_link(#pt); }
        test_ref() : int { pt : Pt(10); return on_ref(pt); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_drain")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("test_up_ref")() == 4);
    CHECK(jit->lookup_symbol<int(*)()>("test_up_ref2")() == 5);
    CHECK(jit->lookup_symbol<int(*)()>("test_up_drain")() == 6);
    CHECK(jit->lookup_symbol<int(*)()>("test_drain_link")() == 14);
    CHECK(jit->lookup_symbol<int(*)()>("test_ref")() == 12);
}

TEST_CASE("Switch type cases: callable labels follow the callable conversion rules", "[gen][switch][switch-type]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_type_10;

        struct Base { a : int; }
        struct Derived : public Base { b : int; }
        struct Other { c : int; }

        alias FromDerived : +(Derived+):int;
        alias FromBase : +(Base+):int;
        alias FromOther : +(Other+):int;
        alias IntLong : +(int):long;
        alias IntInt : +(int):int;
        alias MaybeFn : *(int):int;

        take_base(x : Base+) : int { return x->a; }
        take_derived(x : Derived+) : int { return x->b; }
        inc(x : int) : int { return x + 1; }

        // A callable taking a Base also accepts a Derived: contravariance matches.
        contra(g : FromBase) : int {
            switch(g) {
                case FromOther: return 1;
                case IntInt: return 2;
                case FromDerived: return 3;
                default: return 4;
            }
        }
        // The other direction is not a conversion: no match.
        wrong_way(g : FromDerived) : int {
            switch(g) {
                case FromBase: return 1;
                default: return 2;
            }
        }
        // No primitive widening.
        widening(g : IntInt) : int {
            switch(g) {
                case IntLong: return 1;
                case IntInt: return 2;
                default: return 3;
            }
        }
        // A nullable callable only matches a non-null label when it is bound.
        maybe(f : MaybeFn) : int {
            switch(f) {
                case IntInt: return 1;
                default: return 2;
            }
        }
        maybe_same(f : MaybeFn) : int {
            switch(f) {
                case MaybeFn: return 1;
                default: return 2;
            }
        }
        test_contra() : int { return contra(take_base); }
        test_wrong_way() : int { return wrong_way(take_derived); }
        test_widening() : int { return widening(inc); }
        test_maybe_bound() : int { return maybe(inc); }
        test_maybe_null() : int { f : MaybeFn; return maybe(f); }
        test_maybe_same_null() : int { f : MaybeFn; return maybe_same(f); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_contra")() == 3);
    CHECK(jit->lookup_symbol<int(*)()>("test_wrong_way")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("test_widening")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("test_maybe_bound")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("test_maybe_null")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("test_maybe_same_null")() == 1);
}

TEST_CASE("Switch type cases: a temporary owner selector is held until the switch ends", "[gen][switch][switch-type]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_type_11;
        g_ctors : int = 0;
        g_dtors : int = 0;
        g_calls : int = 0;

        class Boom : public Exception {
        public:
            Boom() : Exception(7) {}
        }
        class Base {
            public Base() { ++g_ctors; }
            ~Base() { ++g_dtors; }
            f() : int { return 1; }
        }
        class Derived : public Base {
            public Derived() : Base() {}
            override f() : int { return 2; }
        }
        class Other {
            public Other() { ++g_ctors; }
            ~Other() { ++g_dtors; }
        }

        reset() : int { g_ctors = 0; g_dtors = 0; g_calls = 0; return 0; }
        ctors() : int { return g_ctors; }
        dtors() : int { return g_dtors; }
        calls() : int { return g_calls; }

        make(kind : int) : Base! {
            ++g_calls;
            if(kind == 0) { return new Base(); }
            return new Derived();
        }
        make_null() : Base! { ++g_calls; r : Base!; return r; }

        // First match in source order, destroyed once.
        pick(kind : int) : int {
            switch(make(kind)) {
                case Other*: return 10;
                case Derived*: return 20;
                case Base*: return 30;
                default: return 40;
            }
        }
        // No label matches: the default branch and the end of the switch.
        no_match() : int {
            r : int = 0;
            switch(make(1)) {
                case Other*: r = 1; break;
                default: r = 2;
            }
            return r;
        }
        no_label() : int {
            switch(make(0)) {
                case Other*: return 1;
            }
            return 0;
        }
        // Fallthrough and break inside the body.
        fall(kind : int) : int {
            r : int = 0;
            switch(make(kind)) {
                case Derived*: r += 1;
                case Base*: r += 10; break;
                default: r += 100;
            }
            return r + 1000;
        }
        // continue in an enclosing loop destroys one object per iteration.
        loop() : int {
            r : int = 0;
            for(i : int = 0; i < 3; ++i) {
                switch(make(i % 2)) {
                    case Derived*: r += 1; continue;
                    default: r += 10;
                }
                r += 100;
            }
            return r;
        }
        // A null owner matches only a nullable label type compatible with the owned type.
        null_owner() : int {
            switch(make_null()) {
                case Other*: return 1;
                case Base: return 2;
                case Base*: return 3;
                default: return 4;
            }
        }
        thrown(kind : int) : int {
            try {
                switch(make(kind)) {
                    case Derived*: throw Boom();
                    default: throw Boom();
                }
            } catch(e : Boom&) {
                return 1;
            }
            return 0;
        }
        explode() : Base! { throw Boom(); }
        // An exception raised by the selector expression itself creates nothing to destroy.
        thrown_selector() : int {
            try {
                switch(explode()) {
                    case Base*: return 2;
                }
            } catch(e : Boom&) {
                return 1;
            }
            return 0;
        }
        // The destructor runs before the code following the switch.
        before_end() : int {
            switch(make(1)) {
                case Derived*: break;
            }
            return g_dtors;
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
    auto balanced = [&](int created) {
        CHECK(call0("calls") == created);
        CHECK(call0("ctors") == created);
        CHECK(call0("dtors") == created);
        call0("reset");
    };

    call0("reset");
    CHECK(call1("pick", 0) == 30);
    balanced(1);
    CHECK(call1("pick", 1) == 20);
    balanced(1);
    CHECK(call0("no_match") == 2);
    balanced(1);
    CHECK(call0("no_label") == 0);
    balanced(1);
    CHECK(call1("fall", 1) == 1011);
    balanced(1);
    CHECK(call1("fall", 0) == 1010);
    balanced(1);
    CHECK(call0("loop") == 221);
    balanced(3);
    CHECK(call0("null_owner") == 3);
    CHECK(call0("calls") == 1);
    CHECK(call0("dtors") == 0);
    call0("reset");
    CHECK(call1("thrown", 1) == 1);
    balanced(1);
    CHECK(call1("thrown", 0) == 1);
    balanced(1);
    CHECK(call0("thrown_selector") == 1);
    CHECK(call0("ctors") == 0);
    CHECK(call0("dtors") == 0);
    call0("reset");
    CHECK(call0("before_end") == 1);
    balanced(1);
}

//
// Switch condition variables
//

TEST_CASE("Switch: header variables with and without explicit selector", "[gen][switch][cond-var]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_cv_01;
        g_order : int = 0;
        step(v : int) : int { g_order = g_order * 10 + v; return v; }

        omitted(x : int) : int {
            switch(a : int = x) {
                case 1: return 10 + a;
                case 2: return 20 + a;
                default: return -a;
            }
            return 0;
        }

        selector(x : int) : int {
            switch(a : int = x; b : int = a + 1; b * 2) {
                case 4: return a;
                default: return a + b;
            }
            return 0;
        }

        scoped(x : int) : int {
            r : int = 0;
            switch(a : int = x; b : int = a * 3) {
                case 3: r = a + b;
                case 6: r += a;
                    break;
                default: r = b;
            }
            return r;
        }

        order() : int {
            g_order = 0;
            switch(a : int = step(1); b : int = step(2) + a; step(3)) {
                case 3: break;
                default: break;
            }
            return g_order;
        }

        plain(x : int) : int {
            switch(x) { case 5: return 1; default: return 0; }
            return 2;
        }
        )SRC");
    REQUIRE(jit);
    auto f1 = [&](const char* n) { auto f = jit->lookup_symbol<int(*)(int)>(n); REQUIRE(f != nullptr); return f; };
    CHECK(f1("omitted")(1) == 11);
    CHECK(f1("omitted")(2) == 22);
    CHECK(f1("omitted")(7) == -7);
    CHECK(f1("selector")(1) == 1);
    CHECK(f1("selector")(5) == 11);
    CHECK(f1("scoped")(1) == 5);
    CHECK(f1("scoped")(2) == 2);
    CHECK(f1("scoped")(5) == 15);
    CHECK(f1("plain")(5) == 1);
    auto order = jit->lookup_symbol<int(*)()>("order");
    REQUIRE(order != nullptr);
    CHECK(order() == 123);
}

TEST_CASE("Switch: header variables scope and syntax errors", "[gen][switch][cond-var][error]") {
    using k::diag::parser_diag;

    SECTION("trailing semicolon without selector") {
        expect_switch_diag(R"SRC(
            module gen_switch_cv_err_01;
            f(x : int) : int { switch(a : int = x;) { default: return a; } return 0; }
        )SRC", parser_diag::ERR_SWITCH_EXPECT_SELECTOR);
    }
    SECTION("missing close parenthesis after declaration") {
        expect_switch_diag(R"SRC(
            module gen_switch_cv_err_02;
            f(x : int) : int { switch(a : int = x { default: return a; } return 0; }
        )SRC", parser_diag::ERR_SWITCH_EXPECT_CLOSE_PAREN);
    }
    SECTION("variable is not visible after the switch") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
            module gen_switch_cv_err_03;
            f(x : int) : int { switch(a : int = x) { default: break; } return a; }
        )SRC"), k::log::compiler_error);
    }
}

TEST_CASE("Switch: header variables with type switch and null", "[gen][switch][cond-var]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_cv_02;
        class Base { public Base() {} public dummy() : int { return 0; } }
        class Derived : public Base { public Derived() : Base() {} }
        class Sibling : public Base { public Sibling() : Base() {} }

        make(k : int) : Base! {
            if(k == 1) { return new Derived(); }
            if(k == 2) { return new Sibling(); }
            if(k == 3) { return new Base(); }
            r : Base!;
            return r;
        }

        kind(k : int) : int {
            switch(o : Base! = make(k); q : Base* = o) {
                case null: return 0;
                case Derived*: return 1;
                case Sibling*: return 2;
                default: return 3;
            }
            return -1;
        }

        kind_ptr(p : Base*) : int {
            switch(q : Base* = p) {
                case null: return 0;
                case Derived*: return 1;
                default: return 3;
            }
            return -1;
        }
        )SRC");
    REQUIRE(jit);
    auto kind = jit->lookup_symbol<int(*)(int)>("kind");
    auto kind_ptr = jit->lookup_symbol<int(*)(void*)>("kind_ptr");
    REQUIRE(kind != nullptr);
    REQUIRE(kind_ptr != nullptr);
    CHECK(kind(0) == 0);
    CHECK(kind(1) == 1);
    CHECK(kind(2) == 2);
    CHECK(kind(3) == 3);
    CHECK(kind_ptr(nullptr) == 0);
}

TEST_CASE("Switch: header variables are destroyed in reverse order on every exit", "[gen][switch][cond-var][lifecycle]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_cv_03;
        g_log : int = 0;
        g_live : int = 0;
        note(v : int) { g_log = g_log * 10 + v; }

        class Boom : public Exception {
        public:
            Boom() : Exception(7) {}
        }
        class Node {
        public:
            id : int;
            Node(i : int) { id = i; ++g_live; }
            ~Node() { note(id); --g_live; }
        }
        make_node(i : int) : Node! { return new Node(i); }
        struct Guard {
            id : int;
            Guard(i : int) { id = i; ++g_live; }
            ~Guard() { note(id); --g_live; }
        }
        mk(i : int, fail : int) : int { if(i == fail) throw Boom(); return i; }

        reset() { g_log = 0; g_live = 0; }
        log()  : int { return g_log; }
        live() : int { return g_live; }

        normal() : int {
            switch(a : Guard = Guard(1); b : Guard = Guard(2); a.id + b.id) {
                case 3: note(9);
                default: break;
            }
            return 0;
        }

        by_break(x : int) : int {
            switch(a : Guard = Guard(1); b : Guard = Guard(2); c : int = 2) {
                case 2: note(8); break;
                default: break;
            }
            return 0;
        }

        by_return() : int {
            switch(a : Guard = Guard(1); b : Guard = Guard(2); 5) {
                default: return 7;
            }
            return 0;
        }

        by_continue() : int {
            for(i : int = 0; i < 2; ++i) {
                switch(a : Guard = Guard(1); b : Guard = Guard(2); i) {
                    default: continue;
                }
            }
            return 0;
        }

        by_body_throw() : int {
            try {
                switch(a : Guard = Guard(1); b : Guard = Guard(2); 0) {
                    default: throw Boom();
                }
            } catch (e : Boom&) {
                return 1;
            }
            return 0;
        }

        partial(fail : int) : int {
            try {
                switch(a : Guard = Guard(mk(1, fail)); b : Guard = Guard(mk(2, fail)); 0) {
                    default: break;
                }
            } catch (e : Boom&) {
                return 1;
            }
            return 0;
        }

        selector_throws() : int {
            try {
                switch(a : Guard = Guard(1); b : Guard = Guard(2); mk(3, 3)) {
                    default: break;
                }
            } catch (e : Boom&) {
                return 1;
            }
            return 0;
        }

        temp_owner() : int {
            switch(a : Guard = Guard(1); make_node(2)) {
                case Node*: break;
                default: break;
            }
            return 0;
        }
        )SRC");
    REQUIRE(jit);
    auto fn = [&](const char* n) { auto f = jit->lookup_symbol<int(*)()>(n); REQUIRE(f != nullptr); return f; };
    auto fn1 = [&](const char* n) { auto f = jit->lookup_symbol<int(*)(int)>(n); REQUIRE(f != nullptr); return f; };
    auto reset = fn("reset");
    auto log = fn("log");
    auto live = fn("live");

    reset(); fn("normal")();
    CHECK(log() == 921); CHECK(live() == 0);
    reset(); fn1("by_break")(0);
    CHECK(log() == 821); CHECK(live() == 0);
    reset(); CHECK(fn("by_return")() == 7);
    CHECK(log() == 21); CHECK(live() == 0);
    reset(); fn("by_continue")();
    CHECK(log() == 2121); CHECK(live() == 0);
    reset(); CHECK(fn("by_body_throw")() == 1);
    CHECK(log() == 21); CHECK(live() == 0);
    reset(); CHECK(fn1("partial")(2) == 1);
    CHECK(log() == 1); CHECK(live() == 0);
    reset(); CHECK(fn1("partial")(1) == 1);
    CHECK(log() == 0); CHECK(live() == 0);
    reset(); CHECK(fn("selector_throws")() == 1);
    CHECK(log() == 21); CHECK(live() == 0);
    // The temporary owner selector is destroyed before the header variable.
    reset(); fn("temp_owner")();
    CHECK(log() == 21); CHECK(live() == 0);
}

TEST_CASE("Switch: header variables in a template function", "[gen][switch][cond-var][template]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_cv_04;
        template<typename T>
        pick(x : T) : int {
            switch(a : T = x; b : T = a) {
                case 1: return 10;
                default: return 20;
            }
            return 0;
        }
        use1(x : int) : int { return pick<int>(x); }
        )SRC");
    REQUIRE(jit);
    auto f = jit->lookup_symbol<int(*)(int)>("use1");
    REQUIRE(f != nullptr);
    CHECK(f(1) == 10);
    CHECK(f(2) == 20);
}

TEST_CASE("Switch: header owner, temporary owner, loop and nested cleanup", "[gen][switch][cond-var][lifecycle]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_cv_05;
        g_log : int = 0;
        g_live : int = 0;
        note(v : int) { g_log = g_log * 10 + v; }

        class Boom : public Exception {
        public:
            Boom() : Exception(7) {}
        }
        class Node {
        public:
            id : int;
            Node(i : int) { id = i; ++g_live; }
            ~Node() { note(id); --g_live; }
        }
        struct Guard {
            id : int;
            Guard(i : int) { id = i; ++g_live; }
            ~Guard() { note(id); --g_live; }
        }
        make_node(i : int) : Node! { return new Node(i); }
        make_node_throw(i : int) : Node! {
            if(i >= 0) { throw Boom(); }
            return new Node(i);
        }
        mk(i : int, fail : int) : int { if(i == fail) throw Boom(); return i; }

        reset() { g_log = 0; g_live = 0; }
        log()  : int { return g_log; }
        live() : int { return g_live; }

        owner_break() : int {
            switch(o : Node! = new Node(1); c : int = 0) { default: break; }
            return 0;
        }
        owner_return() : int {
            switch(o : Node! = new Node(1); c : int = 0) { default: return 7; }
            return 0;
        }
        owner_throw() : int {
            try {
                switch(o : Node! = new Node(1); c : int = 0) { default: throw Boom(); }
            } catch (e : Boom&) { return 1; }
            return 0;
        }

        owner_and_temp() : int {
            switch(o : Node! = new Node(1); make_node(2)) {
                case Node*: break;
                default: break;
            }
            return 0;
        }
        owner_and_temp_body_throw() : int {
            try {
                switch(o : Node! = new Node(1); make_node(2)) {
                    case Node*: throw Boom();
                    default: break;
                }
            } catch (e : Boom&) { return 1; }
            return 0;
        }
        owner_and_temp_selector_throw() : int {
            try {
                switch(o : Node! = new Node(1); make_node_throw(2)) {
                    case Node*: break;
                    default: break;
                }
            } catch (e : Boom&) { return 1; }
            return 0;
        }

        loop_partial() : int {
            caught : int = 0;
            for(i : int = 0; i < 3; ++i) {
                try {
                    switch(a : Guard = Guard(mk(i + 1, 2)); 0) { default: break; }
                } catch (e : Boom&) { ++caught; }
            }
            return caught;
        }

        nested_return() : int {
            switch(a : Guard = Guard(1); 0) {
                default:
                    switch(b : Guard = Guard(2); 0) { default: return 5; }
            }
            return 0;
        }
        nested_throw() : int {
            try {
                switch(a : Guard = Guard(1); 0) {
                    default:
                        switch(b : Guard = Guard(2); 0) { default: throw Boom(); }
                }
            } catch (e : Boom&) { return 1; }
            return 0;
        }
        )SRC");
    REQUIRE(jit);
    auto fn = [&](const char* n) { auto f = jit->lookup_symbol<int(*)()>(n); REQUIRE(f != nullptr); return f; };
    auto reset = fn("reset");
    auto log = fn("log");
    auto live = fn("live");

    reset(); fn("owner_break")();
    CHECK(log() == 1); CHECK(live() == 0);
    reset(); CHECK(fn("owner_return")() == 7);
    CHECK(log() == 1); CHECK(live() == 0);
    reset(); CHECK(fn("owner_throw")() == 1);
    CHECK(log() == 1); CHECK(live() == 0);

    // The temporary owner selector is destroyed before the header owner.
    reset(); fn("owner_and_temp")();
    CHECK(log() == 21); CHECK(live() == 0);
    reset(); CHECK(fn("owner_and_temp_body_throw")() == 1);
    CHECK(log() == 21); CHECK(live() == 0);
    reset(); CHECK(fn("owner_and_temp_selector_throw")() == 1);
    CHECK(log() == 1); CHECK(live() == 0);

    // Iteration 2 fails before its variable exists: only iterations 1 and 3 destroy theirs.
    reset(); CHECK(fn("loop_partial")() == 1);
    CHECK(log() == 13); CHECK(live() == 0);

    reset(); CHECK(fn("nested_return")() == 5);
    CHECK(log() == 21); CHECK(live() == 0);
    reset(); CHECK(fn("nested_throw")() == 1);
    CHECK(log() == 21); CHECK(live() == 0);
}

TEST_CASE("Switch: sized array header variable is destroyed element by element", "[gen][switch][cond-var][lifecycle]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_cv_06;
        g_log : int = 0;
        g_live : int = 0;
        note(v : int) { g_log = g_log * 10 + v; }

        class Boom : public Exception {
        public:
            Boom() : Exception(7) {}
        }
        struct Elem {
            Elem() { ++g_live; }
            ~Elem() { note(4); --g_live; }
        }
        struct Guard {
            Guard() { ++g_live; }
            ~Guard() { note(1); --g_live; }
        }

        reset() { g_log = 0; g_live = 0; }
        log()  : int { return g_log; }
        live() : int { return g_live; }

        normal() : int {
            switch(g : Guard; arr : Elem[2]; n : int = 1) { default: break; }
            return 0;
        }
        thrown() : int {
            try {
                switch(g : Guard; arr : Elem[2]; n : int = 1) { default: throw Boom(); }
            } catch (e : Boom&) { return 1; }
            return 0;
        }
        )SRC");
    REQUIRE(jit);
    auto fn = [&](const char* n) { auto f = jit->lookup_symbol<int(*)()>(n); REQUIRE(f != nullptr); return f; };
    auto reset = fn("reset");
    auto log = fn("log");
    auto live = fn("live");

    // Array elements are destroyed before the earlier header variable.
    reset(); fn("normal")();
    CHECK(log() == 441); CHECK(live() == 0);
    reset(); CHECK(fn("thrown")() == 1);
    CHECK(log() == 441); CHECK(live() == 0);
}

//
// Switch type case bindings
//

TEST_CASE("Switch case bindings: adjusted pointers, fallthrough, scope and evaluation", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_01;
        g_evals : int = 0;
        g_dtors : int = 0;

        class A { public a : int; public A() : a(1) {} public fa() : int { return a; } }
        class B { public b : int; public B() : b(2) {} public fb() : int { return b; } }
        class M : public A, public B { public M() : A(), B() {} }
        class Guard { public Guard() {} ~Guard() { ++g_dtors; } public v() : int { return 5; } }
        class Base { public x : int; public Base() : x(10) {} public foo() : int { return x; } }
        class Derived : public Base { public Derived() : Base() { x = 20; } }

        // Multiple inheritance: the binding is the adjusted subobject pointer.
        second_base(p : A*) : int {
            switch(p) {
                case m : M*: return m->fb() * 10 + m->fa();
                default: return -1;
            }
        }
        test_mi() : int { m : M(); return second_base(&m); }

        // A safe upcast through fallthrough keeps the binding of the derived label usable.
        chain(p : Base*) : int {
            r : int = 0;
            switch(p) {
                case d : Derived*: r += d->foo();
                case b : Base*: r += b->foo(); break;
                default: r = -1;
            }
            return r;
        }
        test_chain_derived() : int { d : Derived(); return chain(&d); }
        test_chain_base() : int { b : Base(); return chain(&b); }

        // Nullable binding receives null.
        nullable(p : Base*) : int {
            switch(p) {
                case n : Base*: return n == null ? 7 : 8;
                default: return 9;
            }
        }
        test_null() : int { return nullable(null); }

        // Bare type is the reference reading.
        by_ref(b : Base&) : int {
            switch(b) {
                case d : Derived: return d.foo();
                case x : Base: return x.foo() + 1;
            }
            return 0;
        }
        test_ref() : int { d : Derived(); b : Base(); return by_ref(d) * 100 + by_ref(b); }

        // Consecutive labels and nested statements.
        consecutive(p : Base*) : int {
            switch(p) {
                case d : Derived*:
                case b : Base*: { if(p != null) { return b->foo(); } }
                default: return 0;
            }
        }
        test_consecutive() : int { d : Derived(); return consecutive(&d); }

        sel() : Base* { ++g_evals; return null; }
        once() : int {
            g_evals = 0;
            switch(sel()) {
                case d : Derived*: break;
                case b : Base*: break;
                default: break;
            }
            return g_evals;
        }

        make() : Base! { return new Derived(); }
        owner() : int {
            r : int = 0;
            switch(make()) {
                case d : Derived*: r = d->foo();
                default: break;
            }
            return r;
        }

        // A local of the case body is cleaned up at the end of the case.
        cleanup() : int {
            g_dtors = 0;
            switch(p : Base* = null) {
                case d : Derived*: { g : Guard(); return g.v(); }
                default: break;
            }
            return -1;
        }
        dtors() : int { return g_dtors; }
        )SRC");
    REQUIRE(jit);
    auto fn = [&](const char* n) { auto f = jit->lookup_symbol<int(*)()>(n); REQUIRE(f != nullptr); return f; };
    CHECK(fn("test_mi")() == 21);
    CHECK(fn("test_chain_derived")() == 40);
    CHECK(fn("test_chain_base")() == 10);
    CHECK(fn("test_null")() == 7);
    CHECK(fn("test_ref")() == 2011);
    CHECK(fn("test_consecutive")() == 20);
    CHECK(fn("once")() == 1);
    CHECK(fn("owner")() == 20);
    CHECK(fn("cleanup")() == 5);
    CHECK(fn("dtors")() == 1);
}

TEST_CASE("Switch case bindings: templates", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_02;
        class Base { public x : int; public Base() : x(3) {} }
        class Derived : public Base { public Derived() : Base() {} }
        template<typename T>
        pick(p : Base*) : int {
            switch(p) {
                case t : T*: return t->x + 1;
                default: return 0;
            }
        }
        run_pick() : int { d : Derived(); b : Base(); return pick<Derived>(&d) * 10 + pick<Derived>(&b); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("run_pick")() == 40);
}

TEST_CASE("Switch case bindings: diagnostics", "[gen][switch][switch-binding]") {
    SECTION("Fallthrough from a base label to a derived label is rejected") {
        expect_switch_diag(R"SRC(
            module gen_switch_binding_err_01;
            class Base { public Base() {} }
            class Derived : public Base { public Derived() : Base() {} }
            t(p : Base*) : int {
                n : int = 0;
                switch(p) {
                    case b : Base*: n = 1;
                    case d : Derived*: return 1;
                }
                return n;
            }
            )SRC", k::diag::statement_diag::ERR_CASE_BINDING_UNSAFE_FALLTHROUGH);
    }
    SECTION("Fallthrough of a nullable binding into a reference binding is rejected") {
        expect_switch_diag(R"SRC(
            module gen_switch_binding_err_02;
            class Base { public Base() {} }
            t(p : Base*) : int {
                n : int = 0;
                switch(p) {
                    case a : Base*: n = 1;
                    case b : Base: return 1;
                }
                return n;
            }
            )SRC", k::diag::statement_diag::ERR_CASE_BINDING_UNSAFE_FALLTHROUGH);
    }
    SECTION("Fallthrough from a default label is rejected") {
        expect_switch_diag(R"SRC(
            module gen_switch_binding_err_03;
            class Base { public Base() {} }
            class Derived : public Base { public Derived() : Base() {} }
            t(p : Base*) : int {
                n : int = 0;
                switch(p) {
                    default: n = 1;
                    case b : Derived*: return 1;
                }
                return n;
            }
            )SRC", k::diag::statement_diag::ERR_CASE_BINDING_UNSAFE_FALLTHROUGH);
    }
    SECTION("The binding is not visible in the next case") {
        expect_switch_diag(R"SRC(
            module gen_switch_binding_err_04;
            class Base { public Base() {} }
            t(p : Base*) : int {
                switch(p) {
                    case b : Base*: return 1;
                    default: return b == null ? 1 : 2;
                }
            }
            )SRC", k::diag::symbol_diag::ERR_UNRESOLVED_IDENTIFIER);
    }
    SECTION("An owner target is rejected") {
        expect_switch_diag(R"SRC(
            module gen_switch_binding_err_05;
            class Base { public Base() {} }
            t(p : Base*) : int {
                switch(p) { case b : Base!: return 1; }
                return 0;
            }
            )SRC", k::diag::statement_diag::ERR_CASE_BINDING_UNSUPPORTED_TARGET);
    }
    SECTION("A dynamic binding entered by fallthrough from default is rejected") {
        expect_switch_diag(R"SRC(
            module gen_switch_binding_err_06;
            class Base { public Base() {} }
            class Derived : public Base { public Derived() : Base() {} }
            t(p : Base*) : int {
                n : int = 0;
                switch(p) { default: n = 1; case b : Derived*: n = 2; }
                return n;
            }
            )SRC", k::diag::statement_diag::ERR_CASE_BINDING_UNSAFE_FALLTHROUGH);
    }
    SECTION("A binding label entered again by a loop back-edge without proof is rejected") {
        expect_switch_diag(R"SRC(
            module gen_switch_binding_err_07;
            class Base { public Base() {} }
            class Derived : public Base { public Derived() : Base() {} }
            t(p : Base*) : int {
                switch(p) { case null: return 1; while(true) { case d : Derived*: break; } }
                return 0;
            }
            )SRC", k::diag::statement_diag::ERR_CASE_BINDING_UNSAFE_FALLTHROUGH);
    }
    SECTION("A binding label whose statement contains another label is rejected") {
        expect_switch_diag(R"SRC(
            module gen_switch_binding_err_07b;
            class Base { public Base() {} }
            class Derived : public Base { public Derived() : Base() {} }
            t(p : Base*) : int {
                switch(p) { case b : Derived*: { default: return 2; } }
                return 0;
            }
            )SRC", k::diag::statement_diag::ERR_CASE_BINDING_PLACEMENT);
    }
    SECTION("A nested binding label entered by fallthrough from another label is rejected") {
        expect_switch_diag(R"SRC(
            module gen_switch_binding_err_07c;
            class Base { public Base() {} }
            class Derived : public Base { public Derived() : Base() {} }
            t(p : Base*) : int {
                n : int = 0;
                switch(p) { case Base*: n = 1; { case d : Derived*: n = 2; } }
                return n;
            }
            )SRC", k::diag::statement_diag::ERR_CASE_BINDING_UNSAFE_FALLTHROUGH);
    }
    SECTION("A null label cannot fall into a non-null binding") {
        expect_switch_diag(R"SRC(
            module gen_switch_binding_err_07d;
            class Base { public Base() {} }
            class Derived : public Base { public Derived() : Base() {} }
            t(p : Base*) : int {
                n : int = 0;
                switch(p) { case null: n = 1; case d : Derived: n = 2; }
                return n;
            }
            )SRC", k::diag::statement_diag::ERR_CASE_BINDING_UNSAFE_FALLTHROUGH);
    }
    SECTION("A chain through a static label does not prove a downcast") {
        expect_switch_diag(R"SRC(
            module gen_switch_binding_err_07e;
            class Base { public Base() {} }
            class Derived : public Base { public Derived() : Base() {} }
            class Leaf : public Derived { public Leaf() : Derived() {} }
            t(p : Base*) : int {
                n : int = 0;
                switch(p) { case Leaf*: n = 1; case b : Base*: n = 2; case d : Derived*: n = 3; }
                return n;
            }
            )SRC", k::diag::statement_diag::ERR_CASE_BINDING_UNSAFE_FALLTHROUGH);
    }
}

TEST_CASE("Switch case bindings: null, chained and nested labels", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_12;
        class A { public a : int; public A() : a(1) {} }
        class B { public b : int; public B() : b(2) {} }
        class M : public A, public B { public M() : A(), B() {} }
        class Base { public x : int; public Base() : x(10) {} public foo() : int { return x; } }
        class Derived : public Base { public Derived() : Base() { x = 20; } }
        class Leaf : public Derived { public Leaf() : Derived() { x = 30; } }

        // null falls into a nullable binding, which receives null.
        null_fall(p : Base*) : int {
            r : int = 0;
            switch(p) {
                case null: r = 1;
                case d : Derived*:
                    if(d == null) r += 10; else r += d->foo();
                    break;
                default: r = -1;
            }
            return r;
        }
        run_null_null() : int { return null_fall(null); }
        run_null_derived() : int { d : Derived(); return null_fall(&d); }
        run_null_base() : int { b : Base(); return null_fall(&b); }

        // Bindings chained through a plain label.
        relay(p : Base*) : int {
            r : int = 0;
            switch(p) {
                case Leaf*: r += 1;
                case Derived*: r += 2;
                case d : Derived*: r += d->foo(); break;
                default: r = -1;
            }
            return r;
        }
        run_relay_leaf() : int { l : Leaf(); return relay(&l); }
        run_relay_derived() : int { d : Derived(); return relay(&d); }
        run_relay_base() : int { b : Base(); return relay(&b); }

        chain3(p : Base*) : int {
            r : int = 0;
            switch(p) {
                case l : Leaf*: r += l->foo() * 100;
                case d : Derived*: r += d->foo();
                case b : Base*: r += b->foo(); break;
                default: r = -1;
            }
            return r;
        }
        run_chain3_leaf() : int { l : Leaf(); return chain3(&l); }
        run_chain3_base() : int { b : Base(); return chain3(&b); }

        // Multiple inheritance and const through a chain: the second base subobject is adjusted.
        cmi(p : const A*) : int {
            r : int = 0;
            switch(p) {
                case null: return -1;
                case m : const M*: r += m->a;
                case bb : const B*: r += bb->b * 10; break;
                default: r = -2;
            }
            return r;
        }
        run_cmi_m() : int { m : M(); pa : const A* = &m; return cmi(pa); }
        run_cmi_a() : int { a : A(); pa : const A* = &a; return cmi(pa); }
        run_cmi_null() : int { return cmi(null); }

        // Labels nested in a block, an if statement and a loop.
        nested_block(p : Base*) : int {
            r : int = 0;
            switch(p) {
                default: return -1;
                {
                    case d : Derived*: r = d->foo(); break;
                }
            }
            return r;
        }
        nested_if(p : Base*, k : int) : int {
            r : int = 0;
            switch(p) {
                default: return -1;
                if(k > 0) {
                    case d : Derived*: r = d->foo() + k; break;
                }
            }
            return r;
        }
        nested_loop(p : Base*) : int {
            r : int = 0;
            switch(p) {
                case null: return -1;
                while(true) {
                    case b : Base*: r += b->foo(); break;
                }
            }
            return r;
        }
        run_block_derived() : int { d : Derived(); return nested_block(&d); }
        run_block_base() : int { b : Base(); return nested_block(&b); }
        run_if_derived() : int { d : Derived(); return nested_if(&d, 3); }
        run_loop_base() : int { b : Base(); return nested_loop(&b); }
        run_loop_null() : int { return nested_loop(null); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("run_null_null")() == 11);
    CHECK(jit->lookup_symbol<int(*)()>("run_null_derived")() == 20);
    CHECK(jit->lookup_symbol<int(*)()>("run_null_base")() == -1);
    CHECK(jit->lookup_symbol<int(*)()>("run_relay_leaf")() == 33);
    CHECK(jit->lookup_symbol<int(*)()>("run_relay_derived")() == 22);
    CHECK(jit->lookup_symbol<int(*)()>("run_relay_base")() == -1);
    CHECK(jit->lookup_symbol<int(*)()>("run_chain3_leaf")() == 3060);
    CHECK(jit->lookup_symbol<int(*)()>("run_chain3_base")() == 10);
    CHECK(jit->lookup_symbol<int(*)()>("run_cmi_m")() == 21);
    CHECK(jit->lookup_symbol<int(*)()>("run_cmi_a")() == -2);
    CHECK(jit->lookup_symbol<int(*)()>("run_cmi_null")() == -1);
    CHECK(jit->lookup_symbol<int(*)()>("run_block_derived")() == 20);
    CHECK(jit->lookup_symbol<int(*)()>("run_block_base")() == -1);
    CHECK(jit->lookup_symbol<int(*)()>("run_if_derived")() == 23);
    CHECK(jit->lookup_symbol<int(*)()>("run_loop_base")() == 10);
    CHECK(jit->lookup_symbol<int(*)()>("run_loop_null")() == -1);
}

TEST_CASE("Switch case bindings: legacy labels and ternary still parse", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_03;
        t(x : int) : int {
            switch(x) {
                case 3 > 2 ? 4 : 5: return 5;
                case 3: return 6;
                default: return 7;
            }
        }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)(int)>("t")(3) == 6);
}

TEST_CASE("Switch case bindings: statically guaranteed bindings", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_04;
        g_evals : int = 0;
        class Base { public x : int; public Base() : x(1) {} }
        class Derived : public Base { public Derived() : Base() {} }
        next() : int { ++g_evals; return 4; }
        alias_int() : int { v : int = 4; switch(v) { case x : int: x = 9; } return v; }
        rvalue_int() : int { switch(next()) { case x : int: return x + 1; } return 0; }
        evals() : int { return g_evals; }
        from_value(v : int) : int {
            r : int = 0;
            switch(v) { case 1: r += 1; case x : int: r += x; }
            return r;
        }
        from_default(v : int) : int {
            r : int = 0;
            switch(v) { default: r += 1; case x : int: r += x; }
            return r;
        }
        plain_to_base(p : Base*) : int {
            r : int = 0;
            switch(p) { case Derived*: r += 1; case b : Base*: r += b->x; break; default: r = -1; }
            return r;
        }
        run_pb() : int { d : Derived(); return plain_to_base(&d); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("alias_int")() == 9);
    CHECK(jit->lookup_symbol<int(*)()>("rvalue_int")() == 5);
    CHECK(jit->lookup_symbol<int(*)()>("evals")() == 1);
    CHECK(jit->lookup_symbol<int(*)(int)>("from_value")(1) == 2);
    CHECK(jit->lookup_symbol<int(*)(int)>("from_default")(7) == 7); // the always-matching label is selected directly, skipping default
    CHECK(jit->lookup_symbol<int(*)()>("run_pb")() == 2);
}

TEST_CASE("Switch case bindings: legacy label followed by a declaration", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_05;
        const FOO : int = 1;
        t(v : int) : int {
            switch(v) {
                default: return 0;
                case FOO: x : int = 5; return x;
            }
        }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)(int)>("t")(1) == 5);
    CHECK(jit->lookup_symbol<int(*)(int)>("t")(2) == 0);
}

TEST_CASE("Switch case bindings: bare and pointer bindings without braces", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_06;
        class Base { public x : int; public Base() : x(10) {} public foo() : int { return x; } }
        class Derived : public Base { public Derived() : Base() { x = 20; } public another() : int { return x + 1; } }

        // Both readings of the tokens parse: 'b' is not a known name, so it is a binding.
        bare(p : Base&) : int {
            n : int = 0;
            switch(p) {
                case b : Base: n = b.foo();
            }
            return n;
        }
        run_bare() : int { b : Base(); return bare(b); }

        ptr(p : Base*) : int {
            n : int = 0;
            switch(p) {
                case d : Derived*: n = d->another();
                case b : Base*: n += b->foo(); break;
            }
            return n;
        }
        run_ptr_derived() : int { d : Derived(); return ptr(&d); }
        run_ptr_base() : int { b : Base(); return ptr(&b); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("run_bare")() == 10);
    CHECK(jit->lookup_symbol<int(*)()>("run_ptr_derived")() == 41);
    CHECK(jit->lookup_symbol<int(*)()>("run_ptr_base")() == 10);
}

TEST_CASE("Switch case bindings: an existing constant keeps the label reading", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_07;
        class Base { public x : int; public Base() : x(9) {} }
        const FOO : int = 1;
        t(v : int) : int {
            switch(v) {
                default: return 0;
                case FOO: y : Base(); return y.x;
            }
        }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)(int)>("t")(1) == 9);
    CHECK(jit->lookup_symbol<int(*)(int)>("t")(2) == 0);
}

TEST_CASE("Switch case bindings: a template value parameter keeps the label reading", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_10;
        class Base { public x : int; public Base() : x(9) {} }
        template<typename T, int N>
        sel(v : int, p : T*) : int {
            switch(v) {
                default: return 0;
                case N: y : Base(); return y.x;
            }
        }
        run() : int { b : Base(); return sel<Base, 2>(2, &b) * 10 + sel<Base, 2>(3, &b); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("run")() == 90);
}

TEST_CASE("Switch case bindings: a visible variable is shadowed by the binding", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_09;
        class Base { public x : int; public Base() : x(3) {} }
        class Derived : public Base { public Derived() : Base() {} }
        use(d : Derived*) : int { return d->x; }
        shadow(p : Base*, d : int) : int {
            switch(p) { case d : Derived*: return use(d) + 100; default: return d; }
        }
        local(p : Base*) : int {
            d : int = 5;
            switch(p) { case d : Derived*: return use(d) + 100; default: return d; }
        }
        run() : int { d : Derived(); b : Base(); return shadow(&d, 1) + shadow(&b, 1) + local(&d); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("run")() == 103 + 1 + 103);
}

TEST_CASE("Switch case bindings: only compile-time constants keep the label reading", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_11;
        class Base { public x : int; public Base() : x(9) {} }
        class Derived : public Base { public Derived() : Base() {} }
        use(d : Derived*) : int { return d->x; }
        param_shadow(p : Base*, d : const int) : int {
            switch(p) { case d : Derived*: return use(d) + 100; default: return d; }
        }
        runtime_local(p : Base*, n : int) : int {
            const d : int = n;
            switch(p) { case d : Derived*: return use(d) + 100; default: return d; }
        }
        constant_local(v : int) : int {
            const K : int = 2 + 1;
            switch(v) {
                default: return 0;
                case K: y : Base(); return y.x;
            }
        }
        folded_local(v : int) : int {
            const K : int = 3 > 2 ? 4 : 5;
            switch(v) {
                default: return 0;
                case K: y : Base(); return y.x;
            }
        }
        five() : int { return 5; }
        const RG : int = five();
        runtime_global(p : Base*) : int {
            switch(p) { case RG : Derived*: return use(RG) + 100; default: return RG; }
        }
        nested_label(v : int) : int {
            const K : int = 2;
            r : int = 0;
            switch(v) {
                default: return 0;
                {
                    case K: y : Base();
                        r = y.x;
                        r += 1;
                }
            }
            return r;
        }
        tally : int = 0;
        add(v : Derived&) : int { tally += v.x; return tally; }
        sibling(p : Base*, n : int) : int {
            const d : int = n;
            tally = 0;
            switch(p) {
                case d : Derived: add(d);
                    add(d);
                    tally += d.x;
                    break;
                default: tally = d;
            }
            return tally;
        }
        run_sibling(n : int) : int { d : Derived(); return sibling(&d, n); }
        run_param(a : int) : int { d : Derived(); b : Base(); return param_shadow(&d, 1) + param_shadow(&b, 1) * 1000; }
        run_local() : int { d : Derived(); return runtime_local(&d, 2); }
        run_global() : int { d : Derived(); return runtime_global(&d); }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)(int)>("run_param")(0) == 109 + 1000);
    CHECK(jit->lookup_symbol<int(*)(int)>("run_sibling")(5) == 27);
    CHECK(jit->lookup_symbol<int(*)()>("run_local")() == 109);
    CHECK(jit->lookup_symbol<int(*)(int)>("nested_label")(2) == 10);
    CHECK(jit->lookup_symbol<int(*)(int)>("nested_label")(3) == 0);
    CHECK(jit->lookup_symbol<int(*)()>("run_global")() == 109);
    CHECK(jit->lookup_symbol<int(*)(int)>("constant_local")(3) == 9);
    CHECK(jit->lookup_symbol<int(*)(int)>("constant_local")(4) == 0);
    CHECK(jit->lookup_symbol<int(*)(int)>("folded_local")(4) == 9);
    CHECK(jit->lookup_symbol<int(*)(int)>("folded_local")(5) == 0);
}

TEST_CASE("Switch case bindings: the label reading leaves no declaration behind", "[gen][switch][switch-binding]") {
    SECTION("The binding name is not visible after the switch") {
        CHECK_THROWS_AS(gen_jit_throws(R"SRC(
            module gen_switch_binding_err_leak;
            class Base { public x : int; public Base() : x(3) {} }
            f(p : Base*) : int {
                switch(p) { case d : Base: break; default: break; }
                return d.x;
            }
            )SRC"), k::log::compiler_error);
    }
}

TEST_CASE("Switch case bindings: narrow integral selectors are matched on their own type", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_08;
        f1() : int { c : char = 65; switch(c) { case x : int: return 1; default: return 2; } }
        f2() : int { c : char = 65; switch(c) { case x : char: x = 7; return c; default: return 2; } }
        f3() : int { s : short = 5; switch(s) { case int: return 1; default: return 2; } }
        f4() : int { s : short = 5; switch(s) { case x : short: return x + 1; default: return 2; } }
        )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("f1")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("f2")() == 7);
    CHECK(jit->lookup_symbol<int(*)()>("f3")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("f4")() == 6);
}

TEST_CASE("Switch case bindings: a static binding stays defined for labels nested in its statement", "[gen][switch][switch-binding]") {
    auto jit = gen_jit(R"SRC(
        module gen_switch_binding_13;
        class Base { public x : int; public Base() : x(10) {} public foo() : int { return x; } }
        region(p : Base*, k : int) : int {
            r : int = 0;
            switch(p) {
                case b : Base*: {
                    r += b->foo();
                    if(k > 0) {
                        default: r += 100 + b->foo();
                    }
                }
            }
            return r;
        }
        run_region() : int { b : Base(); return region(&b, 1); }

        // The normal flow keeps the modified binding: only a dispatch entry rebuilds it.
        class Derived : public Base { public Derived() : Base() { x = 20; } }
        reassign(p : Base*, q : Base*) : int {
            r : int = 0;
            i : int = 0;
            switch(p) {
                case b : Base*: {
                    while(i < 2) {
                        default: r += b->foo(); b = q; i += 1;
                    }
                }
            }
            return r;
        }
        run_reassign() : int { b : Base(); d : Derived(); return reassign(&b, &d); }
        )SRC");
    REQUIRE(jit);
    // The nested default is reached by the normal flow when k > 0: 10 + 100 + 10.
    CHECK(jit->lookup_symbol<int(*)()>("run_region")() == 120);
    CHECK(jit->lookup_symbol<int(*)()>("run_reassign")() == 30);
}
