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
 * Tests for K language owner ('!') / new / delete dynamic allocation.
 *
 * Tests covered:
 *  - Parser: owner type specifier '!' recognized
 *  - new of a primitive type, owner variable, explicit delete
 *  - new of a primitive type, no delete: scope auto-cleanup
 *  - new twice + delete null owner: no crash
 *  - new struct with ctor/dtor: ctor called on new, dtor+free on delete
 *  - owner auto-destroy at scope exit calls dtor
 *  - owner assigned to observer pointer
 *  - owner move semantics: return, variable init, assignment, null, parameter, chain
 *  - owner → indirection observer (*, ~, ^, &) for primitives and structs
 *  - new/delete of class type (vtable + virtual-dispatch methods)
 *  - owner in nested block scope: dtor at inner scope exit, not outer
 *  - multiple owners at same scope: cleanup in reverse declaration order
 *
 *  Warning 0x5010 — result of 'new' immediately discarded:
 *  - bare new struct expression statement: ctor+dtor both called
 *  - bare new primitive expression statement: no leak
 *  - function returning owner, result discarded: ctor+dtor called
 *  - bare new array expression statement: elements allocated and freed
 *
 *  Error tests:
 *  - Error 0x0117: delete applied to non-owner type
 *  - Error 0x0114: new on abstract class
 */

#include <catch2/catch_all.hpp>

#include "helpers.hpp"

// ─────────────────────────────────────────────────────────────────────────────
// Parser tests: owner type specifier
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("Parse owner type specifier '!'", "[parser][owner]") {
    SECTION("Variable declaration with owner type and explicit delete") {
        test_logger logger;
        k::parse::parser parser(logger);
        k::source src(R"SRC(
            module gen_owner_01;
            foo() : void {
                x : int! = new int(42);
                delete x;
            }
        )SRC");
        parser.parse(src);
        auto unit = parser.parse_unit();
        REQUIRE(unit);
        REQUIRE_FALSE(logger.has_error());
    }

    SECTION("Owner variable without explicit delete (auto-cleanup)") {
        test_logger logger;
        k::parse::parser parser(logger);
        k::source src(R"SRC(
            module gen_owner_02;
            foo() : void {
                x : int! = new int(0);
            }
        )SRC");
        parser.parse(src);
        auto unit = parser.parse_unit();
        REQUIRE(unit);
        REQUIRE_FALSE(logger.has_error());
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// JIT execution tests
// Symbol name convention: _KFN<namelen><funcname><modulelen><module>Ev
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("explicit owner upcast arguments transfer the original source slot",
          "[gen][owner][owner-cast][cast][class][jit]") {
    auto jit = gen_jit(R"SRC(
        module owner_cast_args;

        trace : int = 0;
        destroyedValue : int = 0;
        class Padding {
            public padding : long = 123;
        }
        class Base {
            public baseValue : int = 37;
            ~Base() { trace = trace * 10 + 1; }
            read() : int { return baseValue; }
        }
        class Derived : public Padding, public Base {
            public derivedValue : int = 19;
            ~Derived() {
                destroyedValue = derivedValue;
                trace = trace * 10 + 2;
            }
            override read() : int { return baseValue; }
        }
        struct Holder {
            value : Base!;
            store(incoming : Base!) : void { value = incoming; }
        }
        struct Source {
            value : Derived!;
        }

        test(kind : int) : int {
            trace = 0;
            destroyedValue = 0;
            retained : Holder;
            {
                if (kind == 2) {
                    source : Source;
                    source.value = new Derived();
                    retained.store((Base!)source.value);
                    if (source.value != null) { return -2; }
                } else if (kind == 4) {
                    retained.store((Base!)new Derived());
                } else {
                    local : Derived! = new Derived();
                    observer : Derived* = local;
                    if (kind == 0) {
                        retained.store((Base!)local);
                    } else if (kind == 1) {
                        retained.store((Base!)(Derived!)local);
                    } else {
                        slot : Derived!* = &local;
                        retained.store((Base!)*slot);
                    }
                    if (local != null) { return -3; }
                    if (observer == null) { return -4; }
                    if (observer->derivedValue != 19) { return -5; }
                }
            }
            if (trace != 0) { return -6; }
            result : int = retained.value->read();
            delete retained.value;
            return result * 10000 + trace * 100 + destroyedValue;
        }

        borrow() : int {
            trace = 0;
            destroyedValue = 0;
            result : int = 0;
            {
                local : Derived! = new Derived();
                pointer : Base* = (Base*)local;
                readonly : const Base* = (const Base*)local;
                link : Base+ = (Base+)local;
                if (local == null) { return -1; }
                result = pointer->baseValue + readonly->baseValue + link->baseValue;
                if (trace != 0) { return -2; }
            }
            return result * 10000 + trace * 100 + destroyedValue;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)(int)>("_KFN15owner_cast_args4testEi");
    auto borrow = jit->lookup_symbol<int(*)()>("_KFN15owner_cast_args6borrowEv");
    REQUIRE(test);
    REQUIRE(borrow);
    for (int kind = 0; kind != 5; ++kind) {
        CAPTURE(kind);
        CHECK(test(kind) == 372119);
    }
    CHECK(borrow() == 1112119);
}

TEST_CASE("implicit owner upcasts in initialization and assignment adjust to the base subobject",
          "[gen][owner][owner-cast][cast][class][jit]") {
    auto jit = gen_jit(R"SRC(
        module owner_implicit_upcast;

        trace : int = 0;
        destroyedValue : int = 0;
        class Padding {
            public padding : long = 123;
        }
        class Base {
            public baseValue : int = 37;
            ~Base() { trace = trace * 10 + 1; }
            read() : int { return baseValue; }
        }
        class Derived : public Padding, public Base {
            public derivedValue : int = 19;
            ~Derived() {
                destroyedValue = derivedValue;
                trace = trace * 10 + 2;
            }
            override read() : int { return baseValue; }
        }

        test(kind : int) : int {
            trace = 0;
            destroyedValue = 0;
            result : int = 0;
            {
                if (kind == 0) {
                    o : Base! = new Derived();
                    result = o->baseValue + o->read() - 37;
                } else if (kind == 1) {
                    d : Derived! = new Derived();
                    o : Base! = d;
                    if (d != null) { return -1; }
                    result = o->baseValue + o->read() - 37;
                } else if (kind == 2) {
                    o : Base!;
                    o = new Derived();
                    result = o->baseValue + o->read() - 37;
                } else {
                    d : Derived! = new Derived();
                    o : Base!;
                    o = d;
                    if (d != null) { return -1; }
                    result = o->baseValue + o->read() - 37;
                }
            }
            return result * 10000 + trace * 100 + destroyedValue;
        }

        reassign() : int {
            trace = 0;
            o : Base! = new Derived();
            o = new Derived();
            if (trace != 21) { return -1; }
            return o->baseValue;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)(int)>("_KFN21owner_implicit_upcast4testEi");
    auto reassign = jit->lookup_symbol<int(*)()>("_KFN21owner_implicit_upcast8reassignEv");
    REQUIRE(test);
    REQUIRE(reassign);
    for (int kind = 0; kind != 4; ++kind) {
        CAPTURE(kind);
        CHECK(test(kind) == 372119);
    }
    CHECK(reassign() == 37);
}

TEST_CASE("template owner members are destroyed once in reverse declaration order",
          "[gen][owner][template][jit][lifecycle]") {
    auto jit = gen_jit(R"SRC(
        module owner_members;

        trace : int = 0;
        struct Leaf {
            id : int;
            Leaf(value : int) : id(value) {}
            ~Leaf() { trace = trace * 10 + id; }
        }

        template<typename T>
        struct Holder {
            first : T!;
            second : T!;
            Holder(a : T!, b : T!) : first(a), second(b) {}
            ~Holder() {}
        }

        test(clearSecond : bool) : int {
            trace = 0;
            {
                holder : Holder<Leaf>(new Leaf(1), new Leaf(2));
                if (clearSecond) {
                    delete holder.second;
                }
            }
            return trace;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)(bool)>("_KFN13owner_members4testEb");
    REQUIRE(test);
    CHECK(test(false) == 21);
    CHECK(test(true) == 21);
}

TEST_CASE("new/delete primitive: explicit delete returns value", "[gen][owner][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_03;
        test_new_delete() : int {
            p : int! = new int(99);
            v : int = *p;
            delete p;
            return v;
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    // _KFN12__own_prim__15test_new_deleteEv
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_0315test_new_deleteEv");
    REQUIRE(fn);
    REQUIRE(fn() == 99);
}

TEST_CASE("new/delete: scope auto-cleanup (no explicit delete)", "[gen][owner][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_04;
        test_scope_cleanup() : int {
            p : int! = new int(42);
            return *p;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_0418test_scope_cleanupEv");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

TEST_CASE("delete null owner: no-op, no crash", "[gen][owner][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_05;
        test_delete_null() : int {
            p : int! = new int(7);
            delete p;
            delete p;
            return 1;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_0516test_delete_nullEv");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("new struct with ctor/dtor: ctor called, dtor+free on delete", "[gen][owner][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_06;

        g_count : int = 0;

        struct Box {
            value : int = 0;
            Box(v: int) {
                value = v;
                ++g_count;
            }
            ~Box() {
                --g_count;
            }
        }

        test_box() : int {
            b : Box! = new Box(10);
            sum : int = g_count * 100 + (*b).value;
            delete b;
            return sum * 10 + g_count;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_068test_boxEv");
    REQUIRE(fn);
    // g_count=1 when inside, value=10 → sum=110, after delete g_count=0 → result=1100
    REQUIRE(fn() == 1100);
}

TEST_CASE("owner auto-destroy at scope exit calls dtor", "[gen][owner][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_07;

        g_dtor : int = 0;

        struct Widget {
            Widget() {}
            ~Widget() {
                ++g_dtor;
            }
        }

        test_auto_dtor() : int {
            w : Widget! = new Widget();
            return 0;
        }

        run() : int {
            test_auto_dtor();
            return g_dtor;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_073runEv");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("owner assigned to observer pointer", "[gen][owner][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_08;
        test_observer() : int {
            p : int! = new int(55);
            obs : int* = p;
            return *obs;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_0813test_observerEv");
    REQUIRE(fn);
    REQUIRE(fn() == 55);
}

// =============================================================================
// Phase 6: Owner move semantics — return, variable init, assignment, null
// =============================================================================

// -----------------------------------------------------------------------------
// Owner as function return value: transfers ownership to the caller.
// The callee's local alloca is nulled out; scope cleanup is a no-op.
// -----------------------------------------------------------------------------
TEST_CASE("Owner return value: ownership transferred to caller", "[gen][owner][move][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_09;

        g_dtors : int = 0;

        struct Box {
            v : int = 0;
            Box(x: int) { v = x; }
            ~Box() { ++g_dtors; }
        }

        make_box(x: int) : Box! {
            b : Box! = new Box(x);
            return b;       // <-- ownership transfer: b nulled out, no cleanup in callee
        }

        test_ret() : int {
            b : Box! = make_box(42);
            result : int = b->v * 100 + g_dtors;
            delete b;
            return result * 10 + g_dtors;
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_098test_retEv");
    REQUIRE(fn);
    // Inside test_ret: b->v=42, g_dtors=0 (callee dtor NOT called) → result=4200
    // After delete b: g_dtors=1 → result*10+1 = 42001
    REQUIRE(fn() == 42001);
}

// -----------------------------------------------------------------------------
// Owner variable initialisation from another owner: move semantics.
// Source becomes null after init; scope cleanup of source is a no-op.
// -----------------------------------------------------------------------------
TEST_CASE("Owner variable init from another owner (move)", "[gen][owner][move][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_10;

        g_count : int = 0;

        struct Cnt {
            Cnt() { ++g_count; }
            ~Cnt() { --g_count; }
        }

        test_init_move() : int {
            a : Cnt! = new Cnt();   // g_count = 1
            b : Cnt! = a;           // move: a becomes null, b owns; g_count still 1
            delete b;               // dtor: g_count = 0
            return g_count;         // a's cleanup: noop (null), so g_count stays 0
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_1014test_init_moveEv");
    REQUIRE(fn);
    REQUIRE(fn() == 0);
}

// -----------------------------------------------------------------------------
// Owner assignment (a = b): delete old object, transfer ownership from b to a.
// b becomes null; old object of a is destroyed.
// -----------------------------------------------------------------------------
TEST_CASE("Owner assignment: old object deleted, new ownership transferred", "[gen][owner][move][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_11;

        g_id : int = 0;
        g_last_dtor : int = 0;

        struct Tagged {
            id : int = 0;
            Tagged(i: int) { id = i; ++g_id; }
            ~Tagged() { g_last_dtor = id; --g_id; }
        }

        test_assign() : int {
            a : Tagged! = new Tagged(1);    // a.id=1, g_id=1
            b : Tagged! = new Tagged(2);    // b.id=2, g_id=2
            a = b;                          // delete a(1): g_last_dtor=1, g_id=1; a=b's ptr; b=null
            result : int = a->id * 1000 + g_last_dtor * 10 + g_id;
            delete a;
            return result;
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_1111test_assignEv");
    REQUIRE(fn);
    // a->id=2, g_last_dtor=1, g_id=1 → result=2000+10+1=2011
    REQUIRE(fn() == 2011);
}

// -----------------------------------------------------------------------------
// Null assignment to owner: delete the current object and set to null.
// -----------------------------------------------------------------------------
TEST_CASE("Null assignment to owner: deletes object", "[gen][owner][move][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_12;

        g_dtors : int = 0;

        struct Widget {
            Widget() {}
            ~Widget() { ++g_dtors; }
        }

        test_null_assign() : int {
            w : Widget! = new Widget();
            before : int = g_dtors;     // 0
            w = null;                   // delete w: g_dtors=1; w=null
            after : int = g_dtors;
            return before * 10 + after;
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_1216test_null_assignEv");
    REQUIRE(fn);
    // before=0, after=1 → 0*10+1 = 1
    REQUIRE(fn() == 1);
}

// -----------------------------------------------------------------------------
// Owner as function parameter: ownership transferred into function.
// Callee's scope cleanup runs the dtor; caller's alloca is null after call.
// -----------------------------------------------------------------------------
TEST_CASE("Owner as function parameter: ownership transferred", "[gen][owner][move][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_13;

        g_dtors : int = 0;

        struct Obj {
            Obj() {}
            ~Obj() { ++g_dtors; }
        }

        consume(o : Obj!) {
            // o is owned here; goes out of scope → dtor called
        }

        test_param() : int {
            o : Obj! = new Obj();
            consume(o);         // ownership transferred; o becomes null in caller
            // no double-free: o is null here, scope cleanup is no-op
            return g_dtors;     // dtor called exactly once (inside consume)
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_1310test_paramEv");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

// -----------------------------------------------------------------------------
// Chain: make → pass → consume: dtor called exactly once.
// -----------------------------------------------------------------------------
TEST_CASE("Owner chain: make → pass → consume, dtor called once", "[gen][owner][move][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_14;

        g_ctors : int = 0;
        g_dtors : int = 0;

        struct Token {
            Token() { ++g_ctors; }
            ~Token() { ++g_dtors; }
        }

        make_token() : Token! {
            return new Token();
        }

        consume_token(t : Token!) {
            // t goes out of scope here
        }

        test_chain() : int {
            consume_token(make_token());
            return g_ctors * 10 + g_dtors;  // 1 ctor, 1 dtor → 11
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_1410test_chainEv");
    REQUIRE(fn);
    REQUIRE(fn() == 11);
}

// -----------------------------------------------------------------------------
// Pointer (*): nullable observer — already the baseline test above.
// This dedicated test exercises read AND write through the pointer.
// -----------------------------------------------------------------------------
TEST_CASE("Owner to pointer observer: read and write", "[gen][owner][indirection][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_15;
        test_ptr() : int {
            p : int! = new int(10);
            obs : int* = p;
            *obs = 42;
            result : int = *p;
            delete p;
            return result;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_158test_ptrEv");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

// -----------------------------------------------------------------------------
// Link (~): mutable, non-null observer.
// Assigning owner to a link transmits the address; write through link
// modifies the owned object.
// -----------------------------------------------------------------------------
TEST_CASE("Owner to link observer: read and write", "[gen][owner][indirection][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_16;
        test_link() : int {
            p : int! = new int(7);
            lnk : int+ = p;
            *lnk = 99;
            result : int = *p;
            delete p;
            return result;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_169test_linkEv");
    REQUIRE(fn);
    REQUIRE(fn() == 99);
}

// -----------------------------------------------------------------------------
// Pin (^): immutable, nullable observer.
// Assigning owner to a pin transmits the address; pin is read-only.
// -----------------------------------------------------------------------------
TEST_CASE("Owner to pin observer: read", "[gen][owner][indirection][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_17;
        test_pin() : int {
            p : int! = new int(33);
            pin : int? = p;
            result : int = *pin;
            delete p;
            return result;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_178test_pinEv");
    REQUIRE(fn);
    REQUIRE(fn() == 33);
}

// -----------------------------------------------------------------------------
// Reference (&): non-null, transparent observer.
// Dereferencing a owner gives a reference; passing that reference to a
// sub-function checks that the address is correctly forwarded.
// -----------------------------------------------------------------------------
TEST_CASE("Owner to reference observer: read", "[gen][owner][indirection][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_18;

        read_ref(r : int&) : int {
            return r;
        }

        test_ref() : int {
            p : int! = new int(77);
            result : int = read_ref(*p);
            delete p;
            return result;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_188test_refEv");
    REQUIRE(fn);
    REQUIRE(fn() == 77);
}

// =============================================================================
// Owner → indirection observer tests on struct types
// =============================================================================

TEST_CASE("Owner<struct> to pointer observer: read field", "[gen][owner][indirection][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_19;

        struct Point {
            x : int = 0;
            y : int = 0;
            Point(ax: int, ay: int) { x = ax; y = ay; }
        }

        test_ptr_struct() : int {
            p : Point! = new Point(3, 4);
            obs : Point* = p;
            result : int = obs->x * 10 + obs->y;
            delete p;
            return result;
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    auto fn_ptr = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_1915test_ptr_structEv");
    REQUIRE(fn_ptr);
    CHECK(fn_ptr() == 34);
}

TEST_CASE("Owner<struct> to link observer: read and write field", "[gen][owner][indirection][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_20;

        struct Point {
            x : int = 0;
            y : int = 0;
            Point(ax: int, ay: int) { x = ax; y = ay; }
        }

        test_link_struct() : int {
            p : Point! = new Point(5, 6);
            lnk : Point+ = p;
            lnk->x = 9;
            result : int = p->x * 10 + p->y;
            delete p;
            return result;
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    auto fn_link = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_2016test_link_structEv");
    REQUIRE(fn_link);
    CHECK(fn_link() == 96);
}

TEST_CASE("Owner<struct> to pin observer: read field", "[gen][owner][indirection][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_21;

        struct Point {
            x : int = 0;
            y : int = 0;
            Point(ax: int, ay: int) { x = ax; y = ay; }
        }

        test_pin_struct() : int {
            p : Point! = new Point(7, 8);
            pin : Point? = p;
            result : int = pin->x * 10 + pin->y;
            delete p;
            return result;
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    auto fn_pin = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_2115test_pin_structEv");
    REQUIRE(fn_pin);
    CHECK(fn_pin() == 78);
}

// -----------------------------------------------------------------------------
// Owner keeps ownership after observer assignment:
// Deleting the owner after reading through an observer must not crash.
// -----------------------------------------------------------------------------
TEST_CASE("Owner keeps ownership after observer assignment", "[gen][owner][indirection][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_22;

        g_dtors : int = 0;

        struct Tracked {
            Tracked() {}
            ~Tracked() { ++g_dtors; }
        }

        test() : int {
            owner : Tracked! = new Tracked();
            obs_ptr  : Tracked* = owner;
            obs_pin  : Tracked? = owner;
            delete owner;
            return g_dtors;
        }
    )SRC");
    REQUIRE(jit);
    std::string mod = "gen_owner_22";
    std::string fn  = "test";
    auto sym = "_KFN" + std::to_string(mod.size()) + mod
               + std::to_string(fn.size()) + fn + "Ev";
    auto fn_ptr = jit->lookup_symbol<int(*)()>(sym);
    REQUIRE(fn_ptr);
    // dtor called exactly once (by explicit delete, not by observers)
    REQUIRE(fn_ptr() == 1);
}

// =============================================================================
// Class type with vtable: new/delete
// =============================================================================

// -----------------------------------------------------------------------------
// 'new' of a class type — verifies that the vtable pointer is properly
// initialised by the constructor and that virtual dispatch through '->'
// works correctly on an owned object.  The destructor is also tested.
// -----------------------------------------------------------------------------
TEST_CASE("new/delete of class type: ctor, virtual method, dtor", "[gen][owner][class][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_23;

        g_dtors : int = 0;

        class Counter {
            count : int;
            Counter(n : int) : count(n) {}
            ~Counter() { ++g_dtors; }
            get() : int { return count; }
        }

        test_class() : int {
            c : Counter! = new Counter(42);
            v : int = c->get();
            delete c;
            return v * 10 + g_dtors;
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    // _KFN13__own_class__10test_classEv
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_2310test_classEv");
    REQUIRE(fn);
    // c->get() == 42, after explicit delete g_dtors == 1 → 42*10+1 = 421
    REQUIRE(fn() == 421);
}

// =============================================================================
// Scope and ordering
// =============================================================================

// -----------------------------------------------------------------------------
// Owner declared inside an inner block '{ ... }' must be destroyed when that
// inner block exits, not when the enclosing function returns.
// -----------------------------------------------------------------------------
TEST_CASE("Owner in nested block: dtor called at inner scope exit", "[gen][owner][scope][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_24;

        g_dtors : int = 0;

        struct Item {
            Item()  {}
            ~Item() { ++g_dtors; }
        }

        test_nested() : int {
            before : int = g_dtors;   // 0
            {
                w : Item! = new Item();
                // w goes out of scope here → dtor called
            }
            after : int = g_dtors;    // 1
            return before * 10 + after;
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    // _KFN20__own_nested_block__11test_nestedEv
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_2411test_nestedEv");
    REQUIRE(fn);
    // before=0, after=1 → 0*10+1 = 1
    REQUIRE(fn() == 1);
}

// -----------------------------------------------------------------------------
// When multiple owners coexist in the same scope, they must be destroyed in
// reverse declaration order (last declared is first destroyed).
// -----------------------------------------------------------------------------
TEST_CASE("Multiple owners at scope exit: cleanup in reverse declaration order", "[gen][owner][scope][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module gen_owner_25;

        g_order : int = 0;

        struct First  { First()  {} ~First()  { g_order = g_order * 10 + 1; } }
        struct Second { Second() {} ~Second() { g_order = g_order * 10 + 2; } }

        test_order() : int {
            a : First!  = new First();
            b : Second! = new Second();
            return 0;
            // scope exit: b destroyed first -> g_order = 0*10+2 = 2
            //             a destroyed next  -> g_order = 2*10+1 = 21
        }

        run() : int {
            test_order();
            return g_order;   // 21
        }
    )SRC", /*dump=*/false);
    REQUIRE(jit);
    // _KFN19__own_multi_order__3runEv
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_253runEv");
    REQUIRE(fn);
    // Second destroyed first: g_order = 2; First destroyed next: g_order = 21
    REQUIRE(fn() == 21);
}

// =============================================================================
// Warning 0x5010: result of 'new' immediately discarded
// =============================================================================

// When 'new Foo()' is used as a bare expression statement, the compiler emits
// Warning 0x5010 and immediately destroys the object after construction.
// This test verifies the semantics: ctor is called, then dtor immediately.

TEST_CASE("Bare new expression statement: ctor+dtor both called (Warning 0x5010 semantics)", "[gen][owner][w5010][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_26;

        g_ctors : int = 0;
        g_dtors : int = 0;

        struct Ephemeral {
            Ephemeral() { ++g_ctors; }
            ~Ephemeral() { ++g_dtors; }
        }

        test() : int {
            new Ephemeral();   // Warning 0x5010: immediately discarded
            return g_ctors * 10 + g_dtors;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_264testEv");
    REQUIRE(fn);
    // ctor called once, dtor called once (immediately after construction)
    REQUIRE(fn() == 11);
}

TEST_CASE("Bare new primitive expression statement: no leak (Warning 0x5010 semantics)", "[gen][owner][w5010][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_27;
        test() : int {
            new int(42);       // Warning 0x5010: allocated then freed immediately
            return 1;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_274testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("Function returning owner, result discarded: ctor+dtor (Warning 0x5010 semantics)", "[gen][owner][w5010][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_28;

        g_ctors : int = 0;
        g_dtors : int = 0;

        struct Temp {
            Temp() { ++g_ctors; }
            ~Temp() { ++g_dtors; }
        }

        make() : Temp! {
            return new Temp();
        }

        test() : int {
            make();            // Warning 0x5010: owner return value discarded
            return g_ctors * 10 + g_dtors;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_284testEv");
    REQUIRE(fn);
    // ctor called once (in make), dtor called once (at expression statement end)
    REQUIRE(fn() == 11);
}

TEST_CASE("Bare new array expression statement: elements allocated and freed (Warning 0x5010 semantics)", "[gen][owner][w5010][jit]") {
    auto jit = gen_jit(R"SRC(
        module gen_owner_29;

        g_ctors : int = 0;
        g_dtors : int = 0;

        struct Item {
            Item() { ++g_ctors; }
            ~Item() { ++g_dtors; }
        }

        test() : int {
            new Item[3]{};     // Warning 0x5010: 3 elements constructed, then all destructed
            return g_ctors * 10 + g_dtors;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN12gen_owner_294testEv");
    REQUIRE(fn);
    // 3 ctors, 3 dtors (all immediate)
    REQUIRE(fn() == 33);
}

// =============================================================================
// Error tests: delete on non-owner, new abstract class
// =============================================================================

TEST_CASE("delete on non-owner type — error 0x0117", "[gen][owner][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module gen_owner_30;
        test() : int {
            x : int = 42;
            p : int* = &x;
            delete p;
            return 0;
        }
    )SRC"));
}

TEST_CASE("new abstract class — error 0x0114", "[gen][owner][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module gen_owner_31;

        abstract class Shape {
            Shape() {}
            abstract area() : int;
        }

        test() : int {
            s : Shape! = new Shape();
            return s->area();
        }
    )SRC"));
}

TEST_CASE("inherited members called through a derived owner use the loaded base subobject",
          "[gen][owner][owner-cast][class][jit]") {
    auto jit = gen_jit(R"SRC(
        module owner_inherited_member_call;

        class Padding {
            public padding : long = 123;
        }
        class Base {
            public baseValue : int = 37;
            read() : int { return baseValue; }
        }
        class Derived : public Padding, public Base {
            public derivedValue : int = 19;
        }

        test() : int {
            d : Derived! = new Derived();
            return d.read() + d.baseValue - 74 + d.derivedValue - 19;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN27owner_inherited_member_call4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 0);
}

TEST_CASE("derived owner lvalue and temporary bind to const base reference without ownership transfer",
          "[gen][owner][owner-cast][class][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_ref_upcast;

        g_dtors : int = 0;

        class Padding {
            public padding : long = 123;
        }
        class Base {
            public baseValue : int = 37;
            read() : int { return baseValue; }
        }
        class Mid : public Padding, public Base {
            public midValue : int = 5;
            ~Mid() { ++g_dtors; }
        }
        class Leaf : public Mid {
            public leafValue : int = 2;
        }

        peek(b : const Base&) : int { return b.baseValue; }
        make() : Leaf! { return new Leaf(); }

        test() : int {
            d : Leaf! = new Leaf();
            r : int = peek(d) + peek(make());       // lvalue, then temporary (destroyed once)
            if (d == null) return -1;               // lvalue still owns its object
            if (g_dtors != 1) return -2;            // only the temporary was destroyed
            return r;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN16owner_ref_upcast4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 74);
}

TEST_CASE("const derived owner does not bind to a mutable base reference",
          "[gen][owner][owner-cast][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module owner_ref_upcast_const;
        class Base { public v : int = 1; }
        class Derived : public Base { }
        take(b : Base&) : int { return b.v; }
        test() : int {
            d : const Derived! = new Derived();
            return take(d);
        }
    )SRC"));
}

TEST_CASE("owner borrowed by reference prefers the exact type over a base reference",
          "[gen][owner][owner-cast][overload][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_ref_exact;

        g_dtors : int = 0;

        class Base { public v : int = 1; }
        class Derived : public Base { ~Derived() { ++g_dtors; } }

        pick(b : const Base&) : int { return 2; }
        pick(d : const Derived&) : int { return 1; }
        only(b : const Base&) : int { return 7; }
        make() : Derived! { return new Derived(); }

        by_param(d : Derived!&) : int { return pick(d); }

        test() : int {
            d : Derived! = new Derived();
            r : int = pick(d) * 100 + pick(make()) * 10 + by_param(d);   // 1 1 1
            r = r * 10 + only(d) - 7 + only(make()) - 7;
            if (d == null) return -1;
            if (g_dtors != 2) return -2;       // both temporaries, not the lvalue
            return r;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN15owner_ref_exact4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 1110);
}

TEST_CASE("derived owner binds to a const base reference through a virtual base",
          "[gen][owner][owner-cast][class][virtual][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_ref_virtual;

        g_dtors : int = 0;

        class A { public a : int = 11; }
        class B : public A { public b : int = 2; }
        class C : public A { public c : int = 3; }
        class D : public B, public C {
            public d : int = 4;
            ~D() { ++g_dtors; }
        }

        read(a : const A&) : int { return a.a; }
        make() : D! { return new D(); }

        test() : int {
            d : D! = new D();
            r : int = read(d) + read(make());
            if (d == null) return -1;
            if (g_dtors != 1) return -2;
            return r;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN17owner_ref_virtual4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 22);
}

TEST_CASE("const derived owner binds to a const base reference but ranks below observer upcasts",
          "[gen][owner][owner-cast][overload][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_ref_const_rank;

        class Base { public v : int = 5; }
        class Derived : public Base { }

        cref(b : const Base&) : int { return b.v; }
        rank(b : Base&) : int { return 3; }
        rank(b : Base*) : int { return 2; }
        rank(b : Base+) : int { return 1; }

        test() : int {
            c : const Derived! = new Derived();
            m : Derived! = new Derived();
            return cref(c) * 10 + rank(m);
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN20owner_ref_const_rank4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 51);
}

TEST_CASE("borrowed owner temporary is destroyed when the callee throws",
          "[gen][owner][owner-cast][exceptions][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_ref_throw_callee;

        g_dtors : int = 0;

        class Err : public Exception {
            public:
            Err() : Exception(7) { }
        }
        class Base { public baseValue : int = 3; }
        class Derived : public Base { ~Derived() { ++g_dtors; } }

        make() : Derived! { return new Derived(); }
        boom(b : const Base&) : int throws(Err) { throw Err(); }

        test() : int {
            try {
                boom(make());
            } catch (e : Err&) {
                return g_dtors;
            }
            return -1;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN22owner_ref_throw_callee4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("borrowed owner temporary is destroyed when a later argument throws",
          "[gen][owner][owner-cast][exceptions][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_ref_throw_arg;

        g_dtors : int = 0;

        class Err : public Exception {
            public:
            Err() : Exception(7) { }
        }
        class Base { public baseValue : int = 3; }
        class Derived : public Base { ~Derived() { ++g_dtors; } }

        make() : Derived! { return new Derived(); }
        fail() : int throws(Err) { throw Err(); }
        use(a : const Base&, b : const Base&, n : int) : int { return n; }

        test() : int {
            try {
                use(make(), make(), fail());
            } catch (e : Err&) {
                return g_dtors;
            }
            return -1;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN19owner_ref_throw_arg4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 2);
}

TEST_CASE("struct ternary temporary is destroyed exactly once",
          "[gen][owner][ternary][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module ternary_struct_temp;

        g_dtors : int = 0;

        struct Wrapper {
            public v : int = 0;
            Wrapper(n : int) { v = n; }
            ~Wrapper() { ++g_dtors; }
        }

        mk(n : int) : Wrapper { return Wrapper(n); }

        test() : int {
            c : bool = true;
            a : int = (c ? mk(1) : mk(2)).v;
            c = false;
            b : int = (c ? mk(10) : mk(20)).v;
            if (g_dtors != 2) return -g_dtors - 100;
            return a + b;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN19ternary_struct_temp4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 21);
}

TEST_CASE("borrowed owner temporary survives to the statement end across nested operands that throw",
          "[gen][owner][owner-cast][exceptions][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_guard_nested;

        g_dtors : int = 0;

        class Err : public Exception {
            public:
            Err() : Exception(7) { }
        }
        class Base { public baseValue : int = 3; }
        class Derived : public Base { ~Derived() { ++g_dtors; } }

        make() : Derived! { return new Derived(); }
        peek(b : const Base&) : int { return b.baseValue; }
        fail() : int throws(Err) { throw Err(); }
        use(a : int, b : int) : int { return a + b; }

        test() : int {
            try {
                r1 : int = peek(make()) + fail();
            } catch (e : Err&) {
                if (g_dtors != 1) return -1;
            }
            try {
                r2 : int = use(peek(make()), fail());
            } catch (e : Err&) {
                if (g_dtors != 2) return -2;
            }
            r : int = peek(make()) + peek(make());   // normal path: one destruction each
            if (g_dtors != 4) return -3;
            return r;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN18owner_guard_nested4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 6);
}

TEST_CASE("borrowed owner temporary is destroyed when a constructor or new argument list throws",
          "[gen][owner][owner-cast][exceptions][constructor][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_guard_ctor;

        g_dtors : int = 0;

        class Err : public Exception {
            public:
            Err() : Exception(7) { }
        }
        class Base { public baseValue : int = 3; }
        class Derived : public Base { ~Derived() { ++g_dtors; } }

        struct Probe {
            public v : int = 0;
            Probe(b : const Base&, n : int) throws(Err) { v = b.baseValue + n; }
        }
        struct Thrower {
            Thrower(b : const Base&) throws(Err) { throw Err(); }
        }

        make() : Derived! { return new Derived(); }
        fail() : int throws(Err) { throw Err(); }

        test() : int {
            try {
                p : Probe(make(), fail());
            } catch (e : Err&) {
                if (g_dtors != 1) return -1;
            }
            try {
                t : Thrower(make());
            } catch (e : Err&) {
                if (g_dtors != 2) return -2;
            }
            try {
                ok : Probe(make(), 4);
                if (g_dtors != 3) return -3;
                return ok.v;
            } catch (e : Err&) {
                return -4;
            }
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN16owner_guard_ctor4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 7);
}

TEST_CASE("borrowed owner temporary is destroyed when a later callable argument throws",
          "[gen][owner][owner-cast][exceptions][callable][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_guard_callable;

        g_dtors : int = 0;

        class Err : public Exception {
            public:
            Err() : Exception(7) { }
        }
        class Base { public baseValue : int = 3; }
        class Derived : public Base { ~Derived() { ++g_dtors; } }

        make() : Derived! { return new Derived(); }
        fail() : int throws(Err) { throw Err(); }
        take(b : const Base&, n : int) : int { return b.baseValue + n; }

        apply(f : &(const Base&, int):int, throwing : bool) : int throws(Err) {
            if (throwing) return f(make(), fail());
            return f(make(), 4);
        }

        test() : int {
            try {
                apply(take, true);
            } catch (e : Err&) {
                if (g_dtors != 1) return -1;
            }
            try {
                r : int = apply(take, false);
                if (g_dtors != 2) return -2;
                return r;
            } catch (e : Err&) {
                return -3;
            }
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN20owner_guard_callable4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 7);
}

TEST_CASE("borrowed owner temporary is destroyed on return and short-circuit unwinds",
          "[gen][owner][owner-cast][exceptions][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_guard_return;

        g_dtors : int = 0;

        class Err : public Exception {
            public:
            Err() : Exception(7) { }
        }
        class Base { public baseValue : int = 3; }
        class Derived : public Base { ~Derived() { ++g_dtors; } }

        make() : Derived! { return new Derived(); }
        peek(b : const Base&) : int { return b.baseValue; }
        fail() : int throws(Err) { throw Err(); }

        ret() : int throws(Err) { return peek(make()) + fail(); }
        gate(c : bool) : bool throws(Err) { return c && peek(make()) == 3 && fail() > 0; }

        test() : int {
            try { ret(); } catch (e : Err&) { if (g_dtors != 1) return -1; }
            try { gate(false); } catch (e : Err&) { return -2; }
            if (g_dtors != 1) return -3;                 // short-circuited: nothing created
            try { gate(true); } catch (e : Err&) { if (g_dtors != 2) return -4; }
            return g_dtors;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN18owner_guard_return4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 2);
}

TEST_CASE("derived owner temporary cannot escape through a base reference",
          "[gen][owner][owner-cast][error]") {
    // Variable initialisation is rejected by the reference-binding rule, return and conditional
    // operands by the borrowed-owner escape rule: both would reference an undestroyed temporary.
    auto rejected_with = [](std::string_view src, unsigned code) {
        REQUIRE_THROWS_MATCHES(gen_jit_throws(src), k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>(
                [code](const k::log::compiler_error& error) {
                    return error.get_diagnostic().code == code;
                }, "expected diagnostic code"));
    };
    rejected_with(R"SRC(
        module owner_escape_var;
        class Base { public v : int = 1; }
        class Derived : public Base { }
        make() : Derived! { return new Derived(); }
        test() : int {
            r : const Base& = make();
            return r.v;
        }
    )SRC", 0x0D06u);
    rejected_with(R"SRC(
        module owner_escape_return;
        class Base { public v : int = 1; }
        class Derived : public Base { }
        make() : Derived! { return new Derived(); }
        pick() : const Base& {
            return make();
        }
        test() : int {
            return pick().v;
        }
    )SRC", 0x0F08u);
    rejected_with(R"SRC(
        module owner_escape_ternary;
        class Base { public v : int = 1; }
        class Derived : public Base { }
        make() : Derived! { return new Derived(); }
        peek(b : const Base&) : int { return b.v; }
        test(c : bool) : int {
            return peek(c ? make() : make());
        }
    )SRC", 0x0F08u);
}

TEST_CASE("owner temporary receivers are destroyed once, same type and inherited method",
          "[gen][owner][owner-cast][class][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_receiver;

        g_dtors : int = 0;

        class Base {
            public baseValue : int = 3;
            baseMethod() : int { return baseValue; }
        }
        class Derived : public Base {
            ~Derived() { ++g_dtors; }
            own() : int { return 4; }
        }

        make() : Derived! { return new Derived(); }

        test() : int {
            a : int = make().own();
            if (g_dtors != 1) return -1;
            b : int = make().baseMethod();
            if (g_dtors != 2) return -2;
            return a + b;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN14owner_receiver4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 7);
}

TEST_CASE("borrowed owner temporary in a member initializer is destroyed once",
          "[gen][owner][owner-cast][class][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_guard_member;

        g_dtors : int = 0;

        class Base { public baseValue : int = 3; }
        class Derived : public Base { ~Derived() { ++g_dtors; } }

        make() : Derived! { return new Derived(); }
        peek(b : const Base&) : int { return b.baseValue; }

        class Holder {
            public n : int;
            Holder() : n(peek(make())) { }
        }

        test() : int {
            h : Holder;
            if (g_dtors != 1) return -1;
            return h.n;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN18owner_guard_member4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 3);
}

TEST_CASE("owner temporary receivers keep references valid and unwind safely",
          "[gen][owner][owner-cast][class][exceptions][jit]") {
    auto jit = gen_jit_throws(R"SRC(
        module owner_receiver_refs;

        g_dtors : int = 0;

        class Err : public Exception {
            public:
            Err() : Exception(7) { }
        }
        class Base { public baseValue : int = 3; }
        class Derived : public Base {
            public v : int = 5;
            public items : int[2]{7, 8};
            ~Derived() { ++g_dtors; }
            ref() : int& { return v; }
            boom() : int throws(Err) { throw Err(); }
        }

        make() : Derived! { return new Derived(); }

        test() : int {
            f : int = make().v;                    // by-value field read
            r : int& = make().ref();               // reference result: object keeps its lifetime
            if (r != 5) return -1;
            s : int& = make().v;                   // reference bound to a field
            if (s != 5) return -2;
            total : int = 0;
            for (x : int = make().items) { total += 1; }
            if (total != 2) return -3;
            before : int = g_dtors;
            try {
                make().boom();
            } catch (e : Err&) {
                if (g_dtors != before + 1) return -4;   // by-value call result: receiver destroyed
            }
            return f;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN19owner_receiver_refs4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 5);
}
