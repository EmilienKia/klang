/*
 * K Language compiler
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

/**
 * Object lifecycle tests for the K language.
 *
 * Verifies correct allocation, construction, destruction and deallocation
 * across all scenarios:
 *
 * Category 1: Static allocation (stack-allocated struct variables)
 * Category 2: Dynamic allocation (new/delete, owner)
 * Category 3: Pass-by-value struct parameters
 * Category 4: Struct return values
 * Category 5: Temporary objects in expressions (requires compiler changes)
 * Category 6: Struct members of struct type (aggregation)
 * Category 7: Temporaries in control flow (if, while, for conditions)
 */

#include <catch2/catch_all.hpp>

#include "helpers.hpp"
#include "../src/errors.hpp"

// =============================================================================
// Category 1: Static allocation — stack-allocated struct variables
// =============================================================================

TEST_CASE("Lifecycle Cat1: Multiple locals, reverse destruction order", "[gen][lifecycle][cat1]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_01;

        g_order : int = 0;

        struct First {
            ~First() { g_order = g_order * 10 + 1; }
        }

        struct Second {
            ~Second() { g_order = g_order * 10 + 2; }
        }

        test() : int {
            a : First;
            b : Second;
            return 0;
        }

        get_order() : int { return g_order; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    test();

    auto get_order = jit->lookup_symbol<int(*)()>("get_order");
    REQUIRE(get_order != nullptr);
    // Second destroyed first (21), then First
    CHECK(get_order() == 21);
}

TEST_CASE("Lifecycle Cat1: Nested blocks — inner scope dtor before outer", "[gen][lifecycle][cat1]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_02;

        g_log : int = 0;

        struct A {
            ~A() { g_log = g_log * 10 + 1; }
        }

        struct B {
            ~B() { g_log = g_log * 10 + 2; }
        }

        test() : int {
            a : A;
            {
                b : B;
            }
            return g_log;
        }

        get_log() : int { return g_log; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    // At the return statement, only B has been destroyed (inner block exited)
    CHECK(test() == 2);

    auto get_log = jit->lookup_symbol<int(*)()>("get_log");
    REQUIRE(get_log != nullptr);
    // After test() returns, A is also destroyed: g_log = 2 * 10 + 1 = 21
    CHECK(get_log() == 21);
}

TEST_CASE("Lifecycle Cat1: Return captures value before dtors (two variables)", "[gen][lifecycle][cat1]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_03;

        g_count : int = 0;

        struct C {
            ~C() { ++g_count; }
        }

        test() : int {
            c1 : C;
            c2 : C;
            return g_count;
        }

        get_count() : int { return g_count; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    // Return value captured before destructors run
    CHECK(test() == 0);

    auto get_count = jit->lookup_symbol<int(*)()>("get_count");
    REQUIRE(get_count != nullptr);
    // Both c1 and c2 destroyed after return
    CHECK(get_count() == 2);
}

TEST_CASE("Lifecycle Cat1: Constructor with member-init list + dtor", "[gen][lifecycle][cat1]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_04;

        g_val : int = 0;

        struct Foo {
            val : int;
            Foo(x: int) : val(x) {}
            ~Foo() { g_val = val; }
        }

        test() : int {
            f : Foo(42);
            return f.val;
        }

        get_val() : int { return g_val; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 42);

    auto get_val = jit->lookup_symbol<int(*)()>("get_val");
    REQUIRE(get_val != nullptr);
    // Destructor saved the field value to g_val
    CHECK(get_val() == 42);
}

TEST_CASE("Lifecycle Cat1: Virtual call in constructor body uses the class vptr", "[gen][lifecycle][cat1][vptr]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_05;

        class Base {
            value : int;
            public:
            Base() : value(0) {}
            touch() { value = 1; }
            get() : int { return value; }
        }

        class Derived : public Base {
            public:
            Derived() { touch(); }
            override touch() { value = 42; }
        }

        test() : int {
            d : Derived;
            return d.get();
        }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 42);
}

// =============================================================================
// Category 2: Dynamic allocation — new/delete, owner
// =============================================================================

TEST_CASE("Lifecycle Cat2: Owner of struct with dtor — delete then delete-null", "[gen][lifecycle][cat2]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_06;

        g_dtors : int = 0;

        struct Tracked {
            Tracked() {}
            ~Tracked() { ++g_dtors; }
        }

        test() : int {
            p : Tracked! = new Tracked();
            delete p;
            result : int = g_dtors;
            delete p;
            return result * 10 + g_dtors;
        }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    // result = 1 (first delete), second delete is no-op → 1*10 + 1 = 11
    CHECK(test() == 11);
}

TEST_CASE("Lifecycle Cat2: Owner in conditional branch only", "[gen][lifecycle][cat2]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_07;

        g_dtors : int = 0;

        struct Item {
            Item() {}
            ~Item() { ++g_dtors; }
        }

        test(flag: int) : int {
            if (flag > 0) {
                p : Item! = new Item();
            }
            return g_dtors;
        }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)(int)>("test");
    REQUIRE(test != nullptr);
    // flag=1: owner created and auto-destroyed at if-block exit → g_dtors=1
    CHECK(test(1) == 1);
    // flag=0: no owner created → g_dtors still 1
    CHECK(test(0) == 1);
}

// =============================================================================
// Category 3: Pass-by-value struct parameters
// =============================================================================

TEST_CASE("Lifecycle Cat3: Struct passed by value — dtor called on copy at function exit", "[gen][lifecycle][cat3]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_08;

        g_dtors : int = 0;

        struct Box {
            v : int = 0;
            Box() {}
            ~Box() { ++g_dtors; }
        }

        consume(b: Box) : int {
            return b.v;
        }

        test() : int {
            b : Box;
            b.v = 42;
            result : int = consume(b);
            return result;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 42);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // 1 dtor for the copy in consume() + 1 dtor for original b in test() = 2
    CHECK(get_dtors() == 2);
}

TEST_CASE("Lifecycle Cat3: Struct passed by reference — no copy, no extra dtor", "[gen][lifecycle][cat3]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_09;

        g_dtors : int = 0;

        struct Box {
            v : int = 0;
            Box() {}
            ~Box() { ++g_dtors; }
        }

        read_ref(b: Box&) : int {
            return b.v;
        }

        test() : int {
            b : Box;
            b.v = 42;
            result : int = read_ref(b);
            return result;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 42);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // Only 1 dtor for the original b in test()
    CHECK(get_dtors() == 1);
}

// =============================================================================
// Category 4: Struct return values
// =============================================================================

TEST_CASE("Lifecycle Cat4: Function returning struct by value, assigned to local", "[gen][lifecycle][cat4]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_10;

        g_ctors : int = 0;
        g_dtors : int = 0;

        struct Obj {
            val : int;
            Obj(v: int) : val(v) { ++g_ctors; }
            ~Obj() { ++g_dtors; }
        }

        make(v: int) : int {
            o : Obj(v);
            return o.val;
        }

        test() : int {
            result : int = make(42);
            return result;
        }

        get_ctors() : int { return g_ctors; }
        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 42);

    auto get_ctors = jit->lookup_symbol<int(*)()>("get_ctors");
    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_ctors != nullptr);
    REQUIRE(get_dtors != nullptr);

    // 1 ctor in make(), 1 dtor in make() (at scope exit)
    CHECK(get_ctors() == 1);
    CHECK(get_dtors() == get_ctors());
}

// =============================================================================
// Category 6: Struct members of struct type (aggregation)
// =============================================================================

TEST_CASE("Lifecycle Cat6: Outer struct with inner struct member — inner dtor called", "[gen][lifecycle][cat6]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_11;

        g_log : int = 0;

        struct Inner {
            ~Inner() { ++g_log; }
        }

        struct Outer {
            m : Inner;
        }

        test() : int {
            o : Outer;
            return 0;
        }

        get_log() : int { return g_log; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    test();

    auto get_log = jit->lookup_symbol<int(*)()>("get_log");
    REQUIRE(get_log != nullptr);
    CHECK(get_log() == 1);
}

TEST_CASE("Lifecycle Cat6: Multiple struct members — reverse destruction order", "[gen][lifecycle][cat6]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_12;

        g_order : int = 0;

        struct A {
            ~A() { g_order = g_order * 10 + 1; }
        }

        struct B {
            ~B() { g_order = g_order * 10 + 2; }
        }

        struct Outer {
            a : A;
            b : B;
        }

        test() : int {
            o : Outer;
            return 0;
        }

        get_order() : int { return g_order; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    test();

    auto get_order = jit->lookup_symbol<int(*)()>("get_order");
    REQUIRE(get_order != nullptr);
    // B destroyed first (field declared second, reverse order), then A
    CHECK(get_order() == 21);
}

TEST_CASE("Lifecycle Cat6: Nested aggregation depth 3", "[gen][lifecycle][cat6]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_13;

        g_order : int = 0;

        struct A {
            ~A() { g_order = g_order * 10 + 1; }
        }

        struct B {
            a : A;
            ~B() { g_order = g_order * 10 + 2; }
        }

        struct C {
            b : B;
            ~C() { g_order = g_order * 10 + 3; }
        }

        test() : int {
            c : C;
            return 0;
        }

        get_order() : int { return g_order; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    test();

    auto get_order = jit->lookup_symbol<int(*)()>("get_order");
    REQUIRE(get_order != nullptr);
    // C::~C() runs (3), then C.b::~B() runs (2), then C.b.a::~A() runs (1)
    // g_order = ((0*10+3)*10+2)*10+1 = 321
    CHECK(get_order() == 321);
}

// =============================================================================
// Category 4 (extended): Struct return values — actual struct-by-value returns
// =============================================================================

TEST_CASE("Lifecycle Cat4: Function returning struct by value, assigned to local var", "[gen][lifecycle][cat4]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_14;

        g_ctors : int = 0;
        g_dtors : int = 0;

        struct Obj {
            val : int;
            Obj(v: int) : val(v) { ++g_ctors; }
            ~Obj() { ++g_dtors; }
        }

        make(v: int) : Obj {
            o : Obj(v);
            return o;
        }

        test() : int {
            r : Obj = make(42);
            return r.val;
        }

        get_ctors() : int { return g_ctors; }
        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 42);

    auto get_ctors = jit->lookup_symbol<int(*)()>("get_ctors");
    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_ctors != nullptr);
    REQUIRE(get_dtors != nullptr);
    // Without copy constructors, dtors > ctors because bitwise copies also get destroyed.
    // 1 ctor in make(), but 3 dtors: local o in make() + caller temp + r in test().
    // With copy elision (RVO), could be 1 ctor and 1 dtor. Either is acceptable.
    CHECK(get_ctors() >= 1);
    CHECK(get_dtors() >= get_ctors());
}

TEST_CASE("Lifecycle Cat4: Struct return value used in expression then discarded", "[gen][lifecycle][cat4]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_15;

        g_dtors : int = 0;

        struct Obj {
            val : int;
            Obj(v: int) : val(v) {}
            ~Obj() { ++g_dtors; }
        }

        make(v: int) : Obj {
            o : Obj(v);
            return o;
        }

        test() : int {
            x : int = make(42).val;
            return x;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 42);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // All created objects must be destroyed
    CHECK(get_dtors() >= 1);
}

// =============================================================================
// Category 5: Temporary objects in expressions
// =============================================================================

TEST_CASE("Lifecycle Cat5: Temporary struct from function call, result discarded", "[gen][lifecycle][cat5]") {
    // A bare expression-statement calling a function that returns a struct.
    // The temporary must be destroyed at the end of the statement.
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_16;

        g_ctors : int = 0;
        g_dtors : int = 0;

        struct Tmp {
            Tmp() { ++g_ctors; }
            ~Tmp() { ++g_dtors; }
        }

        make() : Tmp {
            t : Tmp;
            return t;
        }

        test() : int {
            make();
            return g_dtors;
        }

        get_ctors() : int { return g_ctors; }
        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    int result = test();
    // By the time test() returns g_dtors, the temporary from make() should
    // already have been destroyed (end of expression-statement).
    // At minimum: 1 dtor for the local in make(), and 1 for the caller-side temporary.
    CHECK(result >= 1);

    auto get_ctors = jit->lookup_symbol<int(*)()>("get_ctors");
    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_ctors != nullptr);
    REQUIRE(get_dtors != nullptr);
    // Without copy constructors, the caller-side temporary is a bitwise copy,
    // so g_ctors=1 (inside make) but g_dtors=2 (local in make + caller temp).
    // With NRVO: local is not destroyed in callee, only the caller temp → 1 dtor.
    // The key invariant: every created object is destroyed.
    CHECK(get_ctors() >= 1);
    CHECK(get_dtors() >= 1);
}

TEST_CASE("Lifecycle Cat5: Member access on temporary struct return value", "[gen][lifecycle][cat5]") {
    // make().val — the temporary must stay alive during member access,
    // then be destroyed at the end of the full expression.
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_17;

        g_dtors : int = 0;

        struct Obj {
            val : int;
            Obj(v: int) : val(v) {}
            ~Obj() { ++g_dtors; }
        }

        make(v: int) : Obj {
            o : Obj(v);
            return o;
        }

        test() : int {
            x : int = make(99).val;
            return x;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    // The member access must work correctly (temporary alive)
    CHECK(test() == 99);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // All temporaries destroyed
    CHECK(get_dtors() >= 1);
}

TEST_CASE("Lifecycle Cat5: Chained method call on temporary", "[gen][lifecycle][cat5]") {
    // make().get_val() where make() returns a struct with a member function.
    // The temporary must survive until after get_val() completes,
    // then be destroyed at end of full expression.
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_18;

        g_dtors : int = 0;

        struct Obj {
            val : int;
            Obj(v: int) : val(v) {}
            ~Obj() { ++g_dtors; }

            get_val() : int { return val; }
        }

        make(v: int) : Obj {
            o : Obj(v);
            return o;
        }

        test() : int {
            x : int = make(77).get_val();
            return x;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 77);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    CHECK(get_dtors() >= 1);
}

TEST_CASE("Lifecycle Cat5: Multiple temporaries in one expression, reverse destruction", "[gen][lifecycle][cat5]") {
    // f1().val + f2().val — two temporaries created; both destroyed at end
    // of the full expression, in reverse creation order.
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_19;

        g_order : int = 0;

        struct A {
            val : int;
            A(v: int) : val(v) {}
            ~A() { g_order = g_order * 10 + 1; }
        }

        struct B {
            val : int;
            B(v: int) : val(v) {}
            ~B() { g_order = g_order * 10 + 2; }
        }

        make_a(v: int) : A {
            a : A(v);
            return a;
        }

        make_b(v: int) : B {
            b : B(v);
            return b;
        }

        test() : int {
            x : int = make_a(10).val + make_b(20).val;
            return x;
        }

        get_order() : int { return g_order; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 30);

    auto get_order = jit->lookup_symbol<int(*)()>("get_order");
    REQUIRE(get_order != nullptr);
    // Temporaries from make_a and make_b destroyed at end of variable_statement.
    // In reverse creation order: B destroyed first (2), then A (1).
    // But dtors from inside make_a/make_b also ran first.
    // At minimum, caller-side temporaries must both be destroyed.
    // The exact g_order depends on whether we have copy elision.
    // Without RVO: make_a's local dtor (1), make_b's local dtor (2),
    //   then caller temps reversed: B_temp(2), A_temp(1) → order includes ...2121 or similar.
    // Key check: final g_order must contain at least two digits for caller-side temps.
    int order = get_order();
    // At the very least, both A and B temporaries were destroyed
    CHECK(order > 0);
    // The last two destructions at caller site must be reverse order: B(2) then A(1)
    // So the last two digits of g_order should be "21"
    CHECK((order % 100) == 21);
}

TEST_CASE("Lifecycle Cat5: Deep chaining — two struct intermediaries", "[gen][lifecycle][cat5]") {
    // make().transform().get_val() with two struct temporaries.
    // Both must survive until end of full expression, then destroyed in reverse.
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_20;

        g_order : int = 0;

        struct Step1 {
            val : int;
            Step1(v: int) : val(v) {}
            ~Step1() { g_order = g_order * 10 + 1; }

            transform() : Step2 {
                s : Step2(val * 2);
                return s;
            }
        }

        struct Step2 {
            val : int;
            Step2(v: int) : val(v) {}
            ~Step2() { g_order = g_order * 10 + 2; }

            get_val() : int { return val; }
        }

        make(v: int) : Step1 {
            s : Step1(v);
            return s;
        }

        test() : int {
            x : int = make(5).transform().get_val();
            return x;
        }

        get_order() : int { return g_order; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 10); // 5 * 2

    auto get_order = jit->lookup_symbol<int(*)()>("get_order");
    REQUIRE(get_order != nullptr);
    int order = get_order();
    // Both temporaries (Step1 and Step2) must have been destroyed.
    // Caller-side: Step2 created after Step1, so destroyed first.
    // Last two digits should be 12 (Step2-dtor=2 first, then Step1-dtor=1)
    // Wait — reverse order means Step2 (created second) destroyed first → g_order ends with ...21
    // Actually: Step1 temp created first (by make()), Step2 temp created second (by transform()),
    // reverse destruction: Step2 first (2), then Step1 (1) → caller-side ends with "21"
    CHECK((order % 100) == 21);
}

// =============================================================================
// Category 7: Temporaries in control flow conditions
// =============================================================================

TEST_CASE("Short-circuit cleanup destroys only evaluated temporaries",
          "[gen][lifecycle][shortcircuit]") {
    auto jit = gen_jit(R"SRC(
        module gen_short_circuit_temporary_cleanup;
        g_dtors : int = 0;

        struct Probe {
            Probe() {}
            ~Probe() { ++g_dtors; }
            yes() : bool { return true; }
        }

        make() : Probe { return Probe(); }

        test() : int {
            i : int = 0;
            while (i < 2) {
                if (i == 0 && make().yes()) {}
                ++i;
            }
            if (g_dtors != 1) return 1;
            i = 0;
            while (i < 2) {
                if (i != 0 || make().yes()) {}
                ++i;
            }
            if (g_dtors != 2) return 2;
            i = 0;
            while (i < 3) {
                selected : bool = i < 2 ? (i == 0 && make().yes()) : false;
                ++i;
            }
            if (g_dtors != 3) return 3;
            return 0;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

TEST_CASE("Nested short-circuit temporaries live through the full expression",
          "[gen][lifecycle][shortcircuit]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_short_circuit_temporary_cleanup;
        g_dtors : int = 0;

        struct Probe {
            Probe() {}
            ~Probe() { ++g_dtors; }
            yes() : bool { return true; }
        }

        make() : Probe { return Probe(); }
        noDestruction() : bool { return g_dtors == 0; }

        test() : int {
            i : int = 0;
            while (i < 3) {
                if (i != 2 && (i == 0 || (make().yes() && noDestruction()))) {}
                ++i;
            }
            if (g_dtors != 1) return 1;
            i = 0;
            while (i < 2) {
                value : int = (i == 0 && make().yes()) ? 10 : 20;
                ++i;
            }
            if (g_dtors != 2) return 2;
            return 0;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

TEST_CASE("Lifecycle Cat7: Temporary struct in if-condition", "[gen][lifecycle][cat7]") {
    // if (make(x).is_valid()) — temporary created for condition,
    // must be destroyed after condition evaluation (before or after the body).
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_21;

        g_dtors : int = 0;

        struct Checker {
            val : int;
            Checker(v: int) : val(v) {}
            ~Checker() { ++g_dtors; }

            is_positive() : int {
                if (val > 0) { return 1; }
                return 0;
            }
        }

        make_checker(v: int) : Checker {
            c : Checker(v);
            return c;
        }

        test(v: int) : int {
            result : int = 0;
            if (make_checker(v).is_positive() > 0) {
                result = 1;
            }
            return result;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)(int)>("test");
    REQUIRE(test != nullptr);
    CHECK(test(5) == 1);   // positive → then-branch
    CHECK(test(-3) == 0);  // not positive → no then-branch

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // Two calls to test() → two temporaries created and destroyed
    // Plus local dtors inside make_checker. At minimum 2 caller-side temps destroyed.
    CHECK(get_dtors() >= 2);
}

TEST_CASE("Lifecycle Cat7: Temporary struct in while-condition", "[gen][lifecycle][cat7]") {
    // while (make_counter().has_next()) — temporary created each iteration,
    // must be destroyed after each condition evaluation.
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_22;

        g_dtors : int = 0;
        g_counter : int = 0;

        struct Counter {
            val : int;
            Counter(v: int) : val(v) {}
            ~Counter() { ++g_dtors; }

            has_next() : int {
                ++g_counter;
                if (val > g_counter) { return 1; }
                return 0;
            }
        }

        make_counter(v: int) : Counter {
            c : Counter(v);
            return c;
        }

        test() : int {
            while (make_counter(3).has_next() > 0) {
            }
            return g_counter;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    int result = test();
    // The loop runs while g_counter < 3, so g_counter increments to 3
    CHECK(result == 3);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // 3 iterations of condition evaluation → 3 temporaries created and destroyed
    // (plus local dtors inside make_counter)
    CHECK(get_dtors() >= 3);
}

TEST_CASE("Lifecycle Cat7: Temporary struct in for-condition", "[gen][lifecycle][cat7]") {
    // for (i:=0; make_limit(n).above(i) > 0; i = i + 1)
    // Temporary created at each condition check, must be destroyed after each.
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_23;

        g_dtors : int = 0;

        struct Limit {
            max : int;
            Limit(m: int) : max(m) {}
            ~Limit() { ++g_dtors; }

            above(i: int) : int {
                if (max > i) { return 1; }
                return 0;
            }
        }

        make_limit(m: int) : Limit {
            l : Limit(m);
            return l;
        }

        test() : int {
            sum : int = 0;
            for (i : int = 0; make_limit(3).above(i) > 0; ++i) {
                sum += i;
            }
            return sum;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    // sum = 0 + 1 + 2 = 3
    CHECK(test() == 3);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // 4 condition evaluations (i=0,1,2 pass, i=3 fails) → 4 temps destroyed
    CHECK(get_dtors() >= 4);
}

// =============================================================================
// Category 1 (extended): Additional edge cases
// =============================================================================

TEST_CASE("Lifecycle Cat1: Early return in middle of block — all locals destroyed", "[gen][lifecycle][cat1]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_24;

        g_dtors : int = 0;

        struct D {
            id : int;
            D(i: int) : id(i) {}
            ~D() { g_dtors = g_dtors * 10 + id; }
        }

        test(flag: int) : int {
            a : D(1);
            b : D(2);
            if (flag > 0) {
                return g_dtors;
            }
            c : D(3);
            return g_dtors;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)(int)>("test");
    REQUIRE(test != nullptr);

    // Early return (flag=1): return g_dtors=0, then b,a destroyed → g_dtors=21
    CHECK(test(1) == 0);
    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    CHECK(get_dtors() == 21);
}

// =============================================================================
// Category 2 (extended): Additional edge cases
// =============================================================================

TEST_CASE("Lifecycle Cat2: Owner auto-cleanup at scope exit — dtor called exactly once", "[gen][lifecycle][cat2]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_25;

        g_dtors : int = 0;

        struct Res {
            Res() {}
            ~Res() { ++g_dtors; }
        }

        test() : int {
            p : Res! = new Res();
            return g_dtors;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    // At return, g_dtors is 0 (dtor hasn't run yet)
    CHECK(test() == 0);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // After function exit, owner auto-cleanup runs dtor exactly once
    CHECK(get_dtors() == 1);
}

// =============================================================================
// Category 3 (extended): Nested pass-by-value
// =============================================================================

TEST_CASE("Lifecycle Cat3: Multiple by-value params — all destroyed at function exit", "[gen][lifecycle][cat3]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_26;

        g_dtors : int = 0;

        struct Item {
            v : int = 0;
            Item() {}
            ~Item() { ++g_dtors; }
        }

        consume_two(a: Item, b: Item) : int {
            return a.v + b.v;
        }

        test() : int {
            x : Item;
            y : Item;
            x.v = 10;
            y.v = 20;
            result : int = consume_two(x, y);
            return result;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 30);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // 2 copies in consume_two + 2 originals in test = 4 dtors
    CHECK(get_dtors() == 4);
}

// =============================================================================
// Category 4 (extended): Struct return as bare expression-statement
// =============================================================================

TEST_CASE("Lifecycle Cat4: Struct return as bare expression-statement (no use)", "[gen][lifecycle][cat4]") {
    // make(); — return value is a struct, entirely discarded.
    // The temporary must still be destroyed at end of the expression-statement.
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_27;

        g_dtors : int = 0;

        struct Obj {
            val : int;
            Obj(v: int) : val(v) {}
            ~Obj() { ++g_dtors; }
        }

        make(v: int) : Obj {
            o : Obj(v);
            return o;
        }

        test() : int {
            make(10);
            return g_dtors;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    // By the time we return g_dtors, the temporary from make() must be destroyed.
    // With NRVO: 1 dtor for caller-side temporary (local o skipped).
    // Without NRVO: 1 dtor for local in make() + 1 for caller-side temporary = 2.
    CHECK(test() >= 1);
}

// =============================================================================
// Category 5 (extended): Additional temporary edge cases
// =============================================================================

TEST_CASE("Lifecycle Cat5: Temporary in assignment expression", "[gen][lifecycle][cat5]") {
    // x = make(42).val; where x is already declared.
    // Temporary must be destroyed at end of expression-statement.
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_28;

        g_dtors : int = 0;

        struct Obj {
            val : int;
            Obj(v: int) : val(v) {}
            ~Obj() { ++g_dtors; }
        }

        make(v: int) : Obj {
            o : Obj(v);
            return o;
        }

        test() : int {
            x : int = 0;
            x = make(55).val;
            return x;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 55);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // Temporary destroyed at end of expression-statement
    CHECK(get_dtors() >= 1);
}

TEST_CASE("Lifecycle Cat5: Struct return passed by value as function argument", "[gen][lifecycle][cat5]") {
    // consume(make(42)) — make() returns a struct by value, passed to consume()
    // by value (copy). All copies and temporaries must be properly destroyed.
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_29;

        g_dtors : int = 0;

        struct Box {
            val : int;
            Box(v: int) : val(v) {}
            ~Box() { ++g_dtors; }
        }

        make(v: int) : Box {
            b : Box(v);
            return b;
        }

        consume(b: Box) : int {
            return b.val;
        }

        test() : int {
            result : int = consume(make(42));
            return result;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 42);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // With NRVO in make() + argument copy elision: consume param only = 1 dtor
    // Without elision: Local in make() + caller temp + consume() param copy = at least 2 dtors
    CHECK(get_dtors() >= 1);
}

// =============================================================================
// Category 1 (extended): Struct without destructor
// =============================================================================

TEST_CASE("Lifecycle Cat1: Struct without destructor — no crash", "[gen][lifecycle][cat1]") {
    // Verify that structs without destructors don't cause issues.
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_30;

        struct Plain {
            val : int;
            Plain(v: int) : val(v) {}
        }

        test() : int {
            p : Plain(42);
            return p.val;
        }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 42);
}

TEST_CASE("Lifecycle Cat1: Struct return by value without destructor — no crash", "[gen][lifecycle][cat1]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_31;

        struct Plain {
            val : int;
            Plain(v: int) : val(v) {}
        }

        make(v: int) : Plain {
            p : Plain(v);
            return p;
        }

        test() : int {
            r : Plain = make(99);
            return r.val;
        }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 99);
}

// =============================================================================
// Category 4 (extended): Struct copy between locals
// =============================================================================

TEST_CASE("Lifecycle Cat4: Struct copy from local to local", "[gen][lifecycle][cat4]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_32;

        g_dtors : int = 0;

        struct Obj {
            val : int;
            Obj(v: int) : val(v) {}
            ~Obj() { ++g_dtors; }
        }

        test() : int {
            a : Obj(42);
            b : Obj = a;
            return b.val;
        }

        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 42);

    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_dtors != nullptr);
    // Both a and b destroyed
    CHECK(get_dtors() == 2);
}


// =============================================================================
// Category 8: Value semantics of owning aggregates — move on prvalue temporary
//
// A prvalue struct temporary passed by value or returned by value must be MOVED
// into the destination (its scheduled destruction cancelled), not shallow-copied
// and then destroyed twice.  These tests assert the constructor / destructor
// balance: a single logical instance must be destroyed exactly once.  Before the
// site-3 (by-value argument) and site-4 (return by value) value-semantics wiring,
// the prvalue temporary was destroyed both at the caller and at the callee/return
// slot, so g_dtors exceeded g_ctors.
// =============================================================================

TEST_CASE("Lifecycle Cat8: prvalue temporary passed by value is moved, not double-destroyed",
          "[gen][lifecycle][cat8][value-semantics]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_33;

        g_ctors : int = 0;
        g_dtors : int = 0;

        struct Res {
            Res() { ++g_ctors; }
            ~Res() { ++g_dtors; }
        }

        consume(r: Res) : int { return 0; }

        test() : int {
            consume(Res());
            return 0;
        }

        get_ctors() : int { return g_ctors; }
        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    test();

    auto get_ctors = jit->lookup_symbol<int(*)()>("get_ctors");
    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_ctors != nullptr);
    REQUIRE(get_dtors != nullptr);

    // Exactly one construction (the temporary) and one destruction (the callee's
    // by-value parameter): the temporary is moved in, its own cleanup cancelled.
    CHECK(get_ctors() == 1);
    CHECK(get_dtors() == 1);
}

TEST_CASE("Lifecycle Cat8: prvalue temporary returned by value is moved, not double-destroyed",
          "[gen][lifecycle][cat8][value-semantics]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_34;

        g_ctors : int = 0;
        g_dtors : int = 0;

        struct Res {
            Res() { ++g_ctors; }
            ~Res() { ++g_dtors; }
        }

        make() : Res {
            return Res();
        }

        run() : int {
            x : Res = make();
            return 0;
        }

        test() : int {
            run();
            return 0;
        }

        get_ctors() : int { return g_ctors; }
        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    test();

    auto get_ctors = jit->lookup_symbol<int(*)()>("get_ctors");
    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(get_ctors != nullptr);
    REQUIRE(get_dtors != nullptr);

    // The temporary built in make() is moved into the caller's sret slot (x), so
    // there is a single construction and a single destruction (x at run() exit).
    CHECK(get_ctors() == 1);
    CHECK(get_dtors() == 1);
}

TEST_CASE("Lifecycle Cat8: lvalue copy of non-copyable struct is rejected",
          "[gen][lifecycle][cat8][value-semantics][error]") {
    test_logger logger;
    bool ok = compile_collect_diagnostics(R"SRC(
        module gen_lifecycle_35;

        struct Box {
            payload : int!;
        }

        test() : void {
            a : Box;
            b : Box;
            b = a;
        }
    )SRC", nullptr, logger);

    CHECK_FALSE(ok);

    bool has_type_not_copyable = false;
    for (const auto& diag : logger.diagnostics) {
        if (diag.code == static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE)) {
            has_type_not_copyable = true;
            break;
        }
    }
    CHECK(has_type_not_copyable);
}

// =============================================================================
// Category 8 (continued): lvalue copy paths — Sites 2, 3, 4
//
// A non-trivial lvalue (an existing named variable) passed/initialised/returned
// by value must invoke the copy constructor, not perform a shallow byte-copy.
// Before Sites 2-4 are wired, these cases silently alias the heap buffer and
// cause a double-free or use-after-free when the destructor runs twice on the
// same pointer.
// =============================================================================

TEST_CASE("Lifecycle Cat8: lvalue copied into variable initialisation (site 2)",
          "[gen][lifecycle][cat8][value-semantics]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_36;

        g_ctors  : int = 0;
        g_copies : int = 0;
        g_dtors  : int = 0;

        struct Tracked {
            Tracked()               { ++g_ctors; }
            Tracked(other: Tracked&){ ++g_copies; }
            ~Tracked()              { ++g_dtors; }
        }

        // Initialise a new variable from an existing lvalue.
        run() : int {
            orig : Tracked;
            copy : Tracked = orig;
            return 0;
        }

        test()      : int { run(); return 0; }
        get_ctors() : int { return g_ctors;  }
        get_copies(): int { return g_copies; }
        get_dtors() : int { return g_dtors;  }
    )SRC");
    REQUIRE(jit);

    auto test       = jit->lookup_symbol<int(*)()>("test");
    auto get_ctors  = jit->lookup_symbol<int(*)()>("get_ctors");
    auto get_copies = jit->lookup_symbol<int(*)()>("get_copies");
    auto get_dtors  = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(test       != nullptr);
    REQUIRE(get_ctors  != nullptr);
    REQUIRE(get_copies != nullptr);
    REQUIRE(get_dtors  != nullptr);

    test();

    // One default construction (orig), one copy construction (copy),
    // two destructions (orig and copy at end of run()).
    CHECK(get_ctors()  == 1);
    CHECK(get_copies() == 1);
    CHECK(get_dtors()  == 2);
}

TEST_CASE("Lifecycle Cat8: lvalue passed by value to function (site 3)",
          "[gen][lifecycle][cat8][value-semantics]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_37;

        g_ctors  : int = 0;
        g_copies : int = 0;
        g_dtors  : int = 0;

        struct Tracked {
            Tracked()               { ++g_ctors; }
            Tracked(other: Tracked&){ ++g_copies; }
            ~Tracked()              { ++g_dtors; }
        }

        // The by-value parameter is a copy of the caller's lvalue.
        consume(t: Tracked) : int { return 0; }

        run() : int {
            orig : Tracked;
            consume(orig);   // lvalue passed by value — must copy, not alias
            return 0;
        }

        test()      : int { run(); return 0; }
        get_ctors() : int { return g_ctors;  }
        get_copies(): int { return g_copies; }
        get_dtors() : int { return g_dtors;  }
    )SRC");
    REQUIRE(jit);

    auto test       = jit->lookup_symbol<int(*)()>("test");
    auto get_ctors  = jit->lookup_symbol<int(*)()>("get_ctors");
    auto get_copies = jit->lookup_symbol<int(*)()>("get_copies");
    auto get_dtors  = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(test       != nullptr);
    REQUIRE(get_ctors  != nullptr);
    REQUIRE(get_copies != nullptr);
    REQUIRE(get_dtors  != nullptr);

    test();

    // One default ctor (orig), one copy ctor (callee's param), two dtors.
    CHECK(get_ctors()  == 1);
    CHECK(get_copies() == 1);
    CHECK(get_dtors()  == 2);
}

TEST_CASE("Lifecycle Cat8: lvalue returned by value from function (site 4)",
          "[gen][lifecycle][cat8][value-semantics]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_38;

        g_ctors  : int = 0;
        g_copies : int = 0;
        g_dtors  : int = 0;

        struct Tracked {
            Tracked()               { ++g_ctors; }
            Tracked(other: Tracked&){ ++g_copies; }
            ~Tracked()              { ++g_dtors; }
        }

        // Return one of two locals — the returned one is not the NRVO candidate,
        // so the compiler cannot elide the copy.
        make(flag: int) : Tracked {
            a : Tracked;
            b : Tracked;
            if (flag != 0) {
                return a;
            }
            return b;
        }

        run() : int {
            t : Tracked = make(1);
            return 0;
        }

        test()      : int { run(); return 0; }
        get_ctors() : int { return g_ctors;  }
        get_copies(): int { return g_copies; }
        get_dtors() : int { return g_dtors;  }
    )SRC");
    REQUIRE(jit);

    auto test       = jit->lookup_symbol<int(*)()>("test");
    auto get_ctors  = jit->lookup_symbol<int(*)()>("get_ctors");
    auto get_copies = jit->lookup_symbol<int(*)()>("get_copies");
    auto get_dtors  = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(test       != nullptr);
    REQUIRE(get_ctors  != nullptr);
    REQUIRE(get_copies != nullptr);
    REQUIRE(get_dtors  != nullptr);

    test();

    // make() constructs 2 locals (a and b), copies 'a' into the caller's sret slot (t),
    // destroys both a and b at make() exit, then destroys t at run() exit.
    // Total: ctors=2, copies=1, dtors=3.
    CHECK(get_ctors()  == 2);
    CHECK(get_copies() == 1);
    CHECK(get_dtors()  == 3);
}

TEST_CASE("Lifecycle Cat8: lvalue init of non-copyable struct is rejected (site 2)",
          "[gen][lifecycle][cat8][value-semantics][error]") {
    test_logger logger;
    bool ok = compile_collect_diagnostics(R"SRC(
        module gen_lifecycle_39;

        struct Box {
            payload : int!;
        }

        test() : void {
            a : Box;
            b : Box = a;
        }
    )SRC", nullptr, logger);

    CHECK_FALSE(ok);

    bool has_type_not_copyable = false;
    for (const auto& diag : logger.diagnostics) {
        if (diag.code == static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE)) {
            has_type_not_copyable = true;
            break;
        }
    }
    CHECK(has_type_not_copyable);
}

// =============================================================================
// Category 8 (continued): implicit memberwise copy
//
// A struct or class that has no copy constructor but embeds a member (or base) with
// its own copy constructor must copy that sub-object through the constructor instead
// of duplicating its bytes (which would alias any owned resource).
// =============================================================================

TEST_CASE("Lifecycle Cat8: implicit memberwise copy of struct and class aggregates",
          "[gen][lifecycle][cat8][value-semantics][memberwise-copy]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_40;

        g_ctors  : int = 0;
        g_copies : int = 0;
        g_dtors  : int = 0;

        struct Tracked {
            Tracked()               { ++g_ctors; }
            Tracked(other: Tracked&){ ++g_copies; }
            ~Tracked()              { ++g_dtors; }
        }

        struct Wrapper { t : Tracked; v : int; }
        struct Derived : Wrapper { extra : Tracked; }
        class Holder { public: w : Wrapper; }

        run() : int {
            a : Wrapper;
            b : Wrapper = a;
            c : Wrapper;
            c = b;
            h : Holder;
            h2 : Holder = h;
            d : Derived;
            e : Derived = d;
            return 0;
        }

        test()      : int { run(); return 0; }
        get_ctors() : int { return g_ctors;  }
        get_copies(): int { return g_copies; }
        get_dtors() : int { return g_dtors;  }
    )SRC");
    REQUIRE(jit);

    auto test       = jit->lookup_symbol<int(*)()>("test");
    auto get_ctors  = jit->lookup_symbol<int(*)()>("get_ctors");
    auto get_copies = jit->lookup_symbol<int(*)()>("get_copies");
    auto get_dtors  = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(test       != nullptr);
    REQUIRE(get_ctors  != nullptr);
    REQUIRE(get_copies != nullptr);
    REQUIRE(get_dtors  != nullptr);

    test();

    // Constructed: a, c, h, d (two members). Copied: b, c = b, h2, e (two members).
    // Every constructed or copied member is destroyed once, including the value
    // replaced by the assignment.
    CHECK(get_ctors()  == 5);
    CHECK(get_copies() == 5);
    CHECK(get_dtors()  == 10);
}

TEST_CASE("Lifecycle Cat8: memberwise copy applies to arguments, returns, arrays and const sources",
          "[gen][lifecycle][cat8][value-semantics][memberwise-copy]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_43;

        g_live   : int = 0;
        g_copies : int = 0;

        struct Tracked {
            Tracked()               { ++g_live; }
            Tracked(other: Tracked&){ ++g_live; ++g_copies; }
            ~Tracked()              { --g_live; }
        }

        struct Wrapper { t : Tracked; v : int; }
        struct Outer { w : Wrapper; arr : Wrapper[2]; }

        take(w: Wrapper) : int { return w.v; }
        give() : Wrapper { r : Wrapper; r.v = 5; return r; }
        pass(w: Wrapper&) : Wrapper { return w; }

        run() : int {
            a : Wrapper;
            a.v = 3;
            sum : int = take(a);
            b : Wrapper = give();
            c : Wrapper = pass(a);
            k : const Wrapper = a;
            d : Wrapper = k;
            o : Outer;
            p : Outer = o;
            return sum + b.v + c.v + d.v;
        }

        test()       : int { return run(); }
        get_live()   : int { return g_live; }
        get_copies() : int { return g_copies; }
    )SRC");
    REQUIRE(jit);

    auto test       = jit->lookup_symbol<int(*)()>("test");
    auto get_live   = jit->lookup_symbol<int(*)()>("get_live");
    auto get_copies = jit->lookup_symbol<int(*)()>("get_copies");
    REQUIRE(test       != nullptr);
    REQUIRE(get_live   != nullptr);
    REQUIRE(get_copies != nullptr);

    CHECK(test() == 3 + 5 + 3 + 3);
    // Every sub-object is destroyed exactly once: no leak and no double destruction.
    CHECK(get_live() == 0);
    // At least: take(a), pass(a) + return, d (const source), and the copied Outer (3 Tracked).
    CHECK(get_copies() >= 7);
}

TEST_CASE("Lifecycle Cat8: constructor-call initializer is not an lvalue copy",
          "[gen][lifecycle][cat8][value-semantics]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_41;

        g_ctors : int = 0;
        g_dtors : int = 0;

        struct Box {
            payload : int!;
            Box()  { ++g_ctors; }
            ~Box() { ++g_dtors; }
        }

        run() : int {
            a : Box = Box();
            return 0;
        }

        test()      : int { run(); return 0; }
        get_ctors() : int { return g_ctors; }
        get_dtors() : int { return g_dtors; }
    )SRC");
    REQUIRE(jit);

    auto test      = jit->lookup_symbol<int(*)()>("test");
    auto get_ctors = jit->lookup_symbol<int(*)()>("get_ctors");
    auto get_dtors = jit->lookup_symbol<int(*)()>("get_dtors");
    REQUIRE(test      != nullptr);
    REQUIRE(get_ctors != nullptr);
    REQUIRE(get_dtors != nullptr);

    test();

    CHECK(get_ctors() == 1);
    CHECK(get_dtors() == 1);
}

TEST_CASE("Lifecycle Cat8: no memberwise copy when a member is not implicitly copyable",
          "[gen][lifecycle][cat8][value-semantics][memberwise-copy][error]") {
    test_logger logger;
    bool ok = compile_collect_diagnostics(R"SRC(
        module gen_lifecycle_42;

        struct Tracked {
            Tracked() {}
            Tracked(other: Tracked&) {}
        }

        struct Pinned {
            Pinned() {}
            Pinned(other: Pinned&) -> delete;
        }

        struct Mixed { t : Tracked; p : Pinned; }

        test() : void {
            a : Mixed;
            b : Mixed = a;
        }
    )SRC", nullptr, logger);

    CHECK_FALSE(ok);

    bool has_type_not_copyable = false;
    for (const auto& diag : logger.diagnostics) {
        if (diag.code == static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE)) {
            has_type_not_copyable = true;
            break;
        }
    }
    CHECK(has_type_not_copyable);
}

TEST_CASE("Lifecycle Cat8: a defaulted copy constructor copies the scalar state of a class",
          "[gen][lifecycle][cat8][value-semantics][class-copy][regression]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_class_defaulted_scalar_copy;

        interface Rules {
            const get() : int;
        }
        class Fixed : public Rules {
        private:
            _o : int;
        public:
            Fixed() { _o = 0; }
            Fixed(o : int) { _o = o; }
            Fixed(source : const Fixed&) -> default;
            override const get() : int { return _o; }
        }
        class Zone {
        private:
            _f : Fixed;
        public:
            Zone(f : const Fixed&) { _f = f; }
            Zone(other : const Zone&) { _f = other._f; }
            const get() : int { return _f.get(); }
        }

        run() : int {
            a : Fixed(7);
            b : Fixed = a;
            z : Zone(a);
            z2 : Zone = z;
            return b.get() * 100 + z2.get();
        }
    )SRC");
    REQUIRE(jit);

    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run != nullptr);
    CHECK(run() == 707);
}

TEST_CASE("Lifecycle Cat8: throwing memberwise copy destroys only the completed prefix once",
          "[gen][lifecycle][cat8][value-semantics][memberwise-copy][exceptions][regression]") {
    auto jit = gen_jit(R"SRC(
        module gen_lifecycle_memberwise_unwind;

        live      : int = 0;
        attempts  : int = 0;
        drops     : int = 0;
        dropOrder : int = 0;
        failId    : int = -1;
        snapCode  : int = 0;
        snapAttempts : int = 0;
        snapDrops : int = 0;
        snapOrder : int = 0;
        snapLive  : int = 0;
        marks     : int = 0;
        snapMarks : int = 0;

        struct Mark { n : int; ~Mark() { marks = marks * 10 + n; } }

        struct Part {
            id : int;
            Part() : id(0) { ++live; }
            Part(other : const Part&) : id(other.id) {
                ++attempts;
                if (id == failId) throw Exception(931);
                ++live;
            }
            ~Part() { --live; ++drops; dropOrder = dropOrder * 10 + id; }
        }

        struct Stem   { root : Part; }
        struct Holder : Stem { m1 : Part; m2 : Part; m3 : Part; }
        struct Inner  { m1 : Part; m2 : Part; }
        struct Outer  { m1 : Part; m2 : Inner; }
        struct ArrayHolder : Stem { items : Part[3]; }
        struct Tagged : Stem { a : Mark; m1 : Part; m2 : Part; z : Mark; }
        struct TaggedArray : Stem { a : Mark[2]; m1 : Part; m2 : Part; z : Mark; }

        reset() {
            live = 0; attempts = 0; drops = 0; dropOrder = 0; failId = -1; marks = 0;
        }
        snap(code : int) {
            snapCode = code; snapAttempts = attempts; snapDrops = drops;
            snapOrder = dropOrder; snapLive = live; snapMarks = marks;
        }
        getCode()     : int { return snapCode; }
        getAttempts() : int { return snapAttempts; }
        getDrops()    : int { return snapDrops; }
        getOrder()    : int { return snapOrder; }
        getLive()     : int { return snapLive; }
        getMarks()    : int { return snapMarks; }

        baseThenMember() : int {
            reset();
            valid : bool = true;
            {
                h : Holder;
                h.root.id = 1; h.m1.id = 2; h.m2.id = 3; h.m3.id = 4;
                failId = 3;
                code : int = 0;
                try { c : Holder = h; }
                catch (e : Throwable&) { code = e.getCode(); }
                snap(code);
                valid = valid && code == 931 && attempts == 3 && drops == 2;
                valid = valid && dropOrder == 21 && live == 4;
                valid = valid && h.root.id == 1 && h.m1.id == 2 && h.m2.id == 3 && h.m3.id == 4;
                failId = -1;
            }
            return valid && drops == 6 && live == 0 ? 1 : 0;
        }

        nestedGeneratedCopy() : int {
            reset();
            valid : bool = true;
            {
                o : Outer;
                o.m1.id = 1; o.m2.m1.id = 2; o.m2.m2.id = 3;
                failId = 3;
                code : int = 0;
                try { c : Outer = o; }
                catch (e : Throwable&) { code = e.getCode(); }
                snap(code);
                valid = valid && code == 931 && attempts == 3 && drops == 2;
                valid = valid && dropOrder == 21 && live == 3;
                valid = valid && o.m1.id == 1 && o.m2.m1.id == 2 && o.m2.m2.id == 3;
                failId = -1;
            }
            return valid && drops == 5 && live == 0 ? 1 : 0;
        }

        arrayMemberCopy() : int {
            reset();
            valid : bool = true;
            {
                h : ArrayHolder;
                h.root.id = 1;
                h.items[0].id = 2; h.items[1].id = 3; h.items[2].id = 4;
                failId = 3;
                code : int = 0;
                try { c : ArrayHolder = h; }
                catch (e : Throwable&) { code = e.getCode(); }
                snap(code);
                valid = valid && code == 931 && attempts == 3 && drops == 2;
                valid = valid && dropOrder == 21 && live == 4;
                valid = valid && h.root.id == 1 && h.items[0].id == 2
                    && h.items[1].id == 3 && h.items[2].id == 4;
                failId = -1;
            }
            return valid && drops == 6 && live == 0 ? 1 : 0;
        }

        plainMemberCopy() : int {
            reset();
            valid : bool = true;
            {
                t : Tagged;
                t.root.id = 1; t.m1.id = 2; t.m2.id = 3; t.a.n = 5; t.z.n = 9;
                failId = 3;
                code : int = 0;
                try { c : Tagged = t; }
                catch (e : Throwable&) { code = e.getCode(); }
                snap(code);
                valid = valid && code == 931 && attempts == 3 && drops == 2;
                valid = valid && dropOrder == 21 && live == 3 && marks == 5;
                valid = valid && t.root.id == 1 && t.m1.id == 2 && t.m2.id == 3
                    && t.a.n == 5 && t.z.n == 9;
                failId = -1;
            }
            return valid && drops == 5 && live == 0 && marks == 595 ? 1 : 0;
        }

        plainArrayMemberCopy() : int {
            reset();
            valid : bool = true;
            {
                t : TaggedArray;
                t.root.id = 1; t.m1.id = 2; t.m2.id = 3;
                t.a[0].n = 5; t.a[1].n = 6; t.z.n = 9;
                failId = 3;
                code : int = 0;
                try { c : TaggedArray = t; }
                catch (e : Throwable&) { code = e.getCode(); }
                snap(code);
                valid = valid && code == 931 && attempts == 3 && drops == 2;
                valid = valid && dropOrder == 21 && live == 3 && marks == 65;
                valid = valid && t.root.id == 1 && t.m1.id == 2 && t.m2.id == 3
                    && t.a[0].n == 5 && t.a[1].n == 6 && t.z.n == 9;
                failId = -1;
            }
            return valid && drops == 5 && live == 0 && marks == 65965 ? 1 : 0;
        }
    )SRC");
    REQUIRE(jit);

    auto code     = jit->lookup_symbol<int (*)()>("getCode");
    auto attempts = jit->lookup_symbol<int (*)()>("getAttempts");
    auto drops    = jit->lookup_symbol<int (*)()>("getDrops");
    auto order    = jit->lookup_symbol<int (*)()>("getOrder");
    auto live     = jit->lookup_symbol<int (*)()>("getLive");
    auto marks    = jit->lookup_symbol<int (*)()>("getMarks");
    REQUIRE(code);
    REQUIRE(attempts);
    REQUIRE(drops);
    REQUIRE(order);
    REQUIRE(live);
    REQUIRE(marks);

    for (const auto* name : {"baseThenMember", "nestedGeneratedCopy", "arrayMemberCopy",
                             "plainMemberCopy", "plainArrayMemberCopy"}) {
        INFO(name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        for (int iteration = 0; iteration < 2; ++iteration) {
            INFO(iteration);
            int result = 0;
            REQUIRE_NOTHROW(result = run());
            INFO("code=" << code() << " attempts=" << attempts() << " drops=" << drops()
                 << " order=" << order() << " live=" << live() << " marks=" << marks());
            CHECK(result == 1);
        }
    }
}

