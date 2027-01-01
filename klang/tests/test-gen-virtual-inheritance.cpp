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
 * Tests for K language virtual (diamond) inheritance.
 *
 * Features tested:
 *  - Parser: base clause without 'virtual' keyword (virtual is implicit for classes)
 *  - Single virtual base: class B : public A  (all class bases are implicit-virtual)
 *  - Diamond: class D : public B, public C  where B,C : public A
 *  - Single shared copy of A in diamond
 *  - Field access through virtual base path
 *  - Write/read consistency across paths (shared copy)
 *  - Constructor initialisation of the virtual base
 *  - Destructor called exactly once for the virtual base
 *  - Method calls through virtual base
 *
 * Rule enforced:
 *   struct = pure aggregation (NO virtuality, NO virtual bases)
 *   class  = full virtuality (all non-static/non-private methods are virtual
 *            except new 'final' methods; ALL bases are implicit-virtual)
 */

#include <catch2/catch_all.hpp>
#include <cstdlib>

#include "helpers.hpp"

TEST_CASE("Constructor returns restore interface dispatch",
          "[gen][virtual][constructor-return][regression]") {
    auto jit = gen_jit(R"SRC(
        module constructor_return_interface;
        interface Reader { read() : int; }
        class ArrayReader : Reader {
            value : int;
            ArrayReader(mode : int) : value(42) {
                if (mode == 0) return;
                if (mode == 1) return;
                value = 43;
            }
            override read() : int { return value; }
        }
        readThroughBase(reader : Reader&) : int { return reader.read(); }
        test(mode : int) : int {
            reader : ArrayReader(mode);
            return readThroughBase(reader);
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int (*)(int)>("test");
    REQUIRE(test);
    CHECK(test(0) == 42);
    CHECK(test(1) == 42);
    CHECK(test(2) == 43);
}

TEST_CASE("Constructor returns restore virtual diamond links",
          "[gen][virtual][diamond][constructor-return][regression]") {
    auto jit = gen_jit(R"SRC(
        module constructor_return_diamond;
        class Root {
            public x : int;
            Root() : x(0) {}
            value() : int { return x; }
        }
        class Left : public Root { Left() {} }
        class Right : public Root { Right() {} }
        class Diamond : public Left, public Right {
            Diamond(early : bool) { if (early) return; }
            override value() : int { return x + 5; }
        }
        setLeft(left : Left&) { left.x = 37; }
        getRight(right : Right&) : int { return right.x; }
        dispatch(root : Root&) : int { return root.value(); }
        test(early : bool) : int {
            diamond : Diamond(early);
            setLeft(diamond);
            return getRight(diamond) * 100 + dispatch(diamond);
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int (*)(bool)>("test");
    REQUIRE(test);
    CHECK(test(true) == 3742);
    CHECK(test(false) == 3742);
}

TEST_CASE("Virtual diamond: overloaded owner returns preserve this after a class value copy",
          "[gen][virtual][diamond][class][value-copy][interface-owner-dispatch][regression]") {
    auto jit = gen_jit(R"SRC(
        module virtual_diamond_owner_dispatch;
        struct State { value : int = 73; calls : int = 0; }
        struct Permit { value : int = 5; }
        struct Result {
            value : int;
            Result(v : int) : value(v) {}
        }
        interface Channel {
            close(completion : !(int)) : Result!;
            close(completion : !(int), permit : const Permit&) : Result!;
        }
        interface Readable : Channel { read() : int; }
        interface Writable : Channel { write(value : int) : int; }
        class Middle : Readable, Writable {
            guard : int = 91;
            state : State*;
            Middle(s : State*) : state(s) {}
            Middle(other : const Middle&) : state(other.state) {}
            override read() : int { return state->value; }
            override write(value : int) : int { state->value = value; return guard; }
            override close(completion : !(int)) : Result! {
                ++state->calls;
                completion(guard + state->value);
                return new Result(state->value);
            }
            override close(completion : !(int), permit : const Permit&) : Result! {
                ++state->calls;
                completion(guard + state->value + permit.value);
                return new Result(state->value + permit.value);
            }
        }
        observed : int = 0;
        test() : int {
            observed = 0;
            state : State;
            original : Middle(&state);
            copied : Middle(original);
            readable : Readable& = copied;
            writable : Writable& = copied;
            channel : Channel& = copied;
            permit : Permit;
            if (readable.read() != 73 || writable.write(80) != 91) return -1;
            callback : !(int) = [](value : int) { observed = value; };
            first : Result! = channel.close(callback, permit);
            if (callback != null || first->value != 85 || observed != 176 ||
                state.calls != 1) return -2;
            callback = [](value : int) { observed = value; };
            second : Result! = channel.close(callback);
            return callback == null && second->value == 80 && observed == 171 &&
                state.calls == 2 && original.read() == 80 ? 1 : -3;
        }
    )SRC", std::getenv("KLANG_F1_DUMP_IR") != nullptr);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(run);
    int result = 0;
    REQUIRE_NOTHROW(result = run());
    CHECK(result == 1);
}

//
// ─── Parser: base clause without 'virtual' keyword ────────────────────────────
// In K language, 'virtual' does not exist in the base clause.
// For classes, ALL bases are implicitly virtual.
// For structs, bases are plain embedded sub-objects (no virtuality).
//

TEST_CASE("Parse base clause without virtual keyword", "[parser][inheritance]") {

    SECTION("class with public base (implicit virtual)") {
        test_logger logger;
        k::parse::parser parser(logger);
        k::source src(R"SRC(class D : public A { })SRC");
        parser.parse(src);
        auto unit = parser.parse_unit();
        REQUIRE(unit);
        auto st = std::dynamic_pointer_cast<k::parse::ast::aggregate_decl>(unit->declarations[0]);
        REQUIRE(st);
        REQUIRE(st->bases.size() == 1);
        CHECK(std::string{st->bases[0].name.content} == "A");
        CHECK(st->bases[0].visibility_kw.has_value());
        CHECK(st->bases[0].visibility_kw->type == k::lex::keyword::PUBLIC);
        CHECK(st->is_class()); // class => all bases are implicit-virtual
    }

    SECTION("class with multiple bases (all implicit virtual)") {
        test_logger logger;
        k::parse::parser parser(logger);
        k::source src(R"SRC(class D : public A, public B { })SRC");
        parser.parse(src);
        auto unit = parser.parse_unit();
        REQUIRE(unit);
        auto st = std::dynamic_pointer_cast<k::parse::ast::aggregate_decl>(unit->declarations[0]);
        REQUIRE(st);
        REQUIRE(st->bases.size() == 2);
        CHECK(std::string{st->bases[0].name.content} == "A");
        CHECK(std::string{st->bases[1].name.content} == "B");
        CHECK(st->is_class());
    }

    SECTION("class with base and no visibility specifier (implicit virtual)") {
        test_logger logger;
        k::parse::parser parser(logger);
        k::source src(R"SRC(class D : A { })SRC");
        parser.parse(src);
        auto unit = parser.parse_unit();
        REQUIRE(unit);
        auto st = std::dynamic_pointer_cast<k::parse::ast::aggregate_decl>(unit->declarations[0]);
        REQUIRE(st);
        REQUIRE(st->bases.size() == 1);
        CHECK(!st->bases[0].visibility_kw.has_value());
        CHECK(st->is_class());
    }

    SECTION("struct with public base (plain embedded sub-object, no virtuality)") {
        test_logger logger;
        k::parse::parser parser(logger);
        k::source src(R"SRC(struct D : public A { })SRC");
        parser.parse(src);
        auto unit = parser.parse_unit();
        REQUIRE(unit);
        auto st = std::dynamic_pointer_cast<k::parse::ast::aggregate_decl>(unit->declarations[0]);
        REQUIRE(st);
        REQUIRE(st->bases.size() == 1);
        CHECK(!st->is_class()); // struct => no virtuality at all
    }
}

//
// ─── Virtual inheritance: single virtual base ─────────────────────────────────
// In K language, for classes ALL bases are implicit-virtual.
// 'class B : public A' means B has an implicit virtual base A.
//

TEST_CASE("Virtual inheritance - single virtual base field access", "[gen][virtual][inheritance]") {
    // class B : public A  — all class bases are implicit-virtual
    // B gets a __vbptr_A__ and a __vbase_A__ in its own layout (B is most-derived).
    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_01;

class A {
    public x: int;
    A() : x(10) {}
}

class B : public A {
    public y: int;
    B() : y(20) {}
}

test_b_x() : int {
    b: B;
    return b.x;
}

test_b_y() : int {
    b: B;
    return b.y;
}

test_b_sum() : int {
    b: B;
    return b.x + b.y;
}

test_b_assign_x() : int {
    b: B;
    b.x = 99;
    return b.x;
}
)SRC", false, false);
    REQUIRE(jit);

    auto test_b_x = jit->lookup_symbol<int(*)()>("test_b_x");
    REQUIRE(test_b_x != nullptr);
    CHECK(test_b_x() == 10);

    auto test_b_y = jit->lookup_symbol<int(*)()>("test_b_y");
    REQUIRE(test_b_y != nullptr);
    CHECK(test_b_y() == 20);

    auto test_b_sum = jit->lookup_symbol<int(*)()>("test_b_sum");
    REQUIRE(test_b_sum != nullptr);
    CHECK(test_b_sum() == 30);

    auto test_b_assign_x = jit->lookup_symbol<int(*)()>("test_b_assign_x");
    REQUIRE(test_b_assign_x != nullptr);
    CHECK(test_b_assign_x() == 99);
}

//
// ─── Diamond inheritance: shared virtual base ────────────────────────────────
//

// TODO: True diamond sharing (single A sub-object) requires Pass-2 virtual propagation
// Diamond virtual inheritance: B->A and C->A are now virtual (compute_virtual_bases transitivity),
// so A is shared. The "current behaviour" test is updated to reflect this.
TEST_CASE("Diamond virtual inheritance - B and C are virtual bases of D", "[gen][virtual][inheritance][diamond]") {
    // Classic diamond:
    //   class A { x: int; }
    //   class B : public A {}
    //   class C : public A {}
    //   class D : public B, public C {}
    //
    // After compute_virtual_bases() transitivity fix:
    // B->A and C->A are both virtual → D has a single shared __vbase_A__.
    // Writes via B& are visible via C& — they are the same field.
    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_02;

class A {
    public x: int;
    A() : x(0) {}
}

class B : public A {
    B() {}
}

class C : public A {
    C() {}
}

class D : public B, public C {
    D() {}
}

set_via_b(d: B&, v: int) {
    d.x = v;
}

get_via_b(d: B&) : int {
    return d.x;
}

get_via_c(d: C&) : int {
    return d.x;
}

test_current_behaviour() : int {
    d: D;
    set_via_b(d, 42);
    // Single shared copy: B::x == C::x == 42
    return get_via_b(d) * 1000 + get_via_c(d);
}
)SRC", false, false);
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test_current_behaviour");
    REQUIRE(test != nullptr);
    // Single shared copy: B::x=42, C::x=42 → 42*1000 + 42 == 42042
    CHECK(test() == 42042);
}

TEST_CASE("Diamond virtual inheritance - direct field access on D", "[gen][virtual][inheritance][diamond]") {
    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_03;

class A {
    public x: int;
    A() : x(7) {}
}

class B : public A {
    public b_val: int;
    B() : b_val(2) {}
}

class C : public A {
    public c_val: int;
    C() : c_val(3) {}
}

class D : public B, public C {
    public d_val: int;
    D() : d_val(4) {}
}

test_a_x() : int {
    d: D;
    return d.x;
}

test_b_val() : int {
    d: D;
    return d.b_val;
}

test_c_val() : int {
    d: D;
    return d.c_val;
}

test_d_val() : int {
    d: D;
    return d.d_val;
}

test_sum() : int {
    d: D;
    return d.x + d.b_val + d.c_val + d.d_val;
}
)SRC", false, false);
    REQUIRE(jit);

    auto test_a_x = jit->lookup_symbol<int(*)()>("test_a_x");
    REQUIRE(test_a_x != nullptr);
    CHECK(test_a_x() == 7);

    auto test_b_val = jit->lookup_symbol<int(*)()>("test_b_val");
    REQUIRE(test_b_val != nullptr);
    CHECK(test_b_val() == 2);

    auto test_c_val = jit->lookup_symbol<int(*)()>("test_c_val");
    REQUIRE(test_c_val != nullptr);
    CHECK(test_c_val() == 3);

    auto test_d_val = jit->lookup_symbol<int(*)()>("test_d_val");
    REQUIRE(test_d_val != nullptr);
    CHECK(test_d_val() == 4);

    auto test_sum = jit->lookup_symbol<int(*)()>("test_sum");
    REQUIRE(test_sum != nullptr);
    CHECK(test_sum() == 16); // 7 + 2 + 3 + 4
}

TEST_CASE("Diamond virtual inheritance - write and read shared field", "[gen][virtual][inheritance][diamond]") {
    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_04;

class A {
    public x: int;
    A() : x(0) {}
}

class B : public A {
    B() {}
}

class C : public A {
    C() {}
}

class D : public B, public C {
    D() {}
}

test_write_read() : int {
    d: D;
    d.x = 55;
    return d.x;
}
)SRC", false, false);
    REQUIRE(jit);

    auto test1 = jit->lookup_symbol<int(*)()>("test_write_read");
    REQUIRE(test1 != nullptr);
    CHECK(test1() == 55);
}

// TODO: Diamond ctor init (D() : A(99)) requires full diamond sharing (Pass-2 virtual propagation).
// Current behaviour: D has two independent copies of A. 'D() : A(99)' cannot specify
// which copy of A to init. This test is disabled until full diamond is implemented.
// TEST_CASE("Diamond virtual inheritance - constructor init of virtual base", ...) { ... }

TEST_CASE("Diamond virtual inheritance - destructor called once", "[gen][virtual][inheritance][diamond]") {
    // Virtual base destructor should be called exactly once (by D), not by B or C.
    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_05;

dtor_count : int;

class A {
    ~A() { ++dtor_count; }
}

class B : public A {
    B() {}
}

class C : public A {
    C() {}
}

class D : public B, public C {
    D() {}
}

reset_count() {
    dtor_count = 0;
}

get_count() : int {
    return dtor_count;
}

test_dtor_once() {
    d: D;
}
)SRC", false, false);
    REQUIRE(jit);

    auto reset = jit->lookup_symbol<void(*)()>("reset_count");
    REQUIRE(reset != nullptr);
    reset();

    auto test = jit->lookup_symbol<void(*)()>("test_dtor_once");
    REQUIRE(test != nullptr);
    test();

    auto get_count = jit->lookup_symbol<int(*)()>("get_count");
    REQUIRE(get_count != nullptr);
    // The shared A is destroyed exactly once, by the complete-object destructor of D.
    CHECK(get_count() == 1);
}

TEST_CASE("Diamond virtual inheritance - multiple fields in virtual base", "[gen][virtual][inheritance][diamond]") {
    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_06;

class A {
    public x: int;
    public y: int;
    A() : x(1), y(2) {}
    get_x() : int { return x; }
    get_y() : int { return y; }
    set_x(v: int) { x = v; }
    set_y(v: int) { y = v; }
}

class B : public A {
    B() {}
}

class C : public A {
    C() {}
}

class D : public B, public C {
    D() {}
}

test_x() : int {
    d: D;
    return d.get_x();
}

test_y() : int {
    d: D;
    return d.get_y();
}

test_assign_both() : int {
    d: D;
    d.set_x(10);
    d.set_y(20);
    return d.get_x() + d.get_y();
}
)SRC", false, false);
    REQUIRE(jit);

    auto test_x = jit->lookup_symbol<int(*)()>("test_x");
    REQUIRE(test_x != nullptr);
    CHECK(test_x() == 1);

    auto test_y = jit->lookup_symbol<int(*)()>("test_y");
    REQUIRE(test_y != nullptr);
    CHECK(test_y() == 2);

    auto test_assign = jit->lookup_symbol<int(*)()>("test_assign_both");
    REQUIRE(test_assign != nullptr);
    CHECK(test_assign() == 30);
}

//
// ─── Virtual inheritance with methods ────────────────────────────────────────
//

TEST_CASE("Virtual base - method in virtual base callable on derived (direct call)", "[gen][virtual][inheritance]") {
    // TODO: test_method_called_via_b (passing D to B& and calling b.get_val()) is disabled
    // until vtable dispatch for multiple virtual bases with shared A is fixed.
    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_07;

class A {
    val: int;
    A() : val(5) {}
    get_val() : int { return val; }
}

class B : public A {
    B() {}
}

class C : public A {
    C() {}
}

class D : public B, public C {
    D() {}
}

test_method_via_d() : int {
    d: D;
    return d.get_val();
}
)SRC", false, false);
    REQUIRE(jit);

    auto test1 = jit->lookup_symbol<int(*)()>("test_method_via_d");
    REQUIRE(test1 != nullptr);
    CHECK(test1() == 5);
}

// ════════════════════════════════════════════════════════════════════════════
//  KNOWN BUGS — Diamond sharing not yet implemented
//  These tests document the CURRENT broken behaviour.
//  Each test calls SKIP() with a description of the bug so that the test suite
//  still passes while the issue is tracked.  Once the bug is fixed the SKIP()
//  must be removed and the expected value adjusted to the correct one.
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("[BUG] Diamond: B and C still embed independent copies of A (no sharing)", "[gen][virtual][inheritance][diamond][bug]") {
    // ── Bug description ──────────────────────────────────────────────────────
    // compute_virtual_bases() only marks the *direct* bases of D (D→B, D→C) as
    // virtual; it does NOT propagate transitively to mark B→A and C→A as virtual
    // in the context of D.  Consequently B and C still contain their own separate
    // __base_A__ sub-objects instead of sharing a single __vbase_A__ inside D.
    //
    // Expected (correct): writing d.x via B& and reading it via C& must observe
    //   the same value because there is only one copy of A.
    //   → set_via_b(d, 42); get_via_c(d)  should return 42.
    //
    // Current (broken): two independent copies → get_via_c(d) still returns 0.
    //   → result is 42 * 1000 + 0 == 42000 instead of 42 * 1000 + 42 == 42042.
    //
    // Fix needed: model.cpp compute_virtual_bases() must walk the full base graph.
    // ─────────────────────────────────────────────────────────────────────────

    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_08;

class A {
    public x: int;
    A() : x(0) {}
}
class B : public A { B() {} }
class C : public A { C() {} }
class D : public B, public C { D() {} }

set_via_b(d: B&, v: int) { d.x = v; }
get_via_b(d: B&) : int { return d.x; }
get_via_c(d: C&) : int { return d.x; }

test() : int {
    d: D;
    set_via_b(d, 42);
    // Both paths must read the same unique A sub-object.
    return get_via_b(d) * 1000 + get_via_c(d);
}
)SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    // Correct value once the bug is fixed:
    CHECK(fn() == 42042);
    // Current broken value (two copies): CHECK(fn() == 42000);
}

TEST_CASE("[BUG] Diamond: destructor of virtual base A called twice instead of once", "[gen][virtual][inheritance][diamond][bug]") {
    // ── Bug description ──────────────────────────────────────────────────────
    // Because B and C still own independent copies of A (see bug above), the
    // destructor of A is invoked once for each copy when a D object goes out of
    // scope.  With a single shared __vbase_A__ the most-derived class D must
    // call A::~A exactly once.
    //
    // Expected (correct): dtor_count == 1 after destroying one D instance.
    // Current (broken):   dtor_count == 2 (one call per embedded copy of A).
    //
    // Fix needed: same as above (compute_virtual_bases transitivity) + C1/C2
    //   constructor/destructor protocol in gen_function.cpp.
    // ─────────────────────────────────────────────────────────────────────────
    // Expected (correct): dtor_count == 1 after destroying one D instance.
    // Current (broken):   dtor_count == 2 (one call per embedded copy of A).

    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_09;

dtor_count : int;

class A {
    ~A() { ++dtor_count; }
}
class B : public A { B() {} }
class C : public A { C() {} }
class D : public B, public C { D() {} }

reset_count() { dtor_count = 0; }
get_count() : int { return dtor_count; }
test_dtor() { d: D; }
)SRC", false, false);
    REQUIRE(jit);

    auto reset     = jit->lookup_symbol<void(*)()>("reset_count");
    auto test_dtor = jit->lookup_symbol<void(*)()>("test_dtor");
    auto get_count = jit->lookup_symbol<int(*)()>("get_count");
    REQUIRE(reset); REQUIRE(test_dtor); REQUIRE(get_count);

    reset();
    test_dtor();
    // Correct value once the bug is fixed:
    CHECK(get_count() == 1);
    // Current broken value: CHECK(get_count() == 2);
}

TEST_CASE("[BUG] Diamond: most-derived constructor D() : A(99) initialises shared A", "[gen][virtual][inheritance][diamond][bug]") {
    // ── Bug description ──────────────────────────────────────────────────────
    // In K, the most-derived class in a diamond is responsible for calling the
    // shared virtual base constructor.  'D() : A(99)' should initialise the
    // single A sub-object with x=99, overriding whatever B() and C() would have
    // passed to A.
    //
    // This test cannot even compile today because D has two independent A copies
    // (no single virtual base to target), and the constructor delegation logic
    // does not implement the C1/C2 most-derived protocol.
    //
    // Expected (correct): d.x == 99  (D's mem-init controls A).
    //
    // Fix needed:
    //   1. compute_virtual_bases() transitivity (see first bug).
    //   2. C1/C2 constructor variants in gen_function.cpp so that B's and C's
    //      base-subobject constructors do NOT call A's constructor, and D's
    //      most-derived constructor calls it exactly once with A(99).
    // ─────────────────────────────────────────────────────────────────────────
    // Expected (correct): d.x == 99  (D's mem-init controls A).

    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_10;

class A {
    public x: int;
    A() : x(0) {}
    A(v: int) : x(v) {}
}
class B : public A { B() : A(1) {} }
class C : public A { C() : A(2) {} }
class D : public B, public C { D() : A(99) {} }

test() : int {
    d: D;
    return d.x;   // Must be 99: D's A(99) wins.
}
)SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 99);
}

TEST_CASE("[BUG] Diamond: virtual dispatch through secondary base ref C& resolves to D override", "[gen][virtual][inheritance][diamond][bug]") {
    // ── Bug description ──────────────────────────────────────────────────────
    // When D overrides a virtual method, dispatch through a primary-base ref
    // (B&) already works via D's primary vtable.  But dispatch through a
    // secondary-base ref (C&) requires a this-adjustment thunk in C's vtable
    // slot pointing to D's implementation.
    //
    // This thunk path goes through __vbptr_A__ indirection and is not yet wired
    // in emit_vptr_store (gen_function.cpp).
    //
    // Expected (correct): calling foo() via C& on a D object returns 42.
    // Current (broken):   likely returns C's own implementation (1) or crashes.
    //
    // Fix needed: emit_vptr_store must follow __vbptr__ pointers and populate
    //   the secondary vtable entries with thunks for overrides defined in D.
    // ─────────────────────────────────────────────────────────────────────────
    // Expected (correct): calling foo() via C& on a D object returns 42.
    // Current (broken):   likely returns C's own implementation (1) or crashes.

    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_11;

class A { foo() : int { return 0; } }
class B : public A {}
class C : public A { foo() : int { return 1; } }
class D : public B, public C { foo() : int { return 42; } }

call_via_c(c: C&) : int { return c.foo(); }

test() : int {
    d: D;
    return call_via_c(d);   // must dispatch to D::foo → 42
}
)SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

// ════════════════════════════════════════════════════════════════════════════
//  EXPECTED BEHAVIOURS — What correct diamond sharing must produce
//  These tests describe the *intended* semantics once all bugs above are fixed.
//  They are written with SKIP() for now so the suite passes; remove SKIP when
//  the corresponding bug is resolved.
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("[EXPECTED] Diamond: single shared A — write via B& visible via C&", "[gen][virtual][inheritance][diamond][expected]") {
    // A single __vbase_A__ must be embedded in D.
    // Writes through any inheritance path all reach the same memory location.

    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_12;

class A {
    public x: int;
    A() : x(0) {}
}
class B : public A { B() {} }
class C : public A { C() {} }
class D : public B, public C { D() {} }

set_via_b(d: B&, v: int) { d.x = v; }
get_via_b(d: B&) : int { return d.x; }
get_via_c(d: C&) : int { return d.x; }

test_shared_write() : int {
    d: D;
    set_via_b(d, 42);
    return get_via_b(d) * 1000 + get_via_c(d);  // 42 * 1000 + 42 == 42042
}

test_direct_rw() : int {
    d: D;
    d.x = 7;
    return d.x;  // 7
}
)SRC", false, false);
    REQUIRE(jit);

    {
        auto fn = jit->lookup_symbol<int(*)()>("test_shared_write");
        REQUIRE(fn);
        // One shared copy: B::x and C::x are the same field.
        CHECK(fn() == 42042);
    }
    {
        auto fn = jit->lookup_symbol<int(*)()>("test_direct_rw");
        REQUIRE(fn);
        CHECK(fn() == 7);
    }
}

TEST_CASE("[EXPECTED] Diamond: A destructor called exactly once", "[gen][virtual][inheritance][diamond][expected]") {
    // The most-derived destructor (D::~D) is responsible for calling A::~A.
    // B::~B and C::~C must NOT call A::~A in the base-subobject path.

    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_13;

dtor_count : int;

class A { ~A() { ++dtor_count; } }
class B : public A { B() {} }
class C : public A { C() {} }
class D : public B, public C { D() {} }

reset_count() { dtor_count = 0; }
get_count() : int { return dtor_count; }
test_dtor() { d: D; }   // D goes out of scope → ~D called → ~A called once
)SRC", false, false);
    REQUIRE(jit);

    auto reset     = jit->lookup_symbol<void(*)()>("reset_count");
    auto test_dtor = jit->lookup_symbol<void(*)()>("test_dtor");
    auto get_count = jit->lookup_symbol<int(*)()>("get_count");
    REQUIRE(reset); REQUIRE(test_dtor); REQUIRE(get_count);

    reset();
    test_dtor();
    // A::~A must be called exactly once regardless of how many derived classes
    // inherit from A through the diamond.
    CHECK(get_count() == 1);
}

TEST_CASE("[EXPECTED] Diamond: most-derived D controls A constructor", "[gen][virtual][inheritance][diamond][expected]") {
    // In the C1/C2 protocol:
    //   - B's C2 (base-subobject ctor) skips calling A().
    //   - C's C2 (base-subobject ctor) skips calling A().
    //   - D's C1 (most-derived ctor) calls A(99) directly.
    // Result: d.x == 99.

    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_14;

class A {
    public x: int;
    A() : x(0) {}
    A(v: int) : x(v) {}
}
class B : public A { B() : A(1) {} }
class C : public A { C() : A(2) {} }
class D : public B, public C { D() : A(99) {} }

test() : int {
    d: D;
    return d.x;   // D's A(99) wins over B's A(1) and C's A(2).
}
)SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 99);
}

TEST_CASE("[EXPECTED] Diamond: virtual dispatch through primary base ref B& calls D override", "[gen][virtual][inheritance][diamond][expected]") {
    // Dispatch via B& must reach D::foo (primary vtable path, no thunk needed).
    // This may already work for simple cases; the test documents the expectation.

    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_15;

class A { foo() : int { return 0; } }
class B : public A { foo() : int { return 1; } }
class C : public A {}
class D : public B, public C { foo() : int { return 42; } }

call_via_b(b: B&) : int { return b.foo(); }

test() : int {
    d: D;
    return call_via_b(d);   // D::foo → 42
}
)SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("[EXPECTED] Diamond: virtual dispatch through secondary base ref C& calls D override (thunk)", "[gen][virtual][inheritance][diamond][expected]") {
    // The C& path requires a this-adjustment thunk in C's vtable.
    // After the fix, calling foo() via C& on a D object must return 42.

    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_16;

class A { foo() : int { return 0; } }
class B : public A {}
class C : public A { foo() : int { return 1; } }
class D : public B, public C { foo() : int { return 42; } }

call_via_c(c: C&) : int { return c.foo(); }

test() : int {
    d: D;
    return call_via_c(d);   // thunk → D::foo → 42
}
)SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("[EXPECTED] Diamond: abstract class A with virtual base — D provides implementation", "[gen][virtual][inheritance][diamond][expected]") {
    // A is abstract (declares abstract area()); D provides the concrete override.
    // Dispatch through A& on a D object must reach D::area().

    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_17;

abstract class A {
    abstract area() : int;
}
abstract class B : public A {}
abstract class C : public A {}
class D : public B, public C {
    area() : int { return 99; }
}

call_via_a(a: A&) : int { return a.area(); }

test() : int {
    d: D;
    return call_via_a(d);   // D::area → 99
}
)SRC", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 99);
}

TEST_CASE("[EXPECTED] Diamond: multi-field shared A — all fields in one copy", "[gen][virtual][inheritance][diamond][expected]") {
    // A has two fields; after diamond sharing both are in the unique __vbase_A__.
    // Writing one field must not disturb the other.

    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_18;

class A {
    public x: int;
    public y: int;
    A() : x(1), y(2) {}
}
class B : public A { B() {} }
class C : public A { C() {} }
class D : public B, public C { D() {} }

test_fields() : int {
    d: D;
    return d.x + d.y;   // 1 + 2 == 3
}

test_mutate_x() : int {
    d: D;
    d.x = 10;
    return d.x + d.y;   // 10 + 2 == 12
}

test_mutate_both() : int {
    d: D;
    d.x = 10;
    d.y = 20;
    return d.x + d.y;   // 30
}
)SRC", false, false);
    REQUIRE(jit);

    {
        auto fn = jit->lookup_symbol<int(*)()>("test_fields");
        REQUIRE(fn);
        CHECK(fn() == 3);
    }
    {
        auto fn = jit->lookup_symbol<int(*)()>("test_mutate_x");
        REQUIRE(fn);
        CHECK(fn() == 12);
    }
    {
        auto fn = jit->lookup_symbol<int(*)()>("test_mutate_both");
        REQUIRE(fn);
        CHECK(fn() == 30);
    }
}

//
// ─── Non-virtual diamond (regression) still produces two independent copies ──
//

TEST_CASE("Non-virtual diamond still produces two independent copies (regression)", "[gen][inheritance][diamond]") {
    // This test already existed in test-gen-inheritance.cpp but we re-verify it here
    // as a regression guard: non-virtual diamond must NOT share the base.
    // Note: uses 'struct' (no virtuality — pure aggregation).
    auto jit = gen_jit(R"SRC(
module gen_virtual_inheritance_19;

struct A {
    x: int;
    A() : x(0) {}
}

struct B : public A {
    B() {}
}

struct C : public A {
    C() {}
}

struct D : public B, public C {
    D() {}
}

set_b_x(d: B&, v: int) { d.x = v; }
set_c_x(d: C&, v: int) { d.x = v; }
get_b_x(d: B&) : int { return d.x; }
get_c_x(d: C&) : int { return d.x; }

test_independent() : int {
    d: D;
    set_b_x(d, 11);
    set_c_x(d, 22);
    return get_b_x(d) * 100 + get_c_x(d);
}
)SRC", false, false);
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test_independent");
    REQUIRE(test != nullptr);
    // B::x == 11, C::x == 22 → 1122 (independent copies)
    CHECK(test() == 1122);
}

//
// ─── Persistent virtual-base storage and complete/base-object lifecycle ──────
// An unused Sibling/Diamond pair promotes Leaf:Base to a virtual edge.  The
// virtual base must then live in the complete object (not in a constructor
// frame), be built once with the most-derived initializer, and be destroyed once.
//

namespace {

int run_virtual_lifecycle(std::string_view src, const char* function, bool optimize = false) {
    auto jit = gen_jit(src, false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>(function);
    REQUIRE(run);
    return run();
}

// Shared by the "promoted standalone" cases: Sibling/Diamond are otherwise unused.
constexpr const char* promoted_base_prelude = R"SRC(
    made : int = 0;
    dropped : int = 0;
    class Base {
    public:
        n : int;
        Base() { ++made; n = 11; }
        Base(v : int) { ++made; n = v; }
        ~Base() { ++dropped; }
    }
    class Leaf : public Base { Leaf() : Base(73) {} }
    class Sibling : public Base { Sibling() {} }
    class Diamond : public Leaf, public Sibling { Diamond() {} }
)SRC";

} // namespace

TEST_CASE("Virtual lifecycle: standalone promoted Leaf builds and destroys its base once",
          "[gen][virtual][diamond][virtual-lifecycle][regression]") {
    const bool optimize = GENERATE(false, true);
    INFO("optimize=" << optimize);
    const std::string src = std::string("module virtual_lifecycle_standalone;\n") + promoted_base_prelude + R"SRC(
        scramble(depth : int) : int {
            a : int = depth * 3;
            b : int = a + depth;
            if (depth > 0) return scramble(depth - 1) + b;
            return b;
        }
        counts() : int {
            made = 0; dropped = 0;
            { value : Leaf; }
            return made * 10 + dropped;
        }
        persistent() : int {
            made = 0; dropped = 0;
            { value : Leaf;
              if (value.n != 73) return -1;
              if (scramble(6) < 0) return -2;
              if (value.n != 73) return -3;
              value.n = 5;
              if (scramble(6) < 0) return -4;
              if (value.n != 5 || made != 1 || dropped != 0) return -5;
            }
            return made == 1 && dropped == 1 ? 1 : -6;
        }
    )SRC";
    // One Base constructor, one Base destructor.
    CHECK(run_virtual_lifecycle(src, "counts", optimize) == 11);
    // The explicit Base(73) initializer is honoured and storage outlives the constructor frame.
    CHECK(run_virtual_lifecycle(src, "persistent", optimize) == 1);
}

TEST_CASE("Virtual lifecycle: most-derived initializer wins and the base is built once",
          "[gen][virtual][diamond][virtual-lifecycle][regression]") {
    const std::string src = R"SRC(
        module virtual_lifecycle_initializer;
        made : int = 0;
        dropped : int = 0;
        leafSeen : int = 0;
        sibSeen : int = 0;
        diaSeen : int = 0;
        class Base {
        public:
            n : int;
            Base() { ++made; n = 11; }
            Base(v : int) { ++made; n = v; }
            ~Base() { ++dropped; }
        }
        class Leaf : public Base { Leaf() : Base(73) { leafSeen = n; } }
        class Sibling : public Base { Sibling() : Base(9) { sibSeen = n; } }
        class Diamond : public Leaf, public Sibling { Diamond() : Base(5) { diaSeen = n; } }
        class DefaultDiamond : public Leaf, public Sibling { DefaultDiamond() { diaSeen = n; } }
        reset() { made = 0; dropped = 0; leafSeen = 0; sibSeen = 0; diaSeen = 0; }
        explicitInit() : int {
            reset();
            {
                d : Diamond;
                if (d.n != 5) return -1;
                d.n = 6;
            }
            // Leaf and Sibling bodies observe the Diamond initializer, not their own.
            return leafSeen == 5 && sibSeen == 5 && diaSeen == 5 && made == 1 && dropped == 1 ? 1 : -2;
        }
        defaultInit() : int {
            reset();
            { d : DefaultDiamond; if (d.n != 11) return -1; }
            return leafSeen == 11 && sibSeen == 11 && diaSeen == 11 && made == 1 && dropped == 1 ? 1 : -2;
        }
        standalone() : int {
            reset();
            { l : Leaf; s : Sibling; if (l.n != 73 || s.n != 9) return -1; }
            return leafSeen == 73 && sibSeen == 9 && made == 2 && dropped == 2 ? 1 : -2;
        }
    )SRC";
    auto jit = gen_jit(src, false, false);
    REQUIRE(jit);
    for (const auto* name : {"explicitInit", "defaultInit", "standalone"}) {
        INFO("function=" << name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        CHECK(run() == 1);
    }
}

TEST_CASE("Virtual lifecycle: constructors run dependency first and destructors in reverse",
          "[gen][virtual][diamond][virtual-lifecycle][regression]") {
    const std::string src = R"SRC(
        module virtual_lifecycle_order;
        cl : int = 0;
        dl : int = 0;
        class W { W() { cl = cl * 10 + 1; } ~W() { dl = dl * 10 + 5; } }
        class V : public W { V() { cl = cl * 10 + 2; } ~V() { dl = dl * 10 + 4; } }
        class Left : public V { Left() { cl = cl * 10 + 3; } ~Left() { dl = dl * 10 + 3; } }
        class Right : public V { Right() { cl = cl * 10 + 4; } ~Right() { dl = dl * 10 + 2; } }
        class Diamond : public Left, public Right {
            Diamond() { cl = cl * 10 + 5; }
            ~Diamond() { dl = dl * 10 + 1; }
        }
        diamond() : int {
            cl = 0; dl = 0;
            { d : Diamond; }
            return cl == 12345 && dl == 12345 ? 1 : -1;
        }
        standaloneChain() : int {
            cl = 0; dl = 0;
            { l : Left; }
            if (cl != 123 || dl != 345) return -1;
            cl = 0; dl = 0;
            { v : V; }
            return cl == 12 && dl == 45 ? 1 : -2;
        }
    )SRC";
    auto jit = gen_jit(src, false, false);
    REQUIRE(jit);
    for (const auto* name : {"diamond", "standaloneChain"}) {
        INFO("function=" << name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        CHECK(run() == 1);
    }
}

TEST_CASE("Virtual lifecycle: owners and members use complete-object lifetimes",
          "[gen][virtual][diamond][virtual-lifecycle][owner][regression]") {
    const std::string src = std::string("module virtual_lifecycle_complete;\n") + promoted_base_prelude + R"SRC(
        class Holder {
        public:
            a : Leaf;
            b : Leaf;
            tail : int;
            Holder() : tail(1) {}
        }
        failOn : int = 0;
        class Fragile {
        public:
            n : int;
            Fragile() { ++made; if (made == failOn) throw Exception(710); n = 3; }
            ~Fragile() { ++dropped; }
        }
        class FragileLeaf : public Fragile { FragileLeaf() {} }
        class FragileSibling : public Fragile { FragileSibling() {} }
        class FragileDiamond : public FragileLeaf, public FragileSibling { FragileDiamond() {} }
        class FragileHolder {
        public:
            a : FragileLeaf;
            b : FragileLeaf;
            FragileHolder() {}
        }
        heap() : int {
            made = 0; dropped = 0;
            { p : Leaf! = new Leaf();
              if (p->n != 73 || made != 1 || dropped != 0) return -1; }
            if (made != 1 || dropped != 1) return -2;
            { q : Diamond! = new Diamond(); if (q->n != 11) return -3; }
            if (made != 2 || dropped != 2) return -4;
            { s : Sibling! = new Diamond(); if (s->n != 11) return -5; }
            return made == 3 && dropped == 3 ? 1 : -6;
        }
        members() : int {
            made = 0; dropped = 0;
            {
                h : Holder;
                if (h.a.n != 73 || h.b.n != 73 || h.tail != 1) return -1;
                h.a.n = 1;
                if (h.b.n != 73 || made != 2 || dropped != 0) return -2;
            }
            return made == 2 && dropped == 2 ? 1 : -3;
        }
        memberUnwind() : int {
            made = 0; dropped = 0; failOn = 2;
            code : int = 0;
            try { h : FragileHolder; }
            catch (e : Throwable&) { code = e.getCode(); }
            failOn = 0;
            // The second member's virtual base throws: only the first member is destroyed, once.
            return code == 710 && made == 2 && dropped == 1 ? 1 : -1;
        }
    )SRC";
    auto jit = gen_jit(src, false, false);
    REQUIRE(jit);
    for (const auto* name : {"heap", "members", "memberUnwind"}) {
        INFO("function=" << name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        CHECK(run() == 1);
    }
}

TEST_CASE("Virtual lifecycle: unwinding destroys only completed virtual-base prefixes",
          "[gen][virtual][diamond][virtual-lifecycle][exceptions][regression]") {
    const bool optimize = GENERATE(false, true);
    INFO("optimize=" << optimize);
    auto jit = gen_jit(R"SRC(
        module virtual_lifecycle_unwind;
        made : int = 0;
        dropped : int = 0;
        leafDrops : int = 0;
        sibDrops : int = 0;
        diaDrops : int = 0;
        failAt : int = 0;
        code : int = 0;
        class Base {
        public:
            n : int;
            Base() { ++made; if (failAt == 1) throw Exception(701); n = 11; }
            Base(v : int) { ++made; if (failAt == 1) throw Exception(701); n = v; }
            ~Base() { ++dropped; }
        }
        class Leaf : public Base {
            Leaf() : Base(73) { if (failAt == 2) throw Exception(702); }
            ~Leaf() { ++leafDrops; }
        }
        class Sibling : public Base {
            Sibling() : Base(9) { if (failAt == 3) throw Exception(703); }
            ~Sibling() { ++sibDrops; }
        }
        class Diamond : public Leaf, public Sibling {
            Diamond() { if (failAt == 4) throw Exception(704); }
            ~Diamond() { ++diaDrops; }
        }
        reset(at : int) {
            made = 0; dropped = 0; leafDrops = 0; sibDrops = 0; diaDrops = 0;
            failAt = at; code = 0;
        }
        stats() : int {
            return made * 10000 + dropped * 1000 + leafDrops * 100 + sibDrops * 10 + diaDrops;
        }
        getCode() : int { return code; }
        runLeaf(at : int) : int {
            reset(at);
            try { v : Leaf; }
            catch (e : Throwable&) { code = e.getCode(); }
            return stats();
        }
        runDiamond(at : int) : int {
            reset(at);
            try { d : Diamond; }
            catch (e : Throwable&) { code = e.getCode(); }
            return stats();
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto runLeaf = jit->lookup_symbol<int (*)(int)>("runLeaf");
    auto runDiamond = jit->lookup_symbol<int (*)(int)>("runDiamond");
    auto getCode = jit->lookup_symbol<int (*)()>("getCode");
    REQUIRE(runLeaf);
    REQUIRE(runDiamond);
    REQUIRE(getCode);

    // stats = made*10000 + Base drops*1000 + Leaf drops*100 + Sibling drops*10 + Diamond drops
    CHECK(runLeaf(0) == 11100);     CHECK(getCode() == 0);
    CHECK(runLeaf(1) == 10000);     CHECK(getCode() == 701);   // Base ctor throws: nothing completed
    CHECK(runLeaf(2) == 11000);     CHECK(getCode() == 702);   // Leaf body throws: Base destroyed once
    CHECK(runDiamond(0) == 11111);  CHECK(getCode() == 0);
    CHECK(runDiamond(1) == 10000);  CHECK(getCode() == 701);
    CHECK(runDiamond(2) == 11000);  CHECK(getCode() == 702);   // Leaf body throws
    CHECK(runDiamond(3) == 11100);  CHECK(getCode() == 703);   // Leaf completed, Sibling body throws
    CHECK(runDiamond(4) == 11110);  CHECK(getCode() == 704);   // Diamond body throws: own dtor not run
}

TEST_CASE("Virtual lifecycle: user copy constructors rebind independent virtual storage",
          "[gen][virtual][diamond][virtual-lifecycle][copy][regression]") {
    auto jit = gen_jit(R"SRC(
        module virtual_lifecycle_user_copy;
        made : int = 0;
        dropped : int = 0;
        class Base {
        public:
            n : int;
            Base() { ++made; n = 11; }
            Base(v : int) { ++made; n = v; }
            ~Base() { ++dropped; }
        }
        class Leaf : public Base {
            Leaf() : Base(73) {}
            Leaf(other : const Leaf&) : Base(other.n) {}
        }
        class Sibling : public Base { Sibling() {} }
        class Diamond : public Leaf, public Sibling {
            Diamond() {}
            Diamond(other : const Diamond&) : Base(other.n) {}
        }
        readLeaf(l : Leaf&) : int { return l.n; }
        readSibling(s : Sibling&) : int { return s.n; }
        writeSibling(s : Sibling&, v : int) { s.n = v; }
        leafCopy() : int {
            made = 0; dropped = 0;
            {
                a : Leaf;
                a.n = 40;
                b : Leaf(a);
                b.n = 41;
                if (a.n != 40 || b.n != 41) return -1;
            }
            return made == 2 && dropped == 2 ? 1 : -2;
        }
        diamondCopy() : int {
            made = 0; dropped = 0;
            {
                a : Diamond;
                a.n = 50;
                b : Diamond(a);
                if (readLeaf(b) != 50 || readSibling(b) != 50) return -1;
                writeSibling(b, 60);
                if (readLeaf(b) != 60 || readLeaf(a) != 50 || readSibling(a) != 50) return -2;
            }
            return made == 2 && dropped == 2 ? 1 : -3;
        }
    )SRC", false, false);
    REQUIRE(jit);
    for (const auto* name : {"leafCopy", "diamondCopy"}) {
        INFO("function=" << name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        CHECK(run() == 1);
    }
}

TEST_CASE("Virtual lifecycle: defaulted copies rebind every embedded virtual-base link",
          "[gen][virtual][diamond][virtual-lifecycle][copy][regression]") {
    const int result = run_virtual_lifecycle(R"SRC(
        module virtual_lifecycle_defaulted_copy;
        class Base {
        public:
            n : int;
            Base() { n = 11; }
            Base(v : int) { n = v; }
            Base(other : const Base&) -> default;
        }
        class Leaf : public Base {
            Leaf() : Base(73) {}
            Leaf(other : const Leaf&) -> default;
        }
        class Sibling : public Base {
            Sibling() {}
            Sibling(other : const Sibling&) -> default;
        }
        class Diamond : public Leaf, public Sibling {
            Diamond() : Base(50) {}
            Diamond(other : const Diamond&) -> default;
        }
        readLeaf(l : Leaf&) : int { return l.n; }
        readSibling(s : Sibling&) : int { return s.n; }
        writeSibling(s : Sibling&, v : int) { s.n = v; }
        test() : int {
            a : Diamond;
            b : Diamond(a);
            if (readLeaf(b) != 50 || readSibling(b) != 50) return -1;
            writeSibling(b, 60);
            if (readLeaf(b) != 60 || readLeaf(a) != 50 || readSibling(a) != 50) return -2;
            writeSibling(a, 70);
            return readLeaf(b) == 60 && readSibling(a) == 70 ? 1 : -3;
        }
    )SRC", "test");
    CHECK(result == 1);
}

TEST_CASE("Virtual lifecycle: complete constructor hands parameter cleanup to its base body",
          "[gen][virtual][virtual-lifecycle][exceptions][regression]") {
    auto jit = gen_jit(R"SRC(
        module virtual_lifecycle_parameter_handoff;
        tokenLive : int = 0;
        valueLive : int = 0;
        baseLive : int = 0;
        struct Token {
            Token() { ++tokenLive; }
            ~Token() { --tokenLive; }
        }
        struct Value {
            Value() { ++valueLive; }
            Value(other : const Value&) { ++valueLive; }
            ~Value() { --valueLive; }
        }
        class Base {
            Base(at : int) { if (at == 1) throw Exception(721); ++baseLive; }
            ~Base() { --baseLive; }
        }
        class Leaf : public Base {
            Leaf() : Base(0) {}
            Leaf(p : Token!, value : Value, at : int) : Base(at) {
                local : int = at;
                if (local == 2) throw Exception(722);
            }
        }
        class Sibling : public Base { Sibling() : Base(0) {} }
        class Diamond : public Leaf, public Sibling { Diamond() : Base(0) {} }
        test(at : int) : int {
            tokenLive = 0; valueLive = 0; baseLive = 0;
            code : int = 0;
            {
                value : Value;
                try { object : Leaf(new Token(), value, at); }
                catch (e : Throwable&) { code = e.getCode(); }
                if (tokenLive != 0 || valueLive != 1 || baseLive != 0) return -1;
            }
            if (valueLive != 0) return -2;
            return at == 0 ? (code == 0 ? 1 : -3) : (code == 720 + at ? 1 : -4);
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)(int)>("test");
    REQUIRE(run);
    for (int at : {0, 1, 2}) {
        INFO("at=" << at);
        CHECK(run(at) == 1);
    }
}

TEST_CASE("Virtual lifecycle: generated copies own resources and unwind base roles once",
          "[gen][virtual][diamond][virtual-lifecycle][copy][exceptions][regression]") {
    const int result = run_virtual_lifecycle(R"SRC(
        module virtual_lifecycle_resource_copy;
        tokenLive : int = 0;
        baseCopies : int = 0;
        failCopy : bool = false;
        struct Token {
            n : int;
            Token(v : int) { n = v; ++tokenLive; }
            ~Token() { --tokenLive; }
        }
        class Base {
        public:
            payload : Token!;
            Base() : payload(new Token(50)) {}
            Base(other : const Base&) : payload(new Token(other.payload.n)) { ++baseCopies; }
        }
        class Leaf : public Base {
            Leaf() {}
            Leaf(other : const Leaf&) -> default;
        }
        class Sibling : public Base {
            Sibling() {}
            Sibling(other : const Sibling&) -> default;
        }
        struct Tail {
            Tail() {}
            Tail(other : const Tail&) { if (failCopy) throw Exception(731); }
        }
        class Diamond : public Leaf, public Sibling {
        public:
            tail : Tail;
            Diamond() {}
            Diamond(other : const Diamond&) -> default;
        }
        test() : int {
            tokenLive = 0; baseCopies = 0; failCopy = false;
            {
                source : Diamond;
                {
                    copy : Diamond(source);
                    if (baseCopies != 1 || tokenLive != 2) return -1;
                    if (copy.payload == source.payload) return -2;
                    copy.payload->n = 60;
                    if (source.payload->n != 50) return -3;
                }
                if (tokenLive != 1) return -4;
                failCopy = true;
                code : int = 0;
                try { copy : Diamond(source); }
                catch (e : Throwable&) { code = e.getCode(); }
                if (code != 731 || tokenLive != 1 || baseCopies != 2) return -5;
                failCopy = false;
            }
            return tokenLive == 0 ? 1 : -6;
        }
    )SRC", "test");
    CHECK(result == 1);
}

TEST_CASE("Virtual lifecycle: base-body dispatch follows the live shared receiver",
          "[gen][virtual][virtual-lifecycle][constructor-dispatch][regression]") {
    auto comp = compile_model_with_stdlib(R"SRC(
        module virtual_lifecycle_body_dispatch;
        leafSeen : int = 0;
        siblingSeen : int = 0;
        topSeen : int = 0;
        class Base {
        public:
            n : int;
            Base(v : int) : n(v) {}
            read() : int { return n; }
        }
        class Leaf : public Base {
        public:
            Leaf() : Base(73) { leafSeen = probeLeaf(this); }
        }
        class Sibling : public Base {
        public:
            Sibling() : Base(9) { siblingSeen = probeSibling(this); }
        }
        class Diamond : public Leaf, public Sibling {
            Diamond() : Base(91) {}
        }
        class Middle : public Leaf { Middle() : Base(81) {} }
        class Top : public Middle, public Sibling {
            Top() : Base(101) { topSeen = probeLeaf(this); }
        }
        @ffi::Extern("C") probeLeaf(value : Leaf&) : int;
        @ffi::Extern("C") probeSibling(value : Sibling&) : int;
        observeLeaf(value : Leaf&) : int { return value.read(); }
        observeSibling(value : Sibling&) : int { return value.read(); }
        test() : int {
            { value : Leaf; if (leafSeen != 73) return -1; }
            {
                value : Diamond;
                if (leafSeen != 91 || siblingSeen != 91) return -2;
                if (observeLeaf(value) != 91 || observeSibling(value) != 91) return -3;
            }
            {
                value : Top;
                if (leafSeen != 101 || siblingSeen != 101 || topSeen != 101) return -4;
                if (probeLeaf(value) != 101 || probeSibling(value) != 101) return -5;
            }
            return 1;
        }
    )SRC");
    REQUIRE(comp);
    auto& module = comp->get_context_for_test()->module();
    struct probe_spec { const char* owner; const char* name; };
    for (const auto& spec : {probe_spec{"Leaf", "probeLeaf"}, probe_spec{"Sibling", "probeSibling"}}) {
        auto owner = find_klass(comp, spec.owner);
        REQUIRE(owner);
        auto vptr = owner->get_struct_type()->get_member("__vptr__");
        REQUIRE(vptr);
        auto table = owner->get_vtable();
        REQUIRE(table);
        auto* probe = module.getFunction(spec.name);
        REQUIRE(probe);
        REQUIRE(probe->isDeclaration());
        bool found = false;
        for (const auto& entry : table->entries) {
            if (!entry.func || entry.func->get_short_name() != "read") continue;
            found = true;
            // Exercise the published primary-table ABI, not K's owner-typed call adaptation.
            llvm::IRBuilder<> builder(llvm::BasicBlock::Create(module.getContext(), "entry", probe));
            auto* pointer = builder.getPtrTy();
            auto* receiver = probe->getArg(0);
            auto* table_address = builder.CreateStructGEP(
                owner->get_struct_type()->get_llvm_type(), receiver, vptr->index);
            auto* table_pointer = builder.CreateLoad(pointer, table_address);
            auto* slot = builder.CreateStructGEP(table->llvm_type, table_pointer, entry.slot_index + 1);
            auto* target = builder.CreateLoad(pointer, slot);
            auto* signature = llvm::FunctionType::get(builder.getInt32Ty(), {pointer}, false);
            builder.CreateRet(builder.CreateCall(signature, target, {receiver}));
            break;
        }
        REQUIRE(found);
    }
    REQUIRE(comp->verify_gen_code());
    auto jit = comp->to_jit();
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(run);
    CHECK(run() == 1);
}

TEST_CASE("Virtual lifecycle: standalone base initializer checks its declared exception contract",
          "[gen][virtual][virtual-lifecycle][contract][regression]") {
    const bool allowed = GENERATE(false, true);
    INFO("allowed=" << allowed);
    const std::string source = std::string(R"SRC(
        module virtual_lifecycle_contract;
        class Failure : public Exception { Failure() : Exception(713) {} }
        class Other : public Exception {}
        class Root { Root() throws(Failure) { throw Failure(); } }
        class Leaf : public Root { Leaf() throws()SRC")
        + (allowed ? "Failure" : "Other") + R"SRC() {} }
        class Sibling : public Root { Sibling() throws(Failure) {} }
        class Diamond : public Leaf, public Sibling { Diamond() throws(Throwable) {} }
        test() : int {
            try { value : Leaf; }
            catch (e : Failure&) { return e.getCode(); }
            return -1;
        }
    )SRC";
    if (allowed) {
        CHECK(run_virtual_lifecycle(source, "test") == 713);
    } else {
        REQUIRE_THROWS_AS(gen_jit_throws(source, false, false), k::log::compiler_error);
    }
}

TEST_CASE("Virtual lifecycle: constructors dispatch through an abstract shared base",
          "[gen][virtual][diamond][vptr][regression]") {
    const bool optimize = GENERATE(false, true);
    INFO("optimize=" << optimize);
    const auto* source = R"SRC(
        module virtual_ctor_shared_dispatch;
        inRoot : int;
        inLeft : int;
        inBody : int;
        abstract class Root {
            public:
            Root() { inRoot = inherited(); }
            abstract value() : int;
            inherited() : int { return 7; }
        }
        read(root : Root&) : int { return root.value(); }
        inExtra : int;
        class Extra {
            public:
            Extra() {}
            kind() : int { return 5; }
        }
        readExtra(extra : Extra&) : int { return extra.kind(); }
        class Left : public Root, public Extra {
            public:
            Left() {
                if (inRoot == 7) inLeft = 1;
                inExtra = readExtra(this);
            }
            override value() : int { return 2; }
            override kind() : int { return 6; }
        }
        class Right : public Root {
            public:
            Right() {}
            override value() : int { return 3; }
        }
        class Diamond : public Left, public Right {
            public:
            Diamond() { inBody = read(this); }
            override value() : int { return 4; }
        }
        single() : int {
            seen : int = 0;
            left : Left;
            seen = read(left);
            if (inRoot != 7 || inLeft != 1 || inExtra != 6) return 0;
            return seen;
        }
        shared() : int {
            inRoot = 0;
            d : Diamond;
            if (inRoot != 7) return 0;
            return inBody * 10 + read(d);
        }
    )SRC";
    CHECK(run_virtual_lifecycle(source, "single", optimize) == 2);
    CHECK(run_virtual_lifecycle(source, "shared", optimize) == 44);
}

TEST_CASE("Virtual lifecycle: constructor dispatch in mismatched shared diamond layout",
          "[gen][virtual][diamond][vptr][regression]") {
    const bool optimize = GENERATE(false, true);
    INFO("optimize=" << optimize);
    // Reproducer for the "mismatched shared diamonds" bug:
    // When Left's C2 constructor runs inside Diamond, the shared Root base is
    // at a different offset than in a complete Left object. The previous
    // behavior skipped vptr re-install in this case, causing read(this) in
    // Left()'s constructor body to dispatch to Root.value() (returns 1)
    // instead of Left.value() (returns 2).
    //
    // C2 receives a construction-context record for Diamond. It installs
    // primary and secondary tables with Diamond-layout thunks, so read(this)
    // dispatches to Left.value() (returns 2) during construction and to
    // Diamond.value() (returns 4) after construction.
    const auto* source = R"SRC(
        module virtual_ctor_mismatched_diamond;
        inLeft : int;
        class Root {
            Root() {}
            value() : int { return 1; }
        }
        read(root : Root&) : int { return root.value(); }
        class Left : public Root {
            Left() { inLeft = read(this); }
            override value() : int { return 2; }
        }
        class Right : public Root {
            Right() {}
            override value() : int { return 3; }
        }
        class Diamond : public Left, public Right {
            Diamond() {}
            override value() : int { return 4; }
        }
        test() : int {
            inLeft = 0;
            d : Diamond;
            // During Left()'s construction inside Diamond, read(this) should
            // dispatch to Left.value() (returns 2), not Root.value() (returns 1).
            // After construction, read(d) should dispatch to Diamond.value() (returns 4).
            if (inLeft != 2) return 0;
            return read(d);
        }
    )SRC";
    // inLeft should be 2 (Left's override during construction), and read(d)
    // should return 4 (Diamond's override after construction).
    CHECK(run_virtual_lifecycle(source, "test", optimize) == 4);
}

TEST_CASE("Virtual lifecycle: copy construction preserves the containing construction view",
          "[gen][virtual][diamond][vptr][copy][regression]") {
    const bool optimize = GENERATE(false, true);
    INFO("optimize=" << optimize);
    const auto* source = R"SRC(
        module virtual_ctor_copy_context;
        inLeft : int;
        class Root {
            Root() {}
            Root(other : const Root&) {}
            value() : int { return 1; }
        }
        read(root : Root&) : int { return root.value(); }
        class Left : public Root {
            Left() {}
            Left(other : const Left&) : Root(other) { inLeft = read(this); }
            override value() : int { return 2; }
        }
        class Right : public Root {
            Right() {}
            Right(other : const Right&) : Root(other) {}
            override value() : int { return 3; }
        }
        class Diamond : public Left, public Right {
            Diamond() {}
            Diamond(other : const Diamond&) : Root(other), Left(other), Right(other) {}
            override value() : int { return 4; }
        }
        test() : int {
            inLeft = 0;
            original : Diamond;
            copy : Diamond(original);
            if (inLeft != 2) return 0;
            return read(copy);
        }
    )SRC";
    CHECK(run_virtual_lifecycle(source, "test", optimize) == 4);
}

TEST_CASE("Virtual lifecycle: inner C2 copy binds the enclosing parent",
          "[gen][virtual][diamond][vptr][copy][nested][regression]") {
    const bool optimize = GENERATE(false, true);
    INFO("optimize=" << optimize);
    const auto* source = R"SRC(
        module virtual_ctor_inner_copy_context;
        class Root {
        public:
            Root() {}
            Root(other : const Root&) {}
            value() : int { return 1; }
        }
        read(root : Root&) : int { return root.value(); }
        class Left : public Root {
        public:
            Left() : Root() {}
            Left(other : const Left&) : Root(other) {}
            override value() : int { return 2; }
        }
        class Right : public Root {
        public:
            Right() : Root() {}
            Right(other : const Right&) : Root(other) {}
            override value() : int { return 3; }
        }
        class Outer {
        public:
            outer_value : int = 55;
            Outer() {}
            class Inner : public Left, public Right {
            public:
                Inner() : Root(), Left(), Right() {}
                Inner(other : const Inner&) : Root(other), Left(other), Right(other) {}
                parentValue() : int { return outer_value; }
            }
            class Derived : public Inner {
            public:
                Derived() : Root(), Inner(__parent__) {}
                Derived(other : const Derived&) : Root(other), Inner(__parent__, other) {}
                override value() : int { return 4; }
            }
            run() : int {
                original : Derived;
                copy : Derived(original);
                if (copy.parentValue() != 55) return 1;
                return read(copy) == 4 ? 42 : 2;
            }
        }
        test() : int {
            outer : Outer;
            return outer.run();
        }
    )SRC";
    CHECK(run_virtual_lifecycle(source, "test", optimize) == 42);
}

TEST_CASE("Virtual lifecycle: nested construction contexts preserve the outer layout",
          "[gen][virtual][diamond][vptr][regression]") {
    const bool optimize = GENERATE(false, true);
    INFO("optimize=" << optimize);
    const auto* source = R"SRC(
        module virtual_ctor_nested_context;
        inLeft : int;
        inMiddle : int;
        inTop : int;
        class Root {
            Root() {}
            value() : int { return 1; }
        }
        read(root : Root&) : int { return root.value(); }
        class Left : public Root {
            Left() { inLeft = read(this); }
            override value() : int { return 2; }
        }
        class Right : public Root {
            Right() {}
            override value() : int { return 3; }
        }
        class Middle : public Left {
            Middle() { inMiddle = read(this); }
            override value() : int { return 5; }
        }
        class Top : public Middle, public Right {
            Top() { inTop = read(this); }
            override value() : int { return 6; }
        }
        middle() : int {
            inLeft = 0;
            inMiddle = 0;
            m : Middle;
            if (inLeft != 2 || inMiddle != 5) return 0;
            return read(m);
        }
        top() : int {
            inLeft = 0;
            inMiddle = 0;
            inTop = 0;
            t : Top;
            if (inLeft != 2 || inMiddle != 5 || inTop != 6) return 0;
            return read(t);
        }
    )SRC";
    CHECK(run_virtual_lifecycle(source, "middle", optimize) == 5);
    CHECK(run_virtual_lifecycle(source, "top", optimize) == 6);
}

TEST_CASE("Virtual lifecycle: abstract shared and secondary bases use construction tables",
          "[gen][virtual][diamond][vptr][regression]") {
    const bool optimize = GENERATE(false, true);
    INFO("optimize=" << optimize);
    const auto* source = R"SRC(
        module virtual_ctor_abstract_secondary;
        inLeft : int;
        inExtra : int;
        inBody : int;
        abstract class Root {
            Root() {}
            abstract value() : int;
        }
        abstract class Extra {
            Extra() {}
            abstract kind() : int;
        }
        read(root : Root&) : int { return root.value(); }
        readExtra(extra : Extra&) : int { return extra.kind(); }
        class Left : public Root, public Extra {
            Left() {
                inLeft = read(this);
                inExtra = readExtra(this);
            }
            override value() : int { return 2; }
            override kind() : int { return 6; }
        }
        class Right : public Root {
            Right() {}
            override value() : int { return 3; }
        }
        class Diamond : public Left, public Right {
            Diamond() { inBody = read(this); }
            override value() : int { return 4; }
            override kind() : int { return 7; }
        }
        test() : int {
            inLeft = 0;
            inExtra = 0;
            inBody = 0;
            d : Diamond;
            if (inLeft != 2 || inExtra != 6 || inBody != 4) return 0;
            return read(d) * 10 + readExtra(d);
        }
    )SRC";
    CHECK(run_virtual_lifecycle(source, "test", optimize) == 47);
}
