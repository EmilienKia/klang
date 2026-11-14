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

/**
 * Tests for const-ness: const variables, const parameters, const pointers/links.
 */

#include <catch2/catch_test_macros.hpp>
#include "helpers.hpp"
#include "../src/errors.hpp"

#include <string>
#include <string_view>

TEST_CASE("Const aggregate observer fields are loaded for calls",
          "[gen][const][stored-observer][regression]") {
    std::string aggregate;
    SECTION("struct") { aggregate = "struct"; }
    SECTION("class") { aggregate = "class"; }

    auto jit = gen_jit(std::string(R"SRC(
        module k;
        selections : int = 0;
        struct Native { value : int = 7; }
        read_link(value : const Native+) : int { return value->value; }
        read_view(value : const Native?) : int { return value->value; }
        write_pointer(value : Native*) { value->value += 1; }
        write_link(value : Native+) { value->value += 1; }
        write_view(value : Native?) { value->value += 1; }
    )SRC") + aggregate + R"SRC( Box {
        private:
            native : Native*;
            frozen : const Native*;
            link : Native+;
            view : Native?;
            static read_pointer(value : const Native*) : int { return value->value; }
        public:
            Box(value : Native&) : native(&value), frozen(&value), link(&value), view(&value) {}
            const selected() : const Box& {
                ++selections;
                return this;
            }
            const inspect(other : const Box&) : int {
                result : int = read_pointer(other.selected().native)
                    + read_pointer(other.frozen)
                    + read_link(other.link) + read_view(other.view)
                    + read_pointer(other.link) + read_pointer(other.view);
                write_pointer(other.native);
                write_link(other.link);
                write_view(other.view);
                return result;
            }
            const read_self() : int { return read_pointer(native); }
        }
        test() : int {
            value : Native;
            box : Box(value);
            if (box.inspect(box) != 42) return -1;
            if (selections != 1) return -2;
            return box.read_self();
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 10);
}

TEST_CASE("Const aggregate observer upcasts preserve null and base offsets",
          "[gen][const][stored-observer][regression]") {
    auto jit = gen_jit(R"SRC(
        module k;
        struct Prefix { padding : long = 7; }
        struct Base { value : int = 42; }
        struct Derived : public Prefix, public Base {}
        struct Box {
            native : Derived*;
            frozen : const Derived*;
            Box(value : Derived*) : native(value), frozen(value) {}
        }
        read(value : const Base*) : int {
            if (value == null) return 11;
            return value->value;
        }
        inspect(box : const Box&) : int {
            return read(box.native) + read(box.frozen);
        }
        test() : int {
            value : Derived;
            box : Box(&value);
            empty : Box(null);
            return inspect(box) + inspect(empty);
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 106);
}

TEST_CASE("Const aggregate observer reads reject unsafe conversions",
          "[gen][const][stored-observer][regression][error]") {
    std::string_view source;
    SECTION("pointer pointee const removal") {
        source = R"SRC(
            module k;
            struct Native {}
            struct Box { native : const Native* = null; }
            write(value : Native*) {}
            inspect(box : const Box&) { write(box.native); }
        )SRC";
    }
    SECTION("link pointee const removal") {
        source = R"SRC(
            module k;
            struct Native {}
            struct Box {
                native : const Native+;
                Box(value : Native&) : native(&value) {}
            }
            write(value : Native+) {}
            inspect(box : const Box&) { write(box.native); }
        )SRC";
    }
    SECTION("view pointee const removal") {
        source = R"SRC(
            module k;
            struct Native {}
            struct Box { native : const Native? = null; }
            write(value : Native?) {}
            inspect(box : const Box&) { write(box.native); }
        )SRC";
    }
    SECTION("upcast must not remove pointee const") {
        source = R"SRC(
            module k;
            struct Base {}
            struct Derived : public Base {}
            struct Box { native : const Derived* = null; }
            write(value : Base*) {}
            inspect(box : const Box&) { write(box.native); }
        )SRC";
    }
    SECTION("field rebinding") {
        source = R"SRC(
            module k;
            struct Native {}
            struct Box { native : Native* = null; }
            inspect(box : const Box&) { box.native = null; }
        )SRC";
    }
    SECTION("writable slot reference") {
        source = R"SRC(
            module k;
            struct Native {}
            struct Box { native : Native* = null; }
            rebind(slot : Native*&) { slot = null; }
            inspect(box : const Box&) { rebind(box.native); }
        )SRC";
    }
    SECTION("writable slot address") {
        source = R"SRC(
            module k;
            struct Native {}
            struct Box { native : Native* = null; }
            rebind(slot : Native*+) { *slot = null; }
            inspect(box : const Box&) { rebind(&box.native); }
        )SRC";
    }
    SECTION("nested pointer covariance") {
        source = R"SRC(
            module k;
            struct Native {}
            struct Box { native : Native** = null; }
            read(value : const Native**) {}
            inspect(box : const Box&) { read(box.native); }
        )SRC";
    }
    SECTION("observer overloads retain reference-conversion ties") {
        source = R"SRC(
            module k;
            struct Native {}
            struct Box { native : Native* = null; }
            pick(value : Native*) {}
            pick(value : const Native*) {}
            inspect(box : const Box&) { pick(box.native); }
        )SRC";
    }
    REQUIRE_FALSE(source.empty());
    REQUIRE_THROWS_AS(gen_jit_throws(source, false, false), k::log::compiler_error);
}

// =============================================================================
// CONST LOCAL VARIABLES
// =============================================================================

// A const local variable can be read normally.
TEST_CASE("Const local variable read", "[gen][const]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_01;

        test() : int {
            const x : int = 42;
            return x;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);
}

// A const local variable cannot be assigned after construction.
TEST_CASE("Const local variable assignment rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_02;

        test() {
            const x : int = 1;
            x = 2;
        }
    )SRC"), k::log::compiler_error);
}

// Prefix ++ forbidden on const variable.
TEST_CASE("Const prefix increment rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_03;

        test() {
            const x : int = 1;
            ++x;
        }
    )SRC"), k::log::compiler_error);
}

// Prefix -- forbidden on const variable.
TEST_CASE("Const prefix decrement rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_04;

        test() {
            const x : int = 1;
            --x;
        }
    )SRC"), k::log::compiler_error);
}

// Postfix ++ forbidden on const variable.
TEST_CASE("Const postfix increment rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_05;

        test() {
            const x : int = 1;
            x++;
        }
    )SRC"), k::log::compiler_error);
}

// Postfix -- forbidden on const variable.
TEST_CASE("Const postfix decrement rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_06;

        test() {
            const x : int = 1;
            x--;
        }
    )SRC"), k::log::compiler_error);
}

// =============================================================================
// CONST GLOBAL VARIABLES
// =============================================================================

// A const global variable can be read normally.
TEST_CASE("Const global variable read", "[gen][const]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_07;

        const ANSWER : int = 42;

        test() : int {
            return ANSWER;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);
}

// A const global variable cannot be assigned.
TEST_CASE("Const global variable assignment rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_08;

        const G : int = 10;

        test() {
            G = 20;
        }
    )SRC"), k::log::compiler_error);
}

// =============================================================================
// CONST PARAMETERS
// =============================================================================

// A const parameter can be read; it is passed by value with a const flag.
TEST_CASE("Const parameter read", "[gen][const]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_09;

        double_it(const n : int) : int {
            return n + n;
        }

        test() : int {
            return double_it(21);
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);
}

// A const parameter cannot be assigned inside the function.
TEST_CASE("Const parameter assignment rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_10;

        bad(const n : int) {
            n = 99;
        }
    )SRC"), k::log::compiler_error);
}

// Two overloads distinguishable only by const parameter: const on a by-value
// parameter is part of the function implementation, not its interface.
// Calling pick(0) is therefore ambiguous, and the compiler must report an error.
TEST_CASE("Const parameter overload is ambiguous", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_11;

        pick(n : int) : int { return 1; }
        pick(const n : int) : int { return 2; }

        test() : int {
            return pick(0);
        }
    )SRC"), k::log::compiler_error);
}

// =============================================================================
// POINTERS / LINKS TO CONST
// =============================================================================

// A mutable pointer can be assigned to a pointer-to-const (widening).
TEST_CASE("Mutable pointer to const pointer widening", "[gen][const]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_12;

        test() : int {
            x   : int  = 7;
            p   : int* = &x;
            cp  : const int* = p;   // mutable -> const: OK
            return *cp;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 7);
}

// A pointer-to-const cannot be assigned to a mutable pointer.
TEST_CASE("Const pointer to mutable pointer rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_13;

        test() {
            x   : int      = 5;
            cp  : const int* = &x;
            p   : int*       = cp;  // const -> mutable: forbidden
        }
    )SRC"), k::log::compiler_error);
}

// A mutable link can be assigned to a link-to-const (widening).
TEST_CASE("Mutable link to const link widening", "[gen][const]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_14;

        test() : int {
            x   : int  = 9;
            lnk : int+ = &x;
            clnk : const int+ = &x;   // mutable -> const: OK
            return *clnk;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 9);
}

// A link-to-const cannot be rebound to a mutable link.
TEST_CASE("Const link to mutable link rebind rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_15;

        test() {
            x    : int      = 3;
            clnk : const int+ = &x;
            lnk  : int+        = clnk;  // const -> mutable: forbidden
        }
    )SRC"), k::log::compiler_error);
}

// address-of a const variable yields a const link.
TEST_CASE("Address of const variable yields const link", "[gen][const]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_16;

        test() : int {
            const x : int = 55;
            clnk : const int+ = &x;
            return *clnk;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 55);
}

// Cannot take the address of a const variable and store it in a mutable link.
TEST_CASE("Address of const variable to mutable link rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_17;

        test() {
            const x : int = 1;
            lnk : int+ = &x;   // &x has type const int+; assigning to int+ loses const
        }
    )SRC"), k::log::compiler_error);
}

// =============================================================================
// CONST FORM EQUIVALENCE
// =============================================================================

// "const var : T" and "var : const T" and "const var : const T" are equivalent.
// All three should produce the same behaviour: read OK, assign rejected.

TEST_CASE("Const form equivalence — specifier side", "[gen][const]") {
    // Form 1: const on the specifier side  →  const x : int
    auto jit = gen_jit(R"SRC(
        module gen_const_18;
        test() : int {
            const x : int = 7;
            return x;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 7);
}

TEST_CASE("Const form equivalence — type side", "[gen][const]") {
    // Form 2: const on the type side  →  x : const int
    auto jit = gen_jit(R"SRC(
        module gen_const_19;
        test() : int {
            x : const int = 7;
            return x;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 7);
}

TEST_CASE("Const form equivalence — both sides", "[gen][const]") {
    // Form 3: const on both sides  →  const x : const int
    auto jit = gen_jit(R"SRC(
        module gen_const_20;
        test() : int {
            const x : const int = 7;
            return x;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 7);
}

TEST_CASE("Const form equivalence — type side assignment rejected", "[gen][const][error]") {
    // "x : const int" must also reject assignment
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_21;
        test() {
            x : const int = 5;
            x = 6;   // must be rejected
        }
    )SRC"), k::log::compiler_error);
}

TEST_CASE("Const form equivalence — param specifier side", "[gen][const]") {
    // Param: const n : int
    auto jit = gen_jit(R"SRC(
        module gen_const_22;
        f(const n : int) : int { return n; }
        test() : int { return f(99); }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 99);
}

TEST_CASE("Const form equivalence — param type side", "[gen][const]") {
    // Param: n : const int
    auto jit = gen_jit(R"SRC(
        module gen_const_23;
        f(n : const int) : int { return n; }
        test() : int { return f(99); }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 99);
}

TEST_CASE("Const form equivalence — param both sides", "[gen][const]") {
    // Param: const n : const int
    auto jit = gen_jit(R"SRC(
        module gen_const_24;
        f(const n : const int) : int { return n; }
        test() : int { return f(99); }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 99);
}

// The three forms of a const link are equivalent: all forbid writing through the link.
TEST_CASE("Const link form equivalence — specifier side write rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_25;
        test() {
            x : int = 3;
            const lnk : int+ = &x;
            *lnk = 5;   // must be rejected
        }
    )SRC"), k::log::compiler_error);
}

TEST_CASE("Const link form equivalence — type side write rejected", "[gen][const][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_26;
        test() {
            x : int = 3;
            lnk : const int+ = &x;
            *lnk = 5;   // must be rejected
        }
    )SRC"), k::log::compiler_error);
}

// =============================================================================
// CONST MEMBER FUNCTIONS
// =============================================================================

// A const member function can be called on a mutable object.
TEST_CASE("Const member function — call on mutable object", "[gen][const][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_27;
        struct Counter {
            value : int;
            Counter(v : int) : value(v) {}
            const get() : int { return this.value; }
        }
        test() : int {
            c : Counter(42);
            return c.get();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);
}

// A const member function can be called on a const object.
TEST_CASE("Const member function — call on const object (by ref)", "[gen][const][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_28;
        struct Point {
            x : int;
            y : int;
            Point(px : int, py : int) : x(px), y(py) {}
            const sum() : int { return this.x + this.y; }
        }
        read(p : const Point&) : int {
            return p.sum();
        }
        test() : int {
            pt : Point(3, 7);
            return read(pt);
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 10);
}

// A mutable member function cannot be called on a const object.
TEST_CASE("Mutable member function call on const object rejected", "[gen][const][struct][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_29;
        struct Counter {
            value : int;
            Counter() : value(0) {}
            increment() { ++value; }
        }
        test(c : const Counter&) {
            c.increment();   // must be rejected: mutable method on const object
        }
    )SRC"), k::log::compiler_error);
}

// A const member function cannot assign to a member field.
TEST_CASE("Const member function cannot assign to field", "[gen][const][struct][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_30;
        struct Counter {
            value : int;
            Counter() : value(0) {}
            const bad_set(v : int) { this.value = v; }  // must be rejected
        }
    )SRC"), k::log::compiler_error);
}

// Const member function can read a field.
TEST_CASE("Const member function can read field via this", "[gen][const][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_31;
        struct Box {
            size : int;
            Box(s : int) : size(s) {}
            const area() : int { return this.size * this.size; }
        }
        test() : int {
            b : Box(5);
            return b.area();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 25);
}

// const local variable of struct type: only const methods can be called.
TEST_CASE("Const local struct variable — only const methods callable", "[gen][const][struct][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_32;
        struct Counter {
            value : int;
            Counter() : value(0) {}
            increment() { ++value; }
        }
        test() {
            const c : Counter();
            c.increment();   // must be rejected
        }
    )SRC"), k::log::compiler_error);
}

// const local variable of struct type: can read field.
TEST_CASE("Const local struct variable — field is read-only", "[gen][const][struct][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_33;
        struct Point {
            x : int;
            Point(v : int) : x(v) {}
        }
        test() {
            const p : Point(3);
            p.x = 5;    // must be rejected: field of const object is const
        }
    )SRC"), k::log::compiler_error);
}

// const local variable of struct type: const method call succeeds.
TEST_CASE("Const local struct variable — const method callable", "[gen][const][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_34;
        struct Point {
            x : int;
            y : int;
            Point(px : int, py : int) : x(px), y(py) {}
            const sum() : int { return this.x + this.y; }
        }
        test() : int {
            const p : Point(4, 6);
            return p.sum();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 10);
}

// =============================================================================
// CONST STRUCT
// =============================================================================

// In a const struct, a non-const non-static member function is implicitly promoted to const
// with a warning — it is NOT rejected as a compile error.
TEST_CASE("Const struct with implicit-const method emits warning and compiles", "[gen][const][struct]") {
    // The method 'mutate' is not declared const but belongs to a const struct.
    // It should be silently promoted to const (warning emitted) and the code should compile.
    // Note: direct field assignment inside the promoted method that uses the direct-symbol
    // path (not this.x) may not yet be blocked by const checking — that is a separate issue.
    auto jit = gen_jit(R"SRC(
        module gen_const_35;
        const struct Frozen {
            x : int;
            Frozen(v : int) : x(v) {}
            const get() : int { return this.x; }
            get_via_implicit_const() : int { return this.x; }  // promoted implicitly to const
        }
        test() : int {
            f : Frozen(42);
            return f.get_via_implicit_const();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);
}

// A const struct with only const methods compiles fine.
TEST_CASE("Const struct — all const methods — compiles and runs", "[gen][const][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_36;
        const struct Frozen {
            x : int;
            Frozen(v : int) : x(v) {}
            const get() : int { return this.x; }
        }
        test() : int {
            f : Frozen(99);
            return f.get();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 99);
}

// A const struct cannot inherit from a mutable struct.
TEST_CASE("Const struct cannot inherit from mutable struct", "[gen][const][struct][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_37;
        struct Mutable {
            x : int;
            Mutable(v : int) : x(v) {}
        }
        const struct Frozen : public Mutable {
            Frozen(v : int) : Mutable(v) {}
            const get() : int { return this.x; }
        }
    )SRC", false, false), k::model::gen::resolution_error);
}

// A mutable struct can inherit from a const struct.
TEST_CASE("Mutable struct can inherit from const struct", "[gen][const][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_38;
        const struct ReadOnly {
            x : int;
            ReadOnly(v : int) : x(v) {}
            ReadOnly(src : const ReadOnly&) : x(src.x) {}
            const get() : int { return this.x; }
        }
        struct Writable : public ReadOnly {
            Writable(v : int) : ReadOnly(v) {}
            Writable(src : Writable&) : ReadOnly(src.get()) {}
            set(v : int) { this.x = v; }
        }
        test() : int {
            w : Writable(10);
            w.set(42);
            return w.get();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);
}

// Const and static are not compatible on a member function.
TEST_CASE("Const static member function rejected", "[gen][const][struct][error]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module gen_const_39;
        struct Bad {
            const static make() : int { return 1; }
        }
    )SRC"), k::log::compiler_error);
}

// =============================================================================
// CONST MEMBER FUNCTIONS — CLASS
// =============================================================================

// A const method of a class can read fields.
TEST_CASE("Class: const method can read field", "[gen][const][class]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_40;
        class Box {
            public size : int;
            Box(s : int) : size(s) {}
            const area() : int { return this.size * this.size; }
        }
        test() : int {
            b : Box(5);
            return b.area();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 25);
}

// A const method of a class cannot assign to a field.
TEST_CASE("Class: const method cannot assign to field", "[gen][const][class][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module gen_const_41;
        class C {
            public x : int;
            C() : x(0) {}
            const bad(v : int) { this.x = v; }
        }
    )SRC"));
}

// A const method of a class cannot call a mutable method on this.
TEST_CASE("Class: const method cannot call mutable method on this", "[gen][const][class][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module gen_const_42;
        class C {
            public x : int;
            C() : x(0) {}
            mut() { this.x = 1; }
            const bad() { this.mut(); }
        }
    )SRC"));
}

// A const method of a class can call another const method on this.
TEST_CASE("Class: const method can call another const method", "[gen][const][class]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_43;
        class C {
            public x : int;
            C() : x(5) {}
            const inner() : int { return this.x; }
            const outer() : int { return this.inner() + 1; }
        }
        test() : int {
            c : C;
            return c.outer();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 6);
}

// A mutable method cannot be called on a const local class variable.
TEST_CASE("Class: mutable method on const local variable rejected", "[gen][const][class][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module gen_const_44;
        class C {
            public x : int;
            C() : x(0) {}
            inc() { this.x = this.x + 1; }
        }
        test() {
            const c : C;
            c.inc();
        }
    )SRC"));
}

// A const method can be called on a const local class variable.
TEST_CASE("Class: const method on const local variable allowed", "[gen][const][class]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_45;
        class C {
            public x : int;
            C() : x(7) {}
            const get() : int { return this.x; }
        }
        test() : int {
            const c : C;
            return c.get();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 7);
}

// A mutable method cannot be called on a const reference parameter to a class.
TEST_CASE("Class: mutable method on const ref parameter rejected", "[gen][const][class][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module gen_const_46;
        class C {
            public x : int;
            C() : x(0) {}
            inc() { this.x = this.x + 1; }
        }
        test(c : const C&) { c.inc(); }
    )SRC"));
}

// A const method can be called on a const reference parameter.
TEST_CASE("Class: const method on const ref parameter allowed", "[gen][const][class]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_47;
        class C {
            public x : int;
            C() : x(9) {}
            const get() : int { return this.x; }
        }
        call(c : const C&) : int { return c.get(); }
        test() : int {
            c : C;
            return call(c);
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 9);
}

// =============================================================================
// CONST/MUTABLE OVERLOAD RESOLUTION — CLASS
// =============================================================================

// On a mutable object, the mutable overload is preferred over the const overload.
TEST_CASE("Class: mutable overload preferred on mutable object", "[gen][const][class][overload]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_48;
        class C {
            public x : int;
            C() : x(5) {}
            get() : int { return this.x; }
            const get() : int { return this.x + 100; }
        }
        test() : int {
            c : C;
            return c.get();
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 5);   // mutable overload: x = 5 (not 105)
}

// On a const object, the const overload is selected.
TEST_CASE("Class: const overload selected on const object", "[gen][const][class][overload]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_49;
        class C {
            public x : int;
            C() : x(5) {}
            get() : int { return this.x; }
            const get() : int { return this.x + 100; }
        }
        test() : int {
            const c : C;
            return c.get();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 105);   // const overload: x + 100 = 105
}

// =============================================================================
// CONST + VIRTUAL DISPATCH — CLASS
// =============================================================================

// A const method is virtual in a class and dispatches correctly.
TEST_CASE("Class: const method is virtual and dispatches correctly", "[gen][const][class][virtual]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_50;
        class Base {
            public x : int;
            Base() : x(1) {}
            const get() : int { return this.x; }
        }
        class Derived : public Base {
            Derived() {}
            const get() : int { return this.x + 10; }
        }
        call(b : const Base&) : int { return b.get(); }
        test() : int {
            d : Derived;
            return call(d);
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 11);   // virtual dispatch → Derived::get → 1 + 10 = 11
}

// A mutable method in Derived does NOT override the const method in Base:
// they are distinct vtable slots (different this-constness = different signature).
TEST_CASE("Class: mutable method does not override const base method", "[gen][const][class][virtual]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_51;
        class Base {
            public x : int;
            Base() : x(1) {}
            const get() : int { return this.x; }
        }
        class Derived : public Base {
            Derived() {}
            get() : int { return this.x + 10; }
        }
        call_const(b : const Base&) : int { return b.get(); }
        test_const_path() : int {
            d : Derived;
            return call_const(d);
        }
        test_mutable_path() : int {
            d : Derived;
            return d.get();
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto fn_const  = jit->lookup_symbol<int(*)()>("test_const_path");
    auto fn_mutable = jit->lookup_symbol<int(*)()>("test_mutable_path");
    REQUIRE(fn_const); REQUIRE(fn_mutable);
    // const path → Base::get (not overridden by Derived::get which is mutable) → 1
    CHECK(fn_const()   == 1);
    // mutable path → Derived::get → 1 + 10 = 11
    CHECK(fn_mutable() == 11);
}

// =============================================================================
// CONST + INHERITANCE — CLASS
// =============================================================================

// Derived const method can call base const method.
TEST_CASE("Class: derived const method can call base const method", "[gen][const][class][inheritance]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_52;
        class B {
            public x : int;
            B() : x(3) {}
            const get() : int { return this.x; }
        }
        class D : public B {
            D() {}
            const get2() : int { return this.get() * 2; }
        }
        test() : int {
            d : D;
            return d.get2();
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 6);   // get() = 3, get2() = 3 * 2 = 6
}

// Derived const method cannot call base mutable method.
TEST_CASE("Class: derived const method cannot call base mutable method", "[gen][const][class][inheritance][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module gen_const_53;
        class B {
            public x : int;
            B() : x(0) {}
            mut() { this.x = 1; }
        }
        class D : public B {
            D() {}
            const bad() { this.mut(); }
        }
    )SRC"));
}

// =============================================================================
// CONST + POINTER-RETURNING OVERLOAD, ACCESSED VIA POINTER-DEREFERENCE (regression)
// =============================================================================

// Regression test for a compiler bug found while implementing HashSet<T> (see
// libk/libk/src/set.k): a member field declared as a pointer-to-const container
// (e.g. 'const Vector<T>*') forces overload resolution to select the 'const'
// overload of a method that returns a reference to the element type ('const T&').
// When T is itself a pointer-like type, initializing a local variable from that
// call (through '->', i.e. pointer-dereference call syntax) must still emit the
// extra dereference that turns a "reference-to-pointer" return value into the
// actual pointer value. The check gating that dereference used to look at the
// referenced type via type::is_any_indirection() without unwrapping a leading
// 'const' qualifier, so it silently skipped the dereference whenever the const
// overload's 'const T&' return type was picked -- corrupting the resulting
// pointer (it held the address of the storage slot instead of its contents).
// Fixed in gen_statements.cpp's visit_variable_statement() by unwrapping const
// via type::remove_const() before the is_any_indirection() check.
TEST_CASE("Const pointer-to-container field: get() returning const T& where T is a pointer, called via '->'",
          "[gen][const][pointer][regression]") {
    auto jit = gen_jit(R"SRC(
        module gen_const_54;

        struct Box {
            v : int = 0;
        }

        class Reader {
            private:
            _items : const Vector<Box*>*;

            public:
            Reader(items : const Vector<Box*>&) {
                _items = &items;
            }

            readFirst() : int {
                p : Box* = _items->get(0);
                return p->v;
            }
        }

        test() : int {
            vec : Vector<Box*>;
            b : Box! = new Box();
            b.v = 42;
            raw : Box* = b;
            vec.append(raw);

            r : Reader! = new Reader(vec);
            return r->readFirst();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);
}

TEST_CASE("Readonly reference fields forward their referent through const holders",
          "[gen][const][reference-field][readonly-forward][regression]") {
    auto jit = gen_jit(R"SRC(
        module k;
        struct Item {
            public value : int = 0;
            const peek() : int { return value; }
        }
        struct Wrapper {
            public target : Item&;
            Wrapper(item : Item&) : target(item) {}
        }
        readOnly(item : const Item&) : int { return item.peek(); }
        direct(box : const Wrapper&) : int { return box.target.peek(); }
        forward(box : const Wrapper&) : int { return readOnly(box.target); }
        test() : int {
            item : Item;
            item.value = 5;
            box : Wrapper(item);
            first : int = direct(box) * 10 + forward(box);
            item.value = 9;
            return first + direct(box) + forward(box);
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 73);
}

TEST_CASE("Member access through a pointer or link to const keeps fields readonly",
          "[gen][const][error][readonly-forward][regression]") {
    std::string_view source;
    SECTION("pointer to const") {
        source = R"SRC(
            module k;
            struct Pair { public first : int = 1; public second : int = 2; }
            write(value : const Pair*) { value->first = 5; }
        )SRC";
    }
    SECTION("link to const") {
        source = R"SRC(
            module k;
            struct Pair { public first : int = 1; public second : int = 2; }
            write(value : const Pair+) { value->second = 5; }
        )SRC";
    }
    REQUIRE_THROWS_AS(gen_jit_throws(source, false, false), k::log::compiler_error);
}

TEST_CASE("Member access through a pointer to const reads fields",
          "[gen][const][readonly-forward][regression]") {
    auto jit = gen_jit(R"SRC(
        module k;
        struct Pair { public first : int = 1; public second : int = 2; }
        sum(value : const Pair*) : int { return value->first + value->second; }
        test() : int {
            pair : Pair;
            return sum(&pair);
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 3);
}

namespace {

void require_fixed_array_error(std::string_view source, unsigned int expected) {
    try {
        gen_jit_throws(source);
        FAIL("Expected a compiler error");
    } catch (const k::log::compiler_error& error) {
        CHECK(error.get_diagnostic().code == expected);
    }
}

}

TEST_CASE("Readonly fixed array references bind members and direct arrays",
          "[gen][const][readonly-fixed-array-binding]") {
    auto jit = gen_jit(R"SRC(
        module readonly_fixed_array_binding;

        struct Item {
            value : int;
            Item(value : int) : value(value) {}
        }
        struct Box {
            values : Item[2]{Item(11), Item(13)};
            Box() {}
        }
        alias FrozenInts : const int[2];
        alias WholeInts : int[2];
        alias PointerSlot : int*;
        alias FrozenPointerSlot : const PointerSlot;
        alias OwnerSlot : int!;
        alias FrozenOwnerSlot : const OwnerSlot;
        struct PointerBox { values : PointerSlot[2]; }
        struct OwnerBox { values : OwnerSlot[2]; }

        sum(values : const Item[2]&) : int {
            return values[0].value + values[1].value;
        }
        fromMember(box : const Box&) : int { return sum(box.values); }
        memberReference(box : const Box&) : const Item[2]& { return box.values; }
        sumInts(values : FrozenInts&) : int { return values[0] + values[1]; }
        outerReference(values : const int[2]&) : const WholeInts& { return values; }
        pointerSlots(box : const PointerBox&) : FrozenPointerSlot[2]& { return box.values; }
        ownerSlots(box : const OwnerBox&) : FrozenOwnerSlot[2]& { return box.values; }
        pick(values : int[2]&) : int { return 100; }
        pick(values : const int[2]&) : int { return 200; }

        test() : int {
            box : Box;
            mutableValues : Item[2]{Item(2), Item(3)};
            mutableInts : int[2]{6, 7};
            const frozenValues : int[2]{4, 5};
            return fromMember(box) + sum(memberReference(box))
                 + sum(mutableValues) + sumInts(frozenValues)
                 + sumInts(outerReference(frozenValues))
                 + pick(mutableInts) + pick(frozenValues);
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 371);
}

TEST_CASE("Readonly fixed array references require matching extent and element type",
          "[gen][const][readonly-fixed-array-binding][error]") {
    SECTION("different extent") {
        require_fixed_array_error(R"SRC(
            module readonly_fixed_array_extent;
            struct Box { values : int[2]; }
            read(values : const int[3]&) {}
            test(box : const Box&) { read(box.values); }
        )SRC", static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_NO_MATCH));
        require_fixed_array_error(R"SRC(
            module readonly_fixed_array_return_extent;
            struct Box { values : int[2]; }
            test(box : const Box&) : const int[3]& { return box.values; }
        )SRC", static_cast<unsigned int>(k::diag::statement_diag::ERR_RETURN_TYPE_MISMATCH));
    }
    SECTION("different nominal element") {
        require_fixed_array_error(R"SRC(
            module readonly_fixed_array_nominal;
            struct First { value : int; }
            struct Second { value : int; }
            struct Box { values : First[2]; }
            read(values : const Second[2]&) {}
            test(box : const Box&) { read(box.values); }
        )SRC", static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_NO_MATCH));
        require_fixed_array_error(R"SRC(
            module readonly_fixed_array_return_nominal;
            struct First { value : int; }
            struct Second { value : int; }
            struct Box { values : First[2]; }
            test(box : const Box&) : const Second[2]& { return box.values; }
        )SRC", static_cast<unsigned int>(k::diag::statement_diag::ERR_RETURN_TYPE_MISMATCH));
    }
}

TEST_CASE("Readonly fixed array references cannot expose writable elements",
          "[gen][const][readonly-fixed-array-binding][error]") {
    SECTION("return a readonly member as writable") {
        require_fixed_array_error(R"SRC(
            module readonly_fixed_array_return_mutable;
            struct Box { values : int[2]; }
            test(box : const Box&) : int[2]& { return box.values; }
        )SRC", static_cast<unsigned int>(k::diag::statement_diag::ERR_RETURN_TYPE_MISMATCH));
    }
    SECTION("pass readonly elements to a writable parameter") {
        require_fixed_array_error(R"SRC(
            module readonly_fixed_array_argument_mutable;
            mutate(values : int[2]&) { values[0] = 7; }
            test(values : const int[2]&) { mutate(values); }
        )SRC", static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_NO_MATCH));
    }
    SECTION("write through a readonly reference") {
        require_fixed_array_error(R"SRC(
            module readonly_fixed_array_write;
            test(values : const int[2]&) { values[0] = 7; }
        )SRC", static_cast<unsigned int>(k::diag::operator_diag::ERR_OVERLOAD_CALL_NO_MATCH));
    }
}

TEST_CASE("Readonly fixed array references retain nested addresser qualifiers",
          "[gen][const][readonly-fixed-array-binding][error]") {
    SECTION("pointer referent") {
        require_fixed_array_error(R"SRC(
            module readonly_fixed_array_pointer_qualifiers;
            alias ConstPointee : const int*;
            alias ConstPointeeSlot : const ConstPointee;
            struct Box { values : int*[2]; }
            test(box : const Box&) : ConstPointeeSlot[2]& { return box.values; }
        )SRC", static_cast<unsigned int>(k::diag::statement_diag::ERR_RETURN_TYPE_MISMATCH));
    }
    SECTION("owner referent") {
        require_fixed_array_error(R"SRC(
            module readonly_fixed_array_owner_qualifiers;
            alias ConstPointee : const int!;
            alias ConstPointeeSlot : const ConstPointee;
            struct Box { values : int![2]; }
            test(box : const Box&) : ConstPointeeSlot[2]& { return box.values; }
        )SRC", static_cast<unsigned int>(k::diag::statement_diag::ERR_RETURN_TYPE_MISMATCH));
    }
}

namespace {

void require_readonly_dereference_error(std::string_view source, unsigned int expected) {
    try {
        gen_jit_throws(source);
        FAIL("Expected a compiler error");
    } catch (const k::log::compiler_error& error) {
        CHECK(error.get_diagnostic().code == expected);
    }
}

}

TEST_CASE("Readonly owner slot dereference aliases its fixed array without consuming it",
          "[gen][const][readonly-addressor-dereference]") {
    auto jit = gen_jit(R"SRC(
        module readonly_owner_array_dereference;
        drops : int = 0;
        struct HeapOwner {
            values : int[2]!;
            HeapOwner() : values(new int[2]{3, 4}) {}
            ~HeapOwner() { ++drops; }
        }
        select(owner : const HeapOwner&) : const int[2]& { return *owner.values; }
        read(values : const int[2]&) : int {
            if (values.size != 2u) return -1;
            return values[0] * 10 + values[1];
        }
        setFirst(values : int[2]&) { values[0] = 8; }
        mutateReferent(owner : const HeapOwner&) { setFirst(*owner.values); }
        test() : int {
            drops = 0;
            result : int = 0;
            {
                owner : HeapOwner;
                if (read(select(owner)) != 34 || drops != 0) return 0;
                mutateReferent(owner);
                if (read(select(owner)) != 84 || read(*owner.values) != 84 || drops != 0) return 0;
                result = 1;
            }
            return result == 1 && drops == 1 ? 1 : 0;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 1);
}

TEST_CASE("Readonly observer slots dereference their original referents",
          "[gen][const][readonly-addressor-dereference]") {
    auto jit = gen_jit(R"SRC(
        module readonly_observer_dereference;
        struct Observers {
            pointer : int*;
            link : int+;
            view : int?;
            Observers(addr : int+) : pointer(addr), link(addr), view(addr) {}
        }
        read(value : const Observers&) : int {
            return *value.pointer + *value.link + *value.view;
        }
        write(value : const Observers&) { *value.pointer = 7; }
        test() : int {
            number : int = 3;
            observers : Observers(&number);
            if (read(observers) != 9) return 0;
            write(observers);
            return number == 7 && read(observers) == 21 && *observers.pointer == 7 ? 1 : 0;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 1);
}

TEST_CASE("Readonly addresser dereference retains referent const and array extent",
          "[gen][const][readonly-addressor-dereference][error]") {
    SECTION("owner of const") {
        require_readonly_dereference_error(R"SRC(
            module readonly_owner_const_referent;
            struct Box { value : const int!; }
            test(box : const Box&) { *box.value = 7; }
        )SRC", static_cast<unsigned int>(k::diag::operator_diag::ERR_OVERLOAD_CALL_NO_MATCH));
    }
    SECTION("pointer to const") {
        require_readonly_dereference_error(R"SRC(
            module readonly_pointer_const_referent;
            struct Box { value : const int*; }
            test(box : const Box&) { *box.value = 7; }
        )SRC", static_cast<unsigned int>(k::diag::operator_diag::ERR_OVERLOAD_CALL_NO_MATCH));
    }
    SECTION("fixed array extent") {
        require_readonly_dereference_error(R"SRC(
            module readonly_owner_array_extent;
            struct Box { values : int[2]!; }
            test(box : const Box&) : const int[3]& { return *box.values; }
        )SRC", static_cast<unsigned int>(k::diag::statement_diag::ERR_RETURN_TYPE_MISMATCH));
    }
}

TEST_CASE("Observing a readonly owner slot does not permit changing or draining it",
          "[gen][const][readonly-addressor-dereference][error]") {
    SECTION("reassign") {
        require_readonly_dereference_error(R"SRC(
            module readonly_owner_slot_reassign;
            struct Box { value : int!; }
            test(box : const Box&) {
                observed : int = *box.value;
                box.value = null;
            }
        )SRC", static_cast<unsigned int>(k::diag::operator_diag::ERR_OVERLOAD_CALL_NO_MATCH));
    }
    SECTION("drain") {
        require_readonly_dereference_error(R"SRC(
            module readonly_owner_slot_drain;
            struct Box { value : int!; }
            test(box : const Box&) {
                observed : int = *box.value;
                moved : int! = #box.value;
            }
        )SRC", static_cast<unsigned int>(k::diag::operator_diag::ERR_PM_EXPR_NOT_MEMBER_PTR));
    }
}
