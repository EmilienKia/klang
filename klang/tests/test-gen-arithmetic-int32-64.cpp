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

#include "../src/errors.hpp"
#include "helpers.hpp"


TEST_CASE("mixed-width unsigned comparisons preserve the wider operand",
          "[gen][comparison][unsigned][regression]") {
    auto jit = gen_jit(R"SRC(
        module gen_mixed_unsigned_comparison;
        template<bool B> folded() : bool { return B; }
        eq(a : unsigned int, b : unsigned long) : bool { return a == b; }
        ne(a : unsigned int, b : unsigned long) : bool { return a != b; }
        lt(a : unsigned int, b : unsigned long) : bool { return a < b; }
        le(a : unsigned int, b : unsigned long) : bool { return a <= b; }
        gt(a : unsigned int, b : unsigned long) : bool { return a > b; }
        ge(a : unsigned int, b : unsigned long) : bool { return a >= b; }
        reverse_lt(a : unsigned int, b : unsigned long) : bool { return b < a; }
        reverse_gt(a : unsigned int, b : unsigned long) : bool { return b > a; }
        short_lt(a : unsigned short, b : unsigned long) : bool { return a < b; }
        long_lt(a : unsigned long, b : unsigned long long) : bool { return a < b; }
        valid(size : unsigned long, offset : unsigned int, length : unsigned int) : bool {
            return !(offset > size || length > size - offset);
        }
        folded_lt() : bool { return folded<(0xffffffffu < 0x100000001ul)>(); }
        folded_eq() : bool { return folded<(1u == 0x100000001ul)>(); }
        folded_high() : bool { return folded<(1u < 0x8000000000000000ul)>(); }
        folded_128() : bool { return folded<(1ul < (1ull << 100))>(); }
    )SRC");
    REQUIRE(jit);
    using compare = bool(*)(uint32_t, uint64_t);
    const uint32_t max = UINT32_MAX;
    const uint64_t wide = UINT64_C(0x100000001);
    auto eq = jit->lookup_symbol<compare>("eq");
    auto ne = jit->lookup_symbol<compare>("ne");
    auto lt = jit->lookup_symbol<compare>("lt");
    auto le = jit->lookup_symbol<compare>("le");
    auto gt = jit->lookup_symbol<compare>("gt");
    auto ge = jit->lookup_symbol<compare>("ge");
    auto reverse_lt = jit->lookup_symbol<compare>("reverse_lt");
    auto reverse_gt = jit->lookup_symbol<compare>("reverse_gt");
    REQUIRE(eq);
    REQUIRE(ne);
    REQUIRE(lt);
    REQUIRE(le);
    REQUIRE(gt);
    REQUIRE(ge);
    REQUIRE(reverse_lt);
    REQUIRE(reverse_gt);
    CHECK_FALSE(eq(1, wide));
    CHECK(ne(1, wide));
    CHECK(lt(max, wide));
    CHECK(le(max, wide));
    CHECK_FALSE(gt(max, wide));
    CHECK_FALSE(ge(max, wide));
    CHECK_FALSE(reverse_lt(max, wide));
    CHECK(reverse_gt(max, wide));
    CHECK(eq(max, max));
    CHECK(le(max, max));
    CHECK(ge(max, max));
    CHECK(lt(max, UINT64_MAX));
    auto short_lt = jit->lookup_symbol<bool(*)(uint16_t, uint64_t)>("short_lt");
    auto long_lt = jit->lookup_symbol<bool(*)(uint64_t, unsigned __int128)>("long_lt");
    REQUIRE(short_lt);
    REQUIRE(long_lt);
    CHECK(short_lt(UINT16_MAX, wide));
    CHECK(long_lt(UINT64_MAX, static_cast<unsigned __int128>(1) << 100));
    auto valid = jit->lookup_symbol<bool(*)(uint64_t, uint32_t, uint32_t)>("valid");
    REQUIRE(valid);
    CHECK(valid(wide, max, 2));
    CHECK_FALSE(valid(wide, max, 3));
    CHECK_FALSE(valid(1, max, 0));
    CHECK(jit->lookup_symbol<bool(*)()>("folded_lt")());
    CHECK_FALSE(jit->lookup_symbol<bool(*)()>("folded_eq")());
    CHECK(jit->lookup_symbol<bool(*)()>("folded_high")());
    CHECK(jit->lookup_symbol<bool(*)()>("folded_128")());
}

TEST_CASE( "int32 arithmetic", "[gen][int32][arithmetic]" ) {

    auto jit = gen_jit(R"SRC(
        module gen_arithmetic_int_06;
        add(a : int, b : int) : int {
            return a + b;
        }
        sub(a : int, b : int) : int {
            return a - b;
        }
        mul(a : int, b : int) : int {
            return a * b;
        }
        div(a : int, b : int) : int {
            return a / b;
        }
        mod(a : int, b : int) : int {
            return a % b;
        }
        and(a : int, b : int) : int {
            return a & b;
        }
        or(a : int, b : int) : int {
            return a | b;
        }
        xor(a : int, b : int) : int {
            return a ^ b;
        }
        lsh(a : int, b : int) : int {
            return a << b;
        }
        rsh(a : int, b : int) : int {
            return a >> b;
        }
        plus(a : int) : int {
            return + a;
        }
        minus(a : int) : int {
            return - a;
        }
        not(a : int) : int {
            return ~ a;
        }
        prefix_incr_int(a : int) : int {
            return ++a;
        }
        prefix_decr_int(a : int) : int {
            return --a;
        }
        postfix_incr_int(a : int) : int {
            return a++;
        }
        postfix_decr_int(a : int) : int {
            return a--;
        }
        // Verify the variable is actually mutated by checking it after increment
        prefix_incr_int_mutates(a : int) : int {
            ++a;
            return a;
        }
        // Verify prefix++ returns the new value (already incremented)
        prefix_incr_int_result_is_new(a : int) : int {
            b : int = ++a;
            return b;
        }

        // Verify variable is mutated after postfix++
        postfix_incr_int_mutates(a : int) : int {
            a++;
            return a;
        }

        // Verify postfix++ returns old value (before increment)
        postfix_incr_int_result_is_old(a : int) : int {
            b : int = a++;
            return b;
        }
        prefix_decr_int_mutates(a : int) : int {
            --a;
            return a;
        }
        prefix_decr_int_result_is_new(a : int) : int {
            b : int = --a;
            return b;
        }
        postfix_decr_int_mutates(a : int) : int {
            a--;
            return a;
        }
        postfix_decr_int_result_is_old(a : int) : int {
            b : int = a--;
            return b;
        }
        eq(a:int, b:int) : bool { return a == b; }
        ne(a:int, b:int) : bool { return a != b; }
        lt(a:int, b:int) : bool { return a < b; }
        le(a:int, b:int) : bool { return a <= b; }
        gt(a:int, b:int) : bool { return a > b; }
        ge(a:int, b:int) : bool { return a >= b; }
        )SRC");
    REQUIRE( jit );

    typedef int type_t;

    SECTION( "int32 addition" ) {
        auto add = jit->lookup_symbol<type_t(*)(type_t, type_t)>("add");
        REQUIRE(add != nullptr);
        REQUIRE( add(0, 0) == 0 );
        REQUIRE( add(2, 3) == 5 );
        REQUIRE( add(-2, -3) == -5 );
        REQUIRE( add(42, -42) == 0 );
    }

    SECTION( "int32 substraction" ) {
        auto sub = jit->lookup_symbol<type_t(*)(type_t, type_t)>("sub");
        REQUIRE(sub != nullptr);
        REQUIRE( sub(0, 0) == 0 );
        REQUIRE( sub(3, 2) == 1 );
        REQUIRE( sub(2, 3) == -1 );
        REQUIRE( sub(-3, -2) == -1 );
        REQUIRE( sub(-2, -3) == 1 );
        REQUIRE( sub(42, -42) == 84 );
        REQUIRE( sub(-42, 42) == -84 );
        REQUIRE( sub(-42, -42) == 0 );
        REQUIRE( sub(42, 42) == 0 );
    }

    SECTION( "int32 multiplication" ) {
        auto mul = jit->lookup_symbol<type_t(*)(type_t, type_t)>("mul");
        REQUIRE(mul != nullptr);
        REQUIRE( mul(0, 0) == 0 );
        REQUIRE( mul(2, 3) == 6 );
        REQUIRE( mul(-2, -3) == 6 );
        REQUIRE( mul(2, -3) == -6 );
        REQUIRE( mul(-2, 3) == -6 );
    }

    SECTION( "int32 division" ) {
        auto div = jit->lookup_symbol<type_t(*)(type_t, type_t)>("div");
        REQUIRE(div != nullptr);
        REQUIRE( div(6, 3) == 2 );
        REQUIRE( div(-6, -2) == 3 );
        REQUIRE( div(6, -3) == -2 );
        REQUIRE( div(-6, 2) == -3 );
    }

    SECTION( "int32 modulo" ) {
        auto mod = jit->lookup_symbol<type_t(*)(type_t, type_t)>("mod");
        REQUIRE(mod != nullptr);
        REQUIRE( mod(6, 2) == 0 );
        REQUIRE( mod(7, 3) == 1 );
    }

    SECTION( "int32 bitwise and" ) {
        auto _and = jit->lookup_symbol<type_t(*)(type_t, type_t)>("and");
        REQUIRE(_and != nullptr);
        REQUIRE( _and(5, 3) == 1 );
    }

    SECTION( "int32 bitwise or" ) {
        auto _or = jit->lookup_symbol<type_t(*)(type_t, type_t)>("or");
        REQUIRE(_or != nullptr);
        REQUIRE( _or(5, 3) == 7 );
    }

    SECTION( "int32 bitwise xor" ) {
        auto _xor = jit->lookup_symbol<type_t(*)(type_t, type_t)>("xor");
        REQUIRE(_xor != nullptr);
        REQUIRE( _xor(5, 3) == 6 );
    }

    SECTION( "int32 left shift" ) {
        auto lsh = jit->lookup_symbol<type_t(*)(type_t, type_t)>("lsh");
        REQUIRE(lsh != nullptr);
        REQUIRE( lsh(21, 2) == 84 );
    }

    SECTION( "int32 right shift" ) {
        auto rsh = jit->lookup_symbol<type_t(*)(type_t, type_t)>("rsh");
        REQUIRE(rsh != nullptr);
        REQUIRE( rsh(84, 2) == 21 );
    }

    SECTION( "int32 plus" ) {
        auto plus = jit->lookup_symbol<type_t(*)(type_t)>("plus");
        REQUIRE(plus != nullptr);
        REQUIRE( plus(42) == 42 );
    }

    SECTION( "int32 minus" ) {
        auto minus = jit->lookup_symbol<type_t(*)(type_t)>("minus");
        REQUIRE(minus != nullptr);
        REQUIRE( minus(42) == -42 );
    }

    SECTION("prefix increment int") {
        auto f = jit->lookup_symbol<int(*)(int)>("prefix_incr_int");
        REQUIRE(f != nullptr);
        REQUIRE(f(0) == 1);
        REQUIRE(f(41) == 42);
        REQUIRE(f(-1) == 0);
        REQUIRE(f(-42) == -41);
    }

    SECTION("prefix decrement int") {
        auto f = jit->lookup_symbol<int(*)(int)>("prefix_decr_int");
        REQUIRE(f != nullptr);
        REQUIRE(f(1) == 0);
        REQUIRE(f(42) == 41);
        REQUIRE(f(0) == -1);
        REQUIRE(f(-41) == -42);
    }

    SECTION("postfix increment int") {
        auto f = jit->lookup_symbol<int(*)(int)>("postfix_incr_int");
        REQUIRE(f != nullptr);
        REQUIRE(f(0) == 0);    // returns old value
        REQUIRE(f(41) == 41);  // returns old value (41, not 42)
        REQUIRE(f(-1) == -1);
        REQUIRE(f(-42) == -42);
    }

    SECTION("postfix decrement int") {
        auto f = jit->lookup_symbol<int(*)(int)>("postfix_decr_int");
        REQUIRE(f != nullptr);
        REQUIRE(f(1) == 1);    // returns old value
        REQUIRE(f(42) == 42);  // returns old value (42, not 41)
        REQUIRE(f(0) == 0);
        REQUIRE(f(-41) == -41);
    }

    SECTION("prefix increment mutates the variable") {
        auto f = jit->lookup_symbol<int(*)(int)>("prefix_incr_int_mutates");
        REQUIRE(f != nullptr);
        REQUIRE(f(5) == 6);
        REQUIRE(f(0) == 1);
        REQUIRE(f(-1) == 0);
    }

    SECTION("prefix increment returns new (incremented) value") {
        auto f = jit->lookup_symbol<int(*)(int)>("prefix_incr_int_result_is_new");
        REQUIRE(f != nullptr);
        REQUIRE(f(5) == 6);   // b = ++a, a was 5, so b = 6
        REQUIRE(f(0) == 1);
        REQUIRE(f(-1) == 0);
    }

    SECTION("prefix decrement mutates the variable") {
        auto f = jit->lookup_symbol<int(*)(int)>("prefix_decr_int_mutates");
        REQUIRE(f != nullptr);
        REQUIRE(f(5) == 4);
        REQUIRE(f(0) == -1);
        REQUIRE(f(1) == 0);
    }

    SECTION("prefix decrement returns new (decremented) value") {
        auto f = jit->lookup_symbol<int(*)(int)>("prefix_decr_int_result_is_new");
        REQUIRE(f != nullptr);
        REQUIRE(f(5) == 4);   // b = --a, a was 5, so b = 4
        REQUIRE(f(1) == 0);
        REQUIRE(f(0) == -1);
    }

    SECTION("postfix increment mutates the variable") {
        auto f = jit->lookup_symbol<int(*)(int)>("postfix_incr_int_mutates");
        REQUIRE(f != nullptr);
        REQUIRE(f(5) == 6);   // variable was incremented
        REQUIRE(f(0) == 1);
        REQUIRE(f(-1) == 0);
    }

    SECTION("postfix increment returns old (pre-increment) value") {
        auto f = jit->lookup_symbol<int(*)(int)>("postfix_incr_int_result_is_old");
        REQUIRE(f != nullptr);
        REQUIRE(f(5) == 5);   // b = a++, a was 5, so b = 5 (old value)
        REQUIRE(f(0) == 0);
        REQUIRE(f(-1) == -1);
    }

    SECTION("postfix decrement mutates the variable") {
        auto f = jit->lookup_symbol<int(*)(int)>("postfix_decr_int_mutates");
        REQUIRE(f != nullptr);
        REQUIRE(f(5) == 4);   // variable was decremented
        REQUIRE(f(0) == -1);
        REQUIRE(f(1) == 0);
    }

    SECTION("postfix decrement returns old (pre-decrement) value") {
        auto f = jit->lookup_symbol<int(*)(int)>("postfix_decr_int_result_is_old");
        REQUIRE(f != nullptr);
        REQUIRE(f(5) == 5);   // b = a--, a was 5, so b = 5 (old value)
        REQUIRE(f(0) == 0);
        REQUIRE(f(1) == 1);
    }

    SECTION( "int32 not" ) {
        auto _not = jit->lookup_symbol<type_t(*)(type_t)>("not");
        REQUIRE(_not != nullptr);
        REQUIRE( _not(42) == -43 );
    }

    SECTION("int32 equal") {
        auto eq = jit->lookup_symbol<bool(*)(type_t, type_t)>("eq");
        REQUIRE(eq != nullptr);
        REQUIRE( eq(42, 42) == true );
        REQUIRE( eq(42, 24) == false );
    }

    SECTION("int32 not equal") {
        auto ne = jit->lookup_symbol<bool(*)(type_t, type_t)>("ne");
        REQUIRE(ne != nullptr);
        REQUIRE( ne(42, 42) == false );
        REQUIRE( ne(42, 24) == true );
    }

    SECTION("int32 less than") {
        auto lt = jit->lookup_symbol<bool(*)(type_t, type_t)>("lt");
        REQUIRE(lt != nullptr);
        REQUIRE( lt(42, 42) == false );
        REQUIRE( lt(42, 24) == false );
        REQUIRE( lt(24, 42) == true );
    }

    SECTION("int32 less or equal") {
        auto le = jit->lookup_symbol<bool(*)(type_t, type_t)>("le");
        REQUIRE(le != nullptr);
        REQUIRE( le(42, 42) == true );
        REQUIRE( le(42, 24) == false );
        REQUIRE( le(24, 42) == true );
    }

    SECTION("int32 greater than") {
        auto gt = jit->lookup_symbol<bool(*)(type_t, type_t)>("gt");
        REQUIRE(gt != nullptr);
        REQUIRE( gt(42, 42) == false );
        REQUIRE( gt(42, 24) == true );
        REQUIRE( gt(24, 42) == false );
    }

    SECTION("int32 greater or equal") {
        auto ge = jit->lookup_symbol<bool(*)(type_t, type_t)>("ge");
        REQUIRE(ge != nullptr);
        REQUIRE( ge(42, 42) == true );
        REQUIRE( ge(42, 24) == true );
        REQUIRE( ge(24, 42) == false );
    }
}

TEST_CASE( "uint32 arithmetic", "[gen][uint32][arithmetic]" ) {

    auto jit = gen_jit(R"SRC(
        module gen_arithmetic_int_07;
        add(a : unsigned int, b : unsigned int) : unsigned int {
            return a + b;
        }
        sub(a : unsigned int, b : unsigned int) : unsigned int {
            return a - b;
        }
        mul(a : unsigned int, b : unsigned int) : unsigned int {
            return a * b;
        }
        div(a : unsigned int, b : unsigned int) : unsigned int {
            return a / b;
        }
        mod(a : unsigned int, b : unsigned int) : unsigned int {
            return a % b;
        }
        and(a : unsigned int, b : unsigned int) : unsigned int {
            return a & b;
        }
        or(a : unsigned int, b : unsigned int) : unsigned int {
            return a | b;
        }
        xor(a : unsigned int, b : unsigned int) : unsigned int {
            return a ^ b;
        }
        lsh(a : unsigned int, b : unsigned int) : unsigned int {
            return a << b;
        }
        rsh(a : unsigned int, b : unsigned int) : unsigned int {
            return a >> b;
        }
        plus(a : unsigned int) : unsigned int {
            return + a;
        }
        minus(a : unsigned int) : unsigned int {
            return - a;
        }
        not(a : unsigned int) : unsigned int {
            return ~ a;
        }
        eq(a:unsigned int, b:unsigned int) : bool { return a == b; }
        ne(a:unsigned int, b:unsigned int) : bool { return a != b; }
        lt(a:unsigned int, b:unsigned int) : bool { return a < b; }
        le(a:unsigned int, b:unsigned int) : bool { return a <= b; }
        gt(a:unsigned int, b:unsigned int) : bool { return a > b; }
        ge(a:unsigned int, b:unsigned int) : bool { return a >= b; }
        )SRC");
    REQUIRE( jit );

    typedef uint32_t type_t;

    SECTION( "uint32 addition" ) {
        auto add = jit->lookup_symbol<type_t(*)(type_t, type_t)>("add");
        REQUIRE(add != nullptr);
        REQUIRE( add(0, 0) == 0 );
        REQUIRE( add(2, 3) == 5 );
    }

    SECTION( "uint32 substraction" ) {
        auto sub = jit->lookup_symbol<type_t(*)(type_t, type_t)>("sub");
        REQUIRE(sub != nullptr);
        REQUIRE( sub(0, 0) == 0 );
        REQUIRE( sub(3, 2) == 1 );
        REQUIRE( sub(42, 42) == 0 );
    }

    SECTION( "uint32 multiplication" ) {
        auto mul = jit->lookup_symbol<type_t(*)(type_t, type_t)>("mul");
        REQUIRE(mul != nullptr);
        REQUIRE( mul(0, 0) == 0 );
        REQUIRE( mul(2, 3) == 6 );
    }

    SECTION( "uint32 division" ) {
        auto div = jit->lookup_symbol<type_t(*)(type_t, type_t)>("div");
        REQUIRE(div != nullptr);
        REQUIRE( div(6, 3) == 2 );
    }

    SECTION( "uint32 modulo" ) {
        auto mod = jit->lookup_symbol<type_t(*)(type_t, type_t)>("mod");
        REQUIRE(mod != nullptr);
        REQUIRE( mod(6, 2) == 0 );
        REQUIRE( mod(7, 3) == 1 );
    }

    SECTION( "uint32 bitwise and" ) {
        auto _and = jit->lookup_symbol<type_t(*)(type_t, type_t)>("and");
        REQUIRE(_and != nullptr);
        REQUIRE( _and(5, 3) == 1 );
    }

    SECTION( "uint32 bitwise or" ) {
        auto _or = jit->lookup_symbol<type_t(*)(type_t, type_t)>("or");
        REQUIRE(_or != nullptr);
        REQUIRE( _or(5, 3) == 7 );
    }

    SECTION( "uint32 bitwise xor" ) {
        auto _xor = jit->lookup_symbol<type_t(*)(type_t, type_t)>("xor");
        REQUIRE(_xor != nullptr);
        REQUIRE( _xor(5, 3) == 6 );
    }

    SECTION( "uint32 left shift" ) {
        auto lsh = jit->lookup_symbol<type_t(*)(type_t, type_t)>("lsh");
        REQUIRE(lsh != nullptr);
        REQUIRE( lsh(21, 2) == 84 );
    }

    SECTION( "uint32 right shift" ) {
        auto rsh = jit->lookup_symbol<type_t(*)(type_t, type_t)>("rsh");
        REQUIRE(rsh != nullptr);
        REQUIRE( rsh(84, 2) == 21 );
    }

    SECTION( "uint32 plus" ) {
        auto plus = jit->lookup_symbol<type_t(*)(type_t)>("plus");
        REQUIRE(plus != nullptr);
        REQUIRE( plus(42) == 42 );
    }

    SECTION( "uint32 minus" ) {
        auto minus = jit->lookup_symbol<type_t(*)(type_t)>("minus");
        REQUIRE(minus != nullptr);
        REQUIRE( minus(42) == 4294967254 );
    }

    SECTION( "uint32 not" ) {
        auto _not = jit->lookup_symbol<type_t(*)(type_t)>("not");
        REQUIRE(_not != nullptr);
        REQUIRE( _not(42) == 4294967253 );
    }

    SECTION("uint32 equal") {
        auto eq = jit->lookup_symbol<bool(*)(type_t, type_t)>("eq");
        REQUIRE(eq != nullptr);
        REQUIRE( eq(42, 42) == true );
        REQUIRE( eq(42, 24) == false );
    }

    SECTION("uint32 not equal") {
        auto ne = jit->lookup_symbol<bool(*)(type_t, type_t)>("ne");
        REQUIRE(ne != nullptr);
        REQUIRE( ne(42, 42) == false );
        REQUIRE( ne(42, 24) == true );
    }

    SECTION("uint32 less than") {
        auto lt = jit->lookup_symbol<bool(*)(type_t, type_t)>("lt");
        REQUIRE(lt != nullptr);
        REQUIRE( lt(42, 42) == false );
        REQUIRE( lt(42, 24) == false );
        REQUIRE( lt(24, 42) == true );
    }

    SECTION("uint32 less or equal") {
        auto le = jit->lookup_symbol<bool(*)(type_t, type_t)>("le");
        REQUIRE(le != nullptr);
        REQUIRE( le(42, 42) == true );
        REQUIRE( le(42, 24) == false );
        REQUIRE( le(24, 42) == true );
    }

    SECTION("uint32 greater than") {
        auto gt = jit->lookup_symbol<bool(*)(type_t, type_t)>("gt");
        REQUIRE(gt != nullptr);
        REQUIRE( gt(42, 42) == false );
        REQUIRE( gt(42, 24) == true );
        REQUIRE( gt(24, 42) == false );
    }

    SECTION("uint32 greater or equal") {
        auto ge = jit->lookup_symbol<bool(*)(type_t, type_t)>("ge");
        REQUIRE(ge != nullptr);
        REQUIRE( ge(42, 42) == true );
        REQUIRE( ge(42, 24) == true );
        REQUIRE( ge(24, 42) == false );
    }
}

TEST_CASE( "int64 arithmetic", "[gen][int64][arithmetic]" ) {

    auto jit = gen_jit(R"SRC(
        module gen_arithmetic_int_08;
        add(a : long, b : long) : long {
            return a + b;
        }
        sub(a : long, b : long) : long {
            return a - b;
        }
        mul(a : long, b : long) : long {
            return a * b;
        }
        div(a : long, b : long) : long {
            return a / b;
        }
        mod(a : long, b : long) : long {
            return a % b;
        }
        and(a : long, b : long) : long {
            return a & b;
        }
        or(a : long, b : long) : long {
            return a | b;
        }
        xor(a : long, b : long) : long {
            return a ^ b;
        }
        lsh(a : long, b : long) : long {
            return a << b;
        }
        rsh(a : long, b : long) : long {
            return a >> b;
        }
        plus(a : long) : long {
            return + a;
        }
        minus(a : long) : long {
            return - a;
        }
        not(a : long) : long {
            return ~ a;
        }
        prefix_incr_long(a : long) : long {
            return ++a;
        }
        prefix_decr_long(a : long) : long {
            return --a;
        }
        postfix_incr_long(a : long) : long {
            return a++;
        }
        postfix_decr_long(a : long) : long {
            return a--;
        }
        eq(a:long, b:long) : bool { return a == b; }
        ne(a:long, b:long) : bool { return a != b; }
        lt(a:long, b:long) : bool { return a < b; }
        le(a:long, b:long) : bool { return a <= b; }
        gt(a:long, b:long) : bool { return a > b; }
        ge(a:long, b:long) : bool { return a >= b; }
        )SRC");
    REQUIRE( jit );

    typedef int64_t type_t;

    SECTION( "int64 addition" ) {
        auto add = jit->lookup_symbol<type_t(*)(type_t, type_t)>("add");
        REQUIRE(add != nullptr);
        REQUIRE( add(0, 0) == 0 );
        REQUIRE( add(2, 3) == 5 );
        REQUIRE( add(-2, -3) == -5 );
        REQUIRE( add(42, -42) == 0 );
    }

    SECTION( "int64 substraction" ) {
        auto sub = jit->lookup_symbol<type_t(*)(type_t, type_t)>("sub");
        REQUIRE(sub != nullptr);
        REQUIRE( sub(0, 0) == 0 );
        REQUIRE( sub(3, 2) == 1 );
        REQUIRE( sub(2, 3) == -1 );
        REQUIRE( sub(-3, -2) == -1 );
        REQUIRE( sub(-2, -3) == 1 );
        REQUIRE( sub(42, -42) == 84 );
        REQUIRE( sub(-42, 42) == -84 );
        REQUIRE( sub(-42, -42) == 0 );
        REQUIRE( sub(42, 42) == 0 );
    }

    SECTION( "int64 multiplication" ) {
        auto mul = jit->lookup_symbol<type_t(*)(type_t, type_t)>("mul");
        REQUIRE(mul != nullptr);
        REQUIRE( mul(0, 0) == 0 );
        REQUIRE( mul(2, 3) == 6 );
        REQUIRE( mul(-2, -3) == 6 );
        REQUIRE( mul(2, -3) == -6 );
        REQUIRE( mul(-2, 3) == -6 );
    }

    SECTION( "int64 division" ) {
        auto div = jit->lookup_symbol<type_t(*)(type_t, type_t)>("div");
        REQUIRE(div != nullptr);
        REQUIRE( div(6, 3) == 2 );
        REQUIRE( div(-6, -2) == 3 );
        REQUIRE( div(6, -3) == -2 );
        REQUIRE( div(-6, 2) == -3 );
    }

    SECTION( "int64 modulo" ) {
        auto mod = jit->lookup_symbol<type_t(*)(type_t, type_t)>("mod");
        REQUIRE(mod != nullptr);
        REQUIRE( mod(6, 2) == 0 );
        REQUIRE( mod(7, 3) == 1 );
    }

    SECTION( "int64 bitwise and" ) {
        auto _and = jit->lookup_symbol<type_t(*)(type_t, type_t)>("and");
        REQUIRE(_and != nullptr);
        REQUIRE( _and(5, 3) == 1 );
    }

    SECTION( "int64 bitwise or" ) {
        auto _or = jit->lookup_symbol<type_t(*)(type_t, type_t)>("or");
        REQUIRE(_or != nullptr);
        REQUIRE( _or(5, 3) == 7 );
    }

    SECTION( "int64 bitwise xor" ) {
        auto _xor = jit->lookup_symbol<type_t(*)(type_t, type_t)>("xor");
        REQUIRE(_xor != nullptr);
        REQUIRE( _xor(5, 3) == 6 );
    }

    SECTION( "int64 left shift" ) {
        auto lsh = jit->lookup_symbol<type_t(*)(type_t, type_t)>("lsh");
        REQUIRE(lsh != nullptr);
        REQUIRE( lsh(21, 2) == 84 );
    }

    SECTION( "int64 right shift" ) {
        auto rsh = jit->lookup_symbol<type_t(*)(type_t, type_t)>("rsh");
        REQUIRE(rsh != nullptr);
        REQUIRE( rsh(84, 2) == 21 );
    }

    SECTION( "int64 plus" ) {
        auto plus = jit->lookup_symbol<type_t(*)(type_t)>("plus");
        REQUIRE(plus != nullptr);
        REQUIRE( plus(42) == 42 );
    }

    SECTION( "int64 minus" ) {
        auto minus = jit->lookup_symbol<type_t(*)(type_t)>("minus");
        REQUIRE(minus != nullptr);
        REQUIRE( minus(42) == -42 );
    }

    SECTION("prefix increment long") {
        auto f = jit->lookup_symbol<long(*)(long)>("prefix_incr_long");
        REQUIRE(f != nullptr);
        REQUIRE(f(0L) == 1L);
        REQUIRE(f(41L) == 42L);
        REQUIRE(f(-1L) == 0L);
    }

    SECTION("prefix decrement long") {
        auto f = jit->lookup_symbol<long(*)(long)>("prefix_decr_long");
        REQUIRE(f != nullptr);
        REQUIRE(f(1L) == 0L);
        REQUIRE(f(42L) == 41L);
        REQUIRE(f(0L) == -1L);
    }

    SECTION("postfix increment long") {
        auto f = jit->lookup_symbol<long(*)(long)>("postfix_incr_long");
        REQUIRE(f != nullptr);
        REQUIRE(f(0L) == 0L);
        REQUIRE(f(41L) == 41L);
        REQUIRE(f(-1L) == -1L);
    }

    SECTION("postfix decrement long") {
        auto f = jit->lookup_symbol<long(*)(long)>("postfix_decr_long");
        REQUIRE(f != nullptr);
        REQUIRE(f(1L) == 1L);
        REQUIRE(f(42L) == 42L);
        REQUIRE(f(0L) == 0L);
    }

    SECTION( "int64 not" ) {
        auto _not = jit->lookup_symbol<type_t(*)(type_t)>("not");
        REQUIRE(_not != nullptr);
        REQUIRE( _not(42) == -43 );
    }

    SECTION("int64 equal") {
        auto eq = jit->lookup_symbol<bool(*)(type_t, type_t)>("eq");
        REQUIRE(eq != nullptr);
        REQUIRE( eq(42, 42) == true );
        REQUIRE( eq(42, 24) == false );
    }

    SECTION("int64 not equal") {
        auto ne = jit->lookup_symbol<bool(*)(type_t, type_t)>("ne");
        REQUIRE(ne != nullptr);
        REQUIRE( ne(42, 42) == false );
        REQUIRE( ne(42, 24) == true );
    }

    SECTION("int64 less than") {
        auto lt = jit->lookup_symbol<bool(*)(type_t, type_t)>("lt");
        REQUIRE(lt != nullptr);
        REQUIRE( lt(42, 42) == false );
        REQUIRE( lt(42, 24) == false );
        REQUIRE( lt(24, 42) == true );
    }

    SECTION("int64 less or equal") {
        auto le = jit->lookup_symbol<bool(*)(type_t, type_t)>("le");
        REQUIRE(le != nullptr);
        REQUIRE( le(42, 42) == true );
        REQUIRE( le(42, 24) == false );
        REQUIRE( le(24, 42) == true );
    }

    SECTION("int64 greater than") {
        auto gt = jit->lookup_symbol<bool(*)(type_t, type_t)>("gt");
        REQUIRE(gt != nullptr);
        REQUIRE( gt(42, 42) == false );
        REQUIRE( gt(42, 24) == true );
        REQUIRE( gt(24, 42) == false );
    }

    SECTION("int64 greater or equal") {
        auto ge = jit->lookup_symbol<bool(*)(type_t, type_t)>("ge");
        REQUIRE(ge != nullptr);
        REQUIRE( ge(42, 42) == true );
        REQUIRE( ge(42, 24) == true );
        REQUIRE( ge(24, 42) == false );
    }
}

TEST_CASE( "uint64 arithmetic", "[gen][uint64][arithmetic]" ) {

    auto jit = gen_jit(R"SRC(
        module gen_arithmetic_int_09;
        add(a : unsigned long, b : unsigned long) : unsigned long {
            return a + b;
        }
        sub(a : unsigned long, b : unsigned long) : unsigned long {
            return a - b;
        }
        mul(a : unsigned long, b : unsigned long) : unsigned long {
            return a * b;
        }
        div(a : unsigned long, b : unsigned long) : unsigned long {
            return a / b;
        }
        mod(a : unsigned long, b : unsigned long) : unsigned long {
            return a % b;
        }
        and(a : unsigned long, b : unsigned long) : unsigned long {
            return a & b;
        }
        or(a : unsigned long, b : unsigned long) : unsigned long {
            return a | b;
        }
        xor(a : unsigned long, b : unsigned long) : unsigned long {
            return a ^ b;
        }
        lsh(a : unsigned long, b : unsigned long) : unsigned long {
            return a << b;
        }
        rsh(a : unsigned long, b : unsigned long) : unsigned long {
            return a >> b;
        }
        plus(a : unsigned long) : unsigned long {
            return + a;
        }
        minus(a : unsigned long) : unsigned long {
            return - a;
        }
        not(a : unsigned long) : unsigned long {
            return ~ a;
        }
        eq(a:unsigned long, b:unsigned long) : bool { return a == b; }
        ne(a:unsigned long, b:unsigned long) : bool { return a != b; }
        lt(a:unsigned long, b:unsigned long) : bool { return a < b; }
        le(a:unsigned long, b:unsigned long) : bool { return a <= b; }
        gt(a:unsigned long, b:unsigned long) : bool { return a > b; }
        ge(a:unsigned long, b:unsigned long) : bool { return a >= b; }
        )SRC");
    REQUIRE( jit );

    typedef uint64_t type_t;

    SECTION( "uint64 addition" ) {
        auto add = jit->lookup_symbol<type_t(*)(type_t, type_t)>("add");
        REQUIRE(add != nullptr);
        REQUIRE( add(0, 0) == 0 );
        REQUIRE( add(2, 3) == 5 );
    }

    SECTION( "uint64 substraction" ) {
        auto sub = jit->lookup_symbol<type_t(*)(type_t, type_t)>("sub");
        REQUIRE(sub != nullptr);
        REQUIRE( sub(0, 0) == 0 );
        REQUIRE( sub(3, 2) == 1 );
        REQUIRE( sub(42, 42) == 0 );
    }

    SECTION( "uint64 multiplication" ) {
        auto mul = jit->lookup_symbol<int64_t(*)(int64_t, int64_t)>("mul");
        REQUIRE(mul != nullptr);
        REQUIRE( mul(0, 0) == 0 );
        REQUIRE( mul(2, 3) == 6 );
    }

    SECTION( "uint64 division" ) {
        auto div = jit->lookup_symbol<type_t(*)(type_t, type_t)>("div");
        REQUIRE(div != nullptr);
        REQUIRE( div(6, 3) == 2 );
    }

    SECTION( "uint64 modulo" ) {
        auto mod = jit->lookup_symbol<type_t(*)(type_t, type_t)>("mod");
        REQUIRE(mod != nullptr);
        REQUIRE( mod(6, 2) == 0 );
        REQUIRE( mod(7, 3) == 1 );
    }

    SECTION( "uint64 bitwise and" ) {
        auto _and = jit->lookup_symbol<type_t(*)(type_t, type_t)>("and");
        REQUIRE(_and != nullptr);
        REQUIRE( _and(5, 3) == 1 );
    }

    SECTION( "uint64 bitwise or" ) {
        auto _or = jit->lookup_symbol<type_t(*)(type_t, type_t)>("or");
        REQUIRE(_or != nullptr);
        REQUIRE( _or(5, 3) == 7 );
    }

    SECTION( "uint64 bitwise xor" ) {
        auto _xor = jit->lookup_symbol<type_t(*)(type_t, type_t)>("xor");
        REQUIRE(_xor != nullptr);
        REQUIRE( _xor(5, 3) == 6 );
    }

    SECTION( "uint64 left shift" ) {
        auto lsh = jit->lookup_symbol<type_t(*)(type_t, type_t)>("lsh");
        REQUIRE(lsh != nullptr);
        REQUIRE( lsh(21, 2) == 84 );
    }

    SECTION( "uint64 right shift" ) {
        auto rsh = jit->lookup_symbol<type_t(*)(type_t, type_t)>("rsh");
        REQUIRE(rsh != nullptr);
        REQUIRE( rsh(84, 2) == 21 );
    }

    SECTION( "uint64 plus" ) {
        auto plus = jit->lookup_symbol<type_t(*)(type_t)>("plus");
        REQUIRE(plus != nullptr);
        REQUIRE( plus(42) == 42 );
    }

    SECTION( "uint64 minus" ) {
        auto minus = jit->lookup_symbol<type_t(*)(type_t)>("minus");
        REQUIRE(minus != nullptr);
        REQUIRE( minus(42) == 18446744073709551574ull );
    }

    SECTION( "uint64 not" ) {
        auto _not = jit->lookup_symbol<type_t(*)(type_t)>("not");
        REQUIRE(_not != nullptr);
        REQUIRE( _not(42) == 18446744073709551573ull );
    }

    SECTION("uint64 equal") {
        auto eq = jit->lookup_symbol<bool(*)(type_t, type_t)>("eq");
        REQUIRE(eq != nullptr);
        REQUIRE( eq(42, 42) == true );
        REQUIRE( eq(42, 24) == false );
    }

    SECTION("uint64 not equal") {
        auto ne = jit->lookup_symbol<bool(*)(type_t, type_t)>("ne");
        REQUIRE(ne != nullptr);
        REQUIRE( ne(42, 42) == false );
        REQUIRE( ne(42, 24) == true );
    }

    SECTION("uint64 less than") {
        auto lt = jit->lookup_symbol<bool(*)(type_t, type_t)>("lt");
        REQUIRE(lt != nullptr);
        REQUIRE( lt(42, 42) == false );
        REQUIRE( lt(42, 24) == false );
        REQUIRE( lt(24, 42) == true );
    }

    SECTION("uint64 less or equal") {
        auto le = jit->lookup_symbol<bool(*)(type_t, type_t)>("le");
        REQUIRE(le != nullptr);
        REQUIRE( le(42, 42) == true );
        REQUIRE( le(42, 24) == false );
        REQUIRE( le(24, 42) == true );
    }

    SECTION("uint64 greater than") {
        auto gt = jit->lookup_symbol<bool(*)(type_t, type_t)>("gt");
        REQUIRE(gt != nullptr);
        REQUIRE( gt(42, 42) == false );
        REQUIRE( gt(42, 24) == true );
        REQUIRE( gt(24, 42) == false );
    }

    SECTION("uint64 greater or equal") {
        auto ge = jit->lookup_symbol<bool(*)(type_t, type_t)>("ge");
        REQUIRE(ge != nullptr);
        REQUIRE( ge(42, 42) == true );
        REQUIRE( ge(42, 24) == true );
        REQUIRE( ge(24, 42) == false );
    }
}


// ─────────────────────────────────────────────────────────────────────────────
// Integer literal range validation
// ─────────────────────────────────────────────────────────────────────────────

namespace {

unsigned int integer_literal_error_code(std::string_view src) {
    try {
        gen_jit_throws(src);
    } catch (const k::log::compiler_error& error) {
        return error.get_diagnostic().code;
    }
    return 0;
}

constexpr auto out_of_range_code =
    static_cast<unsigned int>(k::diag::model_diag::ERR_INTEGER_LITERAL_OUT_OF_RANGE);

} // namespace

TEST_CASE("Integer literals accept exact bounds of every width",
          "[gen][integer-literal][regression]") {
    auto jit = gen_jit(R"SRC(
        module gen_int_literal_01;
        int_max() : int { return 2147483647; }
        int_min() : int { return -2147483648; }
        long_max() : long { return 9223372036854775807L; }
        long_min() : long { return -9223372036854775808L; }
        short_min() : short { return -32768s; }
        byte_min() : byte { return -128b; }
        uint_max() : unsigned int { return 4294967295u; }
        ulong_max() : unsigned long { return 18446744073709551615ul; }
        hex_max() : int { return 0x7FFFFFFF; }
        hex_uint() : unsigned int { return 0xFFFFFFFFu; }
        bin_min() : int { return -0b10000000000000000000000000000000; }
        oct_max() : int { return 017777777777; }
        const_min() : int {
            v : const int = -2147483648;
            return v;
        }
    )SRC");
    REQUIRE(jit != nullptr);
    CHECK(jit->lookup_symbol<int(*)()>("int_max")() == 2147483647);
    CHECK(jit->lookup_symbol<int(*)()>("int_min")() == INT32_MIN);
    CHECK(jit->lookup_symbol<int64_t(*)()>("long_max")() == INT64_MAX);
    CHECK(jit->lookup_symbol<int64_t(*)()>("long_min")() == INT64_MIN);
    CHECK(jit->lookup_symbol<int16_t(*)()>("short_min")() == INT16_MIN);
    CHECK(jit->lookup_symbol<int8_t(*)()>("byte_min")() == INT8_MIN);
    CHECK(jit->lookup_symbol<uint32_t(*)()>("uint_max")() == UINT32_MAX);
    CHECK(jit->lookup_symbol<uint64_t(*)()>("ulong_max")() == UINT64_MAX);
    CHECK(jit->lookup_symbol<int(*)()>("hex_max")() == INT32_MAX);
    CHECK(jit->lookup_symbol<uint32_t(*)()>("hex_uint")() == UINT32_MAX);
    CHECK(jit->lookup_symbol<int(*)()>("bin_min")() == INT32_MIN);
    CHECK(jit->lookup_symbol<int(*)()>("oct_max")() == INT32_MAX);
    CHECK(jit->lookup_symbol<int(*)()>("const_min")() == INT32_MIN);
}

TEST_CASE("Integer literals beyond their type are rejected with a diagnostic",
          "[gen][integer-literal][regression]") {
    SECTION("int above maximum") {
        CHECK(integer_literal_error_code("module gen_int_literal_02; f() : int { return 2147483648; }")
              == out_of_range_code);
    }
    SECTION("int below minimum") {
        CHECK(integer_literal_error_code("module gen_int_literal_03; f() : int { return -2147483649; }")
              == out_of_range_code);
    }
    SECTION("signed minimum magnitude is only valid when negated") {
        CHECK(integer_literal_error_code("module gen_int_literal_05; f() : int { return 1 - 2147483648; }")
              == out_of_range_code);
    }
    SECTION("hexadecimal and binary literals use the same bounds") {
        CHECK(integer_literal_error_code("module gen_int_literal_06; f() : int { return 0xFFFFFFFF; }")
              == out_of_range_code);
        CHECK(integer_literal_error_code("module gen_int_literal_07; f() : int { return 0x100000000u; }")
              == out_of_range_code);
    }
    SECTION("narrow and wide suffixes") {
        CHECK(integer_literal_error_code("module gen_int_literal_08; f() : byte { return 128b; }")
              == out_of_range_code);
        CHECK(integer_literal_error_code("module gen_int_literal_09; f() : short { return 32768s; }")
              == out_of_range_code);
        CHECK(integer_literal_error_code("module gen_int_literal_10; f() : long { return 9223372036854775808L; }")
              == out_of_range_code);
        CHECK(integer_literal_error_code("module gen_int_literal_11; f() : unsigned long { return 18446744073709551616ul; }")
              == out_of_range_code);
    }
    SECTION("absurdly large literal") {
        CHECK(integer_literal_error_code(
                  "module gen_int_literal_12; f() : long { return 99999999999999999999999999999999999999999999999999L; }")
              == out_of_range_code);
    }
    SECTION("constant evaluation path") {
        CHECK(integer_literal_error_code(R"SRC(
            module gen_int_literal_13;
            template<int N> get_n() : int { return N; }
            main() : int { return get_n<2147483648>(); }
        )SRC") == out_of_range_code);
    }
    SECTION("diagnostic names the literal and carries a source location") {
        try {
            gen_jit_throws("module gen_int_literal_14; f() : int { return 2147483648; }");
            FAIL("Expected an out-of-range diagnostic");
        } catch (const k::log::compiler_error& error) {
            CHECK(error.get_diagnostic().message.find("out of range") != std::string::npos);
            REQUIRE(!error.get_diagnostic().args.empty());
            CHECK(error.get_diagnostic().args[0] == "2147483648");
        }
    }
}

TEST_CASE("Integer literal constant path keeps exact values",
          "[gen][integer-literal][regression]") {
    auto jit = gen_jit(R"SRC(
        module gen_int_literal_15;
        template<int N> get_n() : int { return N; }
        template<long N> get_l() : long { return N; }
        n_max() : int { return get_n<2147483647>(); }
        l_big() : long { return get_l<4294967296L>(); }
    )SRC");
    REQUIRE(jit != nullptr);
    CHECK(jit->lookup_symbol<int(*)()>("n_max")() == INT32_MAX);
    CHECK(jit->lookup_symbol<int64_t(*)()>("l_big")() == 4294967296LL);
}

TEST_CASE("Negated signed minima and unsigned negation keep their own type in constants",
          "[gen][integer-literal][constexpr][regression]") {
    auto jit = gen_jit(R"SRC(
        module gen_int_literal_16;
        template<int N> get_i() : int { return N; }
        template<long N> get_l() : long { return N; }
        template<short N> get_s() : short { return N; }
        template<unsigned int N> get_u() : unsigned int { return N; }
        widen_l(v : long) : long { return v; }
        widen_i(v : int) : int { return v; }
        l_from_int_min() : long { return get_l<-2147483648>(); }
        i_from_int_min() : int { return get_i<-2147483648>(); }
        l_from_byte_min() : long { return get_l<-128b>(); }
        s_from_byte_min() : short { return get_s<-128b>(); }
        l_from_short_min() : long { return get_l<-32768s>(); }
        l_from_long_min() : long { return get_l<-9223372036854775808L>(); }
        u_neg() : unsigned int { return get_u<-1u>(); }
        u_not() : unsigned int { return get_u<~5u>(); }
        i_not() : int { return get_i<~5>(); }
        widen_byte_min() : long { return widen_l(-128b); }
        widen_byte_min_i() : int { return widen_i(-128b); }
        const_byte_min() : long {
            v : const byte = -128b;
            return widen_l(v);
        }
        byte_max() : byte { return 127b; }
    )SRC");
    REQUIRE(jit != nullptr);
    CHECK(jit->lookup_symbol<int64_t(*)()>("l_from_int_min")() == INT32_MIN);
    CHECK(jit->lookup_symbol<int(*)()>("i_from_int_min")() == INT32_MIN);
    CHECK(jit->lookup_symbol<int64_t(*)()>("l_from_byte_min")() == -128);
    CHECK(jit->lookup_symbol<int16_t(*)()>("s_from_byte_min")() == -128);
    CHECK(jit->lookup_symbol<int64_t(*)()>("l_from_short_min")() == -32768);
    CHECK(jit->lookup_symbol<int64_t(*)()>("l_from_long_min")() == INT64_MIN);
    CHECK(jit->lookup_symbol<uint32_t(*)()>("u_neg")() == UINT32_MAX);
    CHECK(jit->lookup_symbol<uint32_t(*)()>("u_not")() == 4294967290u);
    CHECK(jit->lookup_symbol<int(*)()>("i_not")() == -6);
    CHECK(jit->lookup_symbol<int64_t(*)()>("widen_byte_min")() == -128);
    CHECK(jit->lookup_symbol<int(*)()>("widen_byte_min_i")() == -128);
    CHECK(jit->lookup_symbol<int64_t(*)()>("const_byte_min")() == -128);
    CHECK(jit->lookup_symbol<int8_t(*)()>("byte_max")() == 127);
}

TEST_CASE("128-bit integer constants keep every bit",
          "[gen][integer-literal][constexpr][int128][regression]") {
    auto jit = gen_jit(R"SRC(
        module gen_int_literal_17;
        template<long long N> get_ll() : long long { return N; }
        template<unsigned long long N> get_ull() : unsigned long long { return N; }
        template<long N> get_l() : long { return N; }
        template<bool B> get_b() : int { if (B) { return 1; } return 0; }
        shifted() : long long { return get_ll<1ll << 100>(); }
        shifted_top() : long long { return get_ll<1ll << 126>(); }
        shifted_right() : long long { return get_ll<((1ll << 100) >> 98)>(); }
        sum() : long long { return get_ll<(1ll << 100) + (1ll << 99)>(); }
        ll_max() : long long { return get_ll<170141183460469231731687303715884105727ll>(); }
        ll_min() : long long { return get_ll<-170141183460469231731687303715884105728ll>(); }
        ull_max() : unsigned long long { return get_ull<340282366920938463463374607431768211455ull>(); }
        ull_shifted() : unsigned long long { return get_ull<1ull << 127>(); }
        negated() : long long { return get_ll<-(1ll << 100)>(); }
        widened() : long long { return get_ll<(long long)(1ul << 40)>(); }
        truncated() : long { return get_l<(long)((1ll << 64) + 5ll)>(); }
        greater() : int { return get_b<((1ll << 100) > (1ll << 99))>(); }
        equal() : int { return get_b<(1ll << 100) == (1ll << 100)>(); }
        runtime() : long long { return 1ll << 100; }
    )SRC");
    REQUIRE(jit != nullptr);
    using i128 = __int128;
    using u128 = unsigned __int128;
    const i128 one = 1;
    CHECK(jit->lookup_symbol<i128(*)()>("shifted")() == (one << 100));
    CHECK(jit->lookup_symbol<i128(*)()>("shifted_top")() == (one << 126));
    CHECK(jit->lookup_symbol<i128(*)()>("shifted_right")() == 4);
    CHECK(jit->lookup_symbol<i128(*)()>("sum")() == (one << 100) + (one << 99));
    CHECK(jit->lookup_symbol<i128(*)()>("ll_max")() == static_cast<i128>(~static_cast<u128>(0) >> 1));
    CHECK(jit->lookup_symbol<i128(*)()>("ll_min")() == -static_cast<i128>(~static_cast<u128>(0) >> 1) - 1);
    CHECK(jit->lookup_symbol<u128(*)()>("ull_max")() == ~static_cast<u128>(0));
    CHECK(jit->lookup_symbol<u128(*)()>("ull_shifted")() == (static_cast<u128>(1) << 127));
    CHECK(jit->lookup_symbol<i128(*)()>("negated")() == -(one << 100));
    CHECK(jit->lookup_symbol<i128(*)()>("widened")() == (one << 40));
    CHECK(jit->lookup_symbol<int64_t(*)()>("truncated")() == 5);
    CHECK(jit->lookup_symbol<int(*)()>("greater")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("equal")() == 1);
    CHECK(jit->lookup_symbol<i128(*)()>("runtime")() == (one << 100));
}

TEST_CASE("128-bit literal beyond the long long range is rejected",
          "[gen][integer-literal][int128][regression]") {
    CHECK_THROWS_AS(gen_jit_throws("module gen_int_literal_18; f() : long long { return 170141183460469231731687303715884105728ll; }"),
                    k::log::compiler_error);
    CHECK_THROWS_AS(gen_jit_throws("module gen_int_literal_19; f() : unsigned long long { return 340282366920938463463374607431768211456ull; }"),
                    k::log::compiler_error);
}
