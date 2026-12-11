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

#include <cstdlib>
#include <set>
#include <string>
#include <utility>

#include <llvm/IR/Module.h>
#include <llvm/Support/raw_ostream.h>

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

TEST_CASE("ordinary aggregate owner fields preserve const owner transfer and destroy both allocations",
          "[gen][owner][const][lifecycle][aggregate-owner-cleanup][regression][jit]") {
    auto jit = gen_jit(R"SRC(
        module const_owner_baseline;
        made : int = 0;
        destroyed : int = 0;
        droppedFirst : int = 0;
        droppedSecond : int = 0;
        droppedOther : int = 0;
        phase : int = 0;
        sourceBefore : int = -999;
        sourceCleared : int = -1;
        takenPresent : int = -1;
        takenValue : int = -999;
        madeAtTransfer : int = -1;
        destroyedAtTransfer : int = -1;
        boxPresent : int = -1;
        markers : int[7];
        markerCount : int = 0;
        mark(label : int, number : int) {
            if (markerCount < 7) markers[markerCount] = label * 10 + number;
            ++markerCount;
        }
        struct Resource {
            public value : int = 8;
            public allocationId : int = 0;
            Resource() {
                made += 1;
                allocationId = made;
                mark(67, allocationId);
            }
            ~Resource() {
                destroyed += 1;
                if (allocationId == 1) droppedFirst += 1;
                else if (allocationId == 2) droppedSecond += 1;
                else droppedOther += 1;
                mark(68, allocationId);
            }
        }
        struct Box { public owner : Resource! = null; }
        ordinaryProbe() : int {
            {
                source : const Resource! = new Resource();
                phase = 1;
                if (source == null) return -101;
                sourceBefore = source.value;
                if (source.value != 8) return -102;
                phase = 2;
                taken : const Resource! = source;
                sourceCleared = 0;
                if (source == null) sourceCleared = 1;
                takenPresent = 0;
                if (taken != null) {
                    takenPresent = 1;
                    takenValue = taken.value;
                }
                madeAtTransfer = made;
                destroyedAtTransfer = destroyed;
                phase = 3;
                if (source != null) return -103;
                if (taken == null) return -104;
                if (taken.value != 8) return -105;
                box : Box;
                box.owner = new Resource();
                boxPresent = 0;
                if (box.owner != null) boxPresent = 1;
                phase = 4;
                if (box.owner == null) return -106;
                phase = 5;
            }
            phase = 6;
            return 0;
        }
        run() : int {
            made = 0; destroyed = 0;
            droppedFirst = 0; droppedSecond = 0; droppedOther = 0;
            phase = 0; markerCount = 0;
            status : int = ordinaryProbe();
            mark(80, phase);
            mark(70, droppedFirst);
            mark(83, droppedSecond);
            if (status != 0) return status;
            if (phase != 6) return -201;
            if (made != 2) return -202;
            if (sourceBefore != 8) return -203;
            if (sourceCleared != 1) return -204;
            if (takenPresent != 1) return -205;
            if (takenValue != 8) return -206;
            if (madeAtTransfer != 1) return -207;
            if (destroyedAtTransfer != 0) return -208;
            if (boxPresent != 1) return -209;
            if (droppedOther != 0) return -210;
            if (droppedFirst > 1) return -211;
            if (droppedSecond > 1) return -212;
            if (destroyed != droppedFirst + droppedSecond) return -213;
            return destroyed;
        }
        markerAt(index : int) : int { return markers[index]; }
        recordedMarkers() : int { return markerCount; }
    )SRC");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    auto marker = jit->lookup_symbol<int(*)(int)>("markerAt");
    auto count = jit->lookup_symbol<int(*)()>("recordedMarkers");
    REQUIRE(run);
    REQUIRE(marker);
    REQUIRE(count);
    // C1, C2, D2, D1, P6, F1, S1: preserve the standalone native control's markers.
    const int expected[] = {671, 672, 682, 681, 806, 701, 831};
    for (int replay = 0; replay < 2; ++replay) {
        CAPTURE(replay);
        REQUIRE(run() == 2);
        REQUIRE(count() == 7);
        for (int index = 0; index < 7; ++index) {
            CAPTURE(index);
            CHECK(marker(index) == expected[index]);
        }
    }
}

TEST_CASE("implicit aggregate destruction cleans owned fields but never borrowed fields",
          "[gen][owner][array][lambda][template][lifecycle][aggregate-owner-cleanup][regression][jit]") {
    auto jit = gen_jit(R"SRC(
        module aggregate_owner_cleanup;
        made : int = 0;
        drops : int = 0;
        order : int = 0;
        outerDrops : int = 0;
        struct Leaf {
            id : int;
            Leaf(value : int) : id(value) { ++made; }
            ~Leaf() { ++drops; order = order * 10 + id; }
        }
        struct Box {
            public owned : Leaf! = null;
            public empty : Leaf! = null;
            public borrowed : Leaf* = null;
        }
        struct Nested { public box : Box; }
        struct Inherited : public Box { public second : Leaf! = null; }
        template<typename T> struct Wrapper { public value : T; }
        struct ArrayBox { public owners : Leaf![2]; }
        struct ClosureBox { public task : !() = null; }
        struct Explicit {
            public first : Leaf! = null;
            public second : Leaf! = null;
            ~Explicit() {
                ++outerDrops;
                order = order * 10 + 9;
                delete second;
            }
        }
        struct Mixed {
            first : Leaf! = null;
            value : Leaf;
            task : !() = null;
            owners : Leaf![2];
            Mixed() : value(2) {
                first = new Leaf(1);
                captured : Leaf! = new Leaf(3);
                task = [captured]() {};
                owners[0] = new Leaf(4);
                owners[1] = new Leaf(5);
            }
        }
        reset() { made = 0; drops = 0; order = 0; outerDrops = 0; }
        plain(unwind : bool) : int {
            reset();
            {
                anchor : Leaf(9);
                code : int = 0;
                try {
                    box : Box;
                    box.borrowed = &anchor;
                    box.owned = new Leaf(1);
                    if (unwind) throw Exception(911);
                } catch (error : Throwable&) { code = error.getCode(); }
                if (code != (unwind ? 911 : 0)) return -1;
                if (made != 2 || drops != 1 || order != 1 || anchor.id != 9) return -2;
            }
            return made == 2 && drops == 2 ? order : -3;
        }
        nested(unwind : bool) : int {
            reset();
            code : int = 0;
            try {
                holder : Wrapper<Nested>;
                holder.value.box.owned = new Leaf(1);
                if (unwind) throw Exception(912);
            } catch (error : Throwable&) { code = error.getCode(); }
            return code == (unwind ? 912 : 0) && made == 1 && drops == 1 ? order : -1;
        }
        arrays() : int {
            reset();
            {
                holder : ArrayBox;
                holder.owners[0] = new Leaf(1);
                holder.owners[1] = new Leaf(2);
            }
            return made == 2 && drops == 2 ? order : -1;
        }
        callable() : int {
            reset();
            {
                holder : ClosureBox;
                token : Leaf! = new Leaf(1);
                holder.task = [token]() {};
                if (token != null) return -1;
            }
            return made == 1 && drops == 1 ? order : -2;
        }
        nil() : int {
            reset();
            {
                box : Box;
                callable : ClosureBox;
                array : ArrayBox;
            }
            return made == 0 && drops == 0 ? 1 : -1;
        }
        inherited() : int {
            reset();
            {
                box : Inherited;
                box.owned = new Leaf(1);
                box.second = new Leaf(2);
            }
            return made == 2 && drops == 2 ? order : -1;
        }
        explicitOuter() : int {
            reset();
            {
                holder : Explicit;
                holder.first = new Leaf(1);
                holder.second = new Leaf(2);
            }
            return made == 2 && drops == 2 && outerDrops == 1 ? order : -1;
        }
        mixed() : int {
            reset();
            { holder : Mixed; }
            return made == 5 && drops == 5 ? order : -1;
        }
    )SRC");
    REQUIRE(jit);
    auto plain = jit->lookup_symbol<int(*)(bool)>("plain");
    auto nested = jit->lookup_symbol<int(*)(bool)>("nested");
    REQUIRE(plain);
    REQUIRE(nested);
    for (bool unwind : {false, true}) {
        CAPTURE(unwind);
        CHECK(plain(unwind) == 19);
        CHECK(nested(unwind) == 1);
    }
    for (const auto& [name, expected] : {
            std::pair{"arrays", 21}, std::pair{"callable", 1},
            std::pair{"nil", 1}, std::pair{"inherited", 21},
            std::pair{"explicitOuter", 921}, std::pair{"mixed", 54321}}) {
        CAPTURE(name);
        auto run = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(run);
        CHECK(run() == expected);
    }
}

TEST_CASE("throwing aggregate child cleanup drains remaining owned fields exactly once",
          "[gen][owner][array][lambda][exceptions][lifecycle][aggregate-owner-cleanup][regression][jit]") {
    auto jit = gen_jit(R"SRC(
        module throwing_aggregate_owner_cleanup;
        made : int = 0;
        drops : int = 0;
        order : int = 0;
        fail : bool = false;
        throwId : int = 2;
        outerDrops : int = 0;
        struct Leaf {
            id : int;
            Leaf(value : int) : id(value) { ++made; }
            ~Leaf() {
                ++drops;
                order = order * 10 + id;
                if (fail && id == throwId) { fail = false; throw Exception(913); }
            }
        }
        struct Box {
            public first : Leaf! = null;
            public second : Leaf! = null;
            public third : Leaf! = null;
        }
        struct ArrayBox {
            public first : Leaf! = null;
            public owners : Leaf![3];
        }
        struct Nested {
            public first : Leaf! = null;
            public box : Box;
        }
        struct Inherited : public Box { public fourth : Leaf! = null; }
        struct ClosureBox {
            public first : Leaf! = null;
            public task : !() = null;
        }
        struct Explicit {
            public first : Leaf! = null;
            public second : Leaf! = null;
            ~Explicit() { ++outerDrops; }
        }
        run(mode : int) : int {
            made = 0; drops = 0; order = 0; outerDrops = 0;
            fail = true; throwId = 2;
            code : int = 0;
            try {
                if (mode == 0) {
                    box : Box;
                    box.first = new Leaf(1);
                    box.second = new Leaf(2);
                    box.third = new Leaf(3);
                } else if (mode == 1) {
                    box : ArrayBox;
                    box.first = new Leaf(1);
                    box.owners[0] = new Leaf(2);
                    box.owners[1] = new Leaf(3);
                    box.owners[2] = new Leaf(4);
                    throwId = 3;
                } else if (mode == 2) {
                    box : Nested;
                    box.first = new Leaf(1);
                    box.box.first = new Leaf(2);
                    box.box.second = new Leaf(3);
                    throwId = 3;
                } else if (mode == 3) {
                    box : ClosureBox;
                    box.first = new Leaf(1);
                    token : Leaf! = new Leaf(2);
                    box.task = [token]() {};
                    if (token != null) return -1;
                } else if (mode == 4) {
                    box : Explicit;
                    box.first = new Leaf(1);
                    box.second = new Leaf(2);
                } else {
                    box : Inherited;
                    box.first = new Leaf(1);
                    box.fourth = new Leaf(2);
                }
            } catch (error : Throwable&) { code = error.getCode(); }
            if (code != 913 || fail || made != drops) return -2;
            if (outerDrops != (mode == 4 ? 1 : 0)) return -3;
            return order;
        }
    )SRC");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int)>("run");
    REQUIRE(run);
    const int expected[] = {321, 4321, 321, 21, 21, 21};
    for (int mode = 0; mode < 6; ++mode) {
        CAPTURE(mode);
        int result = 0;
        REQUIRE_NOTHROW(result = run(mode));
        CHECK(result == expected[mode]);
    }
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

TEST_CASE("Typedef owner parameters are owned and destroyed by the callee",
          "[gen][owner][typedef][const][exceptions][alias-owner-parameter][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"SRC(
        module alias_owner_parameter;
        dropped : int = 0;
        order : int = 0;
        insideDropped : int = -1;
        held : Resource!;
        struct Resource {
            value : int;
            Resource(v : int) : value(v) {}
            ~Resource() { ++dropped; order = order * 10 + value; }
        }
        typedef Handle : Resource!;

        resetCounters() { dropped = 0; order = 0; insideDropped = -1; }
        consumePlain(p : Resource!) : int { insideDropped = dropped; return p.value; }
        consumeHandle(p : Handle) : int { insideDropped = dropped; return p.value; }
        consumeConstHandle(p : const Handle) : int { insideDropped = dropped; return p.value; }
        failHandle(p : Handle) : int {
            if (p.value > 0) throw Exception(891);
            return 0;
        }
        failConstHandle(p : const Handle) : int {
            if (p.value > 0) throw Exception(891);
            return 0;
        }
        keepHandle(p : Handle) { held = (Resource!)p; }

        run(kind : int) : int {
            resetCounters();
            result : int = 0;
            caught : int = 0;
            status : int = 0;
            try {
                if (kind == 0) {
                    p : Resource! = new Resource(7);
                    result = consumePlain(p);
                    if ((Resource*)p != null) status = -1;
                } else if (kind == 1) {
                    h : Handle = new Resource(7);
                    result = consumeHandle(h);
                    if ((Resource*)h != null) status = -1;
                } else if (kind == 2) {
                    h : Handle = new Resource(7);
                    result = consumeConstHandle(h);
                    if ((Resource*)h != null) status = -1;
                } else if (kind == 3) {
                    h : Handle = new Resource(7);
                    result = failHandle(h);
                } else if (kind == 4) {
                    h : Handle = new Resource(7);
                    result = failConstHandle(h);
                } else {
                    h : Handle = new Resource(7);
                    keepHandle(h);
                    if ((Resource*)h != null) status = -1;
                }
            } catch (e : Throwable&) {
                caught = e.getCode();
            }
            if (status != 0) return status;
            if (caught != (kind == 3 || kind == 4 ? 891 : 0)) return -2;
            if (kind <= 2 && (result != 7 || insideDropped != 0)) return -3;
            if (kind == 5) {
                if (dropped != 0 || held == null) return -4;
                delete held;
            }
            return dropped == 1 && order == 7 ? 0 : -5;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int)>("run");
    REQUIRE(run);
    // 0: plain control, 1: typedef, 2: const typedef, 3/4: body throws, 5: callee moves the parameter on.
    for (int kind = 0; kind != 6; ++kind) {
        CAPTURE(kind);
        CHECK(run(kind) == 0);
    }
}

TEST_CASE("Typedef owner parameter destruction failure reaches the caller's handler",
          "[gen][owner][typedef][const][exceptions][destructor-throw][alias-owner-parameter][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"SRC(
        module alias_owner_parameter_throwing_destructor;
        drops : int = 0;
        struct Probe {
            ~Probe() { ++drops; throw Exception(918); }
        }
        typedef ProbeHandle : Probe!;
        consumePlain(p : Probe!) {}
        consumeHandle(p : ProbeHandle) {}
        consumeConstHandle(p : const ProbeHandle) {}

        run(kind : int) : int {
            drops = 0;
            code : int = 0;
            try {
                if (kind == 0) {
                    p : Probe! = new Probe();
                    consumePlain(p);
                } else if (kind == 1) {
                    h : ProbeHandle = new Probe();
                    consumeHandle(h);
                } else {
                    h : ProbeHandle = new Probe();
                    consumeConstHandle(h);
                }
            } catch (e : Throwable&) {
                code = e.getCode();
            }
            return code == 918 && drops == 1 ? 42 : -1;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int)>("run");
    REQUIRE(run);
    for (int kind = 0; kind != 3; ++kind) {
        CAPTURE(kind);
        CHECK(run(kind) == 42);
    }
}

// -----------------------------------------------------------------------------
// Chain: make → pass → consume: dtor called exactly once.
// -----------------------------------------------------------------------------
TEST_CASE("Owner initializers adjust nonzero base subobjects and preserve moves",
          "[gen][owner][move][owner-base-init][regression]") {
    auto jit = gen_jit(R"SRC(
        module owner_base_initialization;
        dropped : int = 0;
        class Primary {
        public:
            a : int;
            Primary() : a(11) {}
        }
        class Secondary {
        public:
            b : int;
            Secondary() : b(22) {}
        }
        class Derived : public Primary, public Secondary {
            Derived() {}
            ~Derived() { ++dropped; }
        }
        test() : int {
            dropped = 0;
            {
                target : Secondary! = new Derived();
                if (target->b != 22) return -1;
            }
            if (dropped != 1) return -2;
            {
                source : Derived! = new Derived();
                target : Secondary! = source;
                if (source != null || target->b != 22) return -3;
            }
            if (dropped != 2) return -4;
            empty : Derived!;
            target : Secondary! = empty;
            return empty == null && target == null ? 1 : -5;
        }
    )SRC", false, false);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(run);
    CHECK(run() == 1);
}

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

TEST_CASE("Discarded owner results through typedefs and null are released once",
          "[gen][owner][typedef][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"SRC(
        module gen_owner_discard;
        dtors : int = 0;
        struct Item {
            ~Item() { ++dtors; }
        }
        typedef Handle : Item!;
        makeHandle() : Handle { return new Item(); }
        makeNull() : Item! { return null; }
        makeNullHandle() : Handle { return null; }

        test() : int {
            dtors = 0;
            makeHandle();
            if (dtors != 1) return -1;
            makeNull();
            makeNullHandle();
            if (dtors != 1) return -2;
            makeHandle();
            return dtors;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("_KFN17gen_owner_discard4testEv");
    REQUIRE(fn);
    REQUIRE(fn() == 2);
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
// Dynamic projected-owner release hook: only non-vtable struct owner releases
// =============================================================================

namespace {
std::string owner_ir(std::string_view src) {
    auto comp = compile_model(src);
    if (!comp) return {};
    std::string ir;
    llvm::raw_string_ostream os(ir);
    comp->get_context_for_test()->module().print(os, nullptr);
    return ir;
}
}

TEST_CASE("Owner release consults the projected-view table only for non-vtable struct owners",
          "[gen][owner][view-release][regression]") {
    const std::string plain = owner_ir(R"SRC(
        module gen_owner_view_ir_struct;
        struct Plain { value : int; ~Plain() {} }
        consume(p : Plain!) {}
    )SRC");
    REQUIRE_FALSE(plain.empty());
    CHECK(plain.find("@__k_rtti_view_mask") != std::string::npos);
    CHECK(plain.find("@__k_rtti_view_take") != std::string::npos);
    CHECK(plain.find("@__k_rtti_view_run") != std::string::npos);
    CHECK(plain.find("@__k_rtti_view_finish") != std::string::npos);

    const std::string others = owner_ir(R"SRC(
        module gen_owner_view_ir_others;
        class Base { public id : int = 1; ~Base() {} }
        consumeClass(p : Base!) {}
        consumeInt(p : int!) {}
        consumeArray(p : int[]!) {}
    )SRC");
    REQUIRE_FALSE(others.empty());
    CHECK(others.find("__k_rtti_view_mask") == std::string::npos);
    CHECK(others.find("__k_rtti_view_take") == std::string::npos);
    CHECK(others.find("__k_rtti_view_run") == std::string::npos);
}

TEST_CASE("Ordinary owner release is unchanged while the projected-view table is empty",
          "[gen][owner][view-release][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"SRC(
        module gen_owner_view_empty;
        dropped : int = 0;
        order : int = 0;
        struct Plain {
            value : int;
            Plain(v : int) : value(v) {}
            ~Plain() { ++dropped; order = order * 10 + value; }
        }
        struct Trivial { value : int; Trivial(v : int) : value(v) {} }
        class Node { public id : int; Node(v : int) : id(v) {} ~Node() { ++dropped; } }
        consume(p : Plain!) : int { return p.value; }
        consumeTrivial(p : Trivial!) : int { return p.value; }
        failing(p : Plain!) : int { throw Exception(77); }
        run() : int {
            dropped = 0; order = 0;
            a : Plain! = new Plain(3);
            if (consume(a) != 3 || (Plain*)a != null || dropped != 1) return 1;
            b : Trivial! = new Trivial(4);
            if (consumeTrivial(b) != 4) return 2;
            c : Node! = new Node(5);
            delete c;
            if (dropped != 2) return 3;
            d : Plain! = new Plain(6);
            caught : int = 0;
            try { failing(d); } catch (e : Throwable&) { caught = e.getCode(); }
            if (caught != 77 || dropped != 3 || order != 36) return 4;
            e : Plain! = new Plain(7);
            delete e;
            if (dropped != 4 || order != 367) return 5;
            {
                f : Plain! = new Plain(8);
            }
            return dropped == 5 && order == 3678 ? 0 : 6;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run);
    CHECK(run() == 0);
}

// =============================================================================
// Error tests: delete on non-owner, new abstract class
// =============================================================================

TEST_CASE("Owner array initializer destroys the constructed prefix when a later element throws",
          "[gen][owner][array][exceptions][oracle][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"SRC(
        module owner_array_prefix;
        dropped : int = 0;
        class PrefixError : public FatalError {
        public:
            PrefixError() : FatalError(5) {}
        }
        struct Box {
            value : int = 0;
            Box(v : int) { value = v; }
            ~Box() { ++dropped; }
        }
        failing() : Box! { throw PrefixError(); }
        run() : int {
            dropped = 0;
            try {
                values : Box![2]{new Box(1), failing()};
                return 1;
            } catch (e : PrefixError&) {}
            return dropped == 1 ? 0 : 2;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run);
    CHECK(run() == 0);
}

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

namespace {

// Allocation ledger bound over the JIT module's malloc/free: it records every pointer
// allocated while armed and rejects any release that is not the exact live allocation.
struct allocation_ledger {
    bool armed = false;
    std::set<void*> live;
    int allocations = 0;
    int releases = 0;
    int invalid_releases = 0;
};
allocation_ledger ledger;

void* ledger_malloc(std::size_t size) {
    void* pointer = std::malloc(size);
    if (ledger.armed && pointer) {
        ledger.live.insert(pointer);
        ++ledger.allocations;
    }
    return pointer;
}

void ledger_free(void* pointer) {
    if (!ledger.armed || !pointer) {
        std::free(pointer);
    } else if (ledger.live.erase(pointer)) {
        ++ledger.releases;
        std::free(pointer);
    } else {
        // Never forward an interior or repeated address to the real allocator.
        ++ledger.invalid_releases;
    }
}

std::unique_ptr<k::model::gen::jit> gen_jit_with_allocation_ledger(std::string_view src, const char* file) {
    if (!ensure_libk_loaded()) return nullptr;
    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    comp->set_file_resolver(resolver);
    comp->parse_source(file, src, false, false);
    auto& llvm_module = comp->get_context_for_test()->module();
    auto* malloc_fn = llvm_module.getFunction("malloc");
    auto* free_fn = llvm_module.getFunction("free");
    if (!malloc_fn || !free_fn) return nullptr;
    if (!bind_jit_fixture(malloc_fn, reinterpret_cast<void*>(&ledger_malloc))
        || !bind_jit_fixture(free_fn, reinterpret_cast<void*>(&ledger_free))) return nullptr;
    return comp->to_jit();
}

} // namespace

TEST_CASE("Virtual class owner release frees the complete allocation once when the destructor throws",
          "[gen][owner][class][exceptions][regression][jit]") {
    const std::string scenario = GENERATE(as<std::string>{},
        "primaryNormal", "primaryThrow", "secondaryNormal", "secondaryThrow");
    CAPTURE(scenario);
    auto jit = gen_jit_with_allocation_ledger(R"SRC(
        module gen_owner_class_release;
        failing : bool = false;
        class ReleaseError : public FatalError {
        public:
            ReleaseError() : FatalError(731) {}
        }
        class Primary {
        public:
            ~Primary() { if (failing) throw ReleaseError(); }
            probe() : int { return 1; }
        }
        class First { public: first() : int { return 1; } }
        class Second { public: second() : int { return 2; } }
        class Complete : public First, public Second {
        public:
            ~Complete() { if (failing) throw ReleaseError(); }
        }
        primaryNormal() : int {
            failing = false;
            try { p : Primary! = new Primary(); } catch (e : Throwable&) { return -2; }
            return 0;
        }
        primaryThrow() : int {
            failing = true;
            try { p : Primary! = new Primary(); }
            catch (e : ReleaseError&) { return e.getCode(); }
            return 0;
        }
        secondaryNormal() : int {
            failing = false;
            try { s : Second! = new Complete(); } catch (e : Throwable&) { return -2; }
            return 0;
        }
        secondaryThrow() : int {
            failing = true;
            try { s : Second! = new Complete(); }
            catch (e : ReleaseError&) { return e.getCode(); }
            return 0;
        }
    )SRC", "gen_owner_class_release.k");
    REQUIRE(jit);
    const std::string module_name = "gen_owner_class_release";
    auto fn = jit->lookup_symbol<int(*)()>("_KFN" + std::to_string(module_name.size()) + module_name
                                           + std::to_string(scenario.size()) + scenario + "Ev");
    REQUIRE(fn);

    ledger = {};
    ledger.armed = true;
    const int result = fn();
    ledger.armed = false;
    const bool throws = scenario.find("Throw") != std::string::npos;
    CHECK(result == (throws ? 731 : 0));
    CHECK(ledger.allocations == 1);
    CHECK(ledger.releases == 1);
    CHECK(ledger.invalid_releases == 0);
    CHECK(ledger.live.empty());
}

TEST_CASE("delete of an owner prvalue destroys the pointed object",
          "[gen][owner][delete-prvalue][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    // A null first word makes the old slot/value confusion a no-op rather than a bad free.
    auto jit = gen_jit(R"SRC(
        module delete_owner_prvalue;
        dropped : int = 0;
        order : int = 0;
        struct Box {
            guard : byte* = null;
            value : int = 0;
            Box(v : int) { value = v; }
            ~Box() { ++dropped; order = order * 10 + value; }
        }
        makeBox(v : int) : Box! { return new Box(v); }
        run() : int {
            dropped = 0;
            order = 0;
            delete makeBox(1);
            if (dropped != 1 || order != 1) return 1;
            delete new Box(2);
            if (dropped != 2 || order != 12) return 2;
            return 0;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run);
    CHECK(run() == 0);
}

TEST_CASE("delete handles null, conditional, aliased and lvalue owners once",
          "[gen][owner][delete-prvalue][typedef][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"SRC(
        module delete_owner_values;
        dropped : int = 0;
        order : int = 0;
        struct Box {
            guard : byte* = null;
            value : int = 0;
            Box(v : int) { value = v; }
            ~Box() { ++dropped; order = order * 10 + value; }
        }
        struct Holder { public item : Box!; Holder(v : int) : item(new Box(v)) {} }
        typedef Handle : Box!;
        makeBox(v : int) : Box! { return new Box(v); }
        makeNull() : Box! { return null; }
        makeHandle(v : int) : Handle { return new Box(v); }
        run(kind : int) : int {
            dropped = 0;
            order = 0;
            c : bool = kind == 1 || kind == 4;
            if (kind == 0) {
                delete makeNull();
            } else if (kind == 1 || kind == 2) {
                delete (c ? makeBox(1) : makeBox(2));
            } else if (kind == 3 || kind == 4) {
                delete (c ? makeBox(3) : makeNull());
            } else if (kind == 5) {
                delete makeHandle(4);
            } else if (kind == 6) {
                h : Handle = makeHandle(5);
                delete h;
                if ((Box*) h != null) return -1;
            } else if (kind == 7) {
                b : Box! = new Box(6);
                delete b;
                if (b != null) return -1;
                delete b;
            } else if (kind == 8) {
                holder : Holder(7);
                delete holder.item;
                if (holder.item != null) return -1;
            } else if (kind == 9) {
                values : Box![2]{new Box(8), null};
                delete values[0];
                if (values[0] != null) return -1;
            }
            return dropped * 100 + order;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int)>("run");
    REQUIRE(run);
    const int expected[] = {0, 101, 102, 0, 103, 104, 105, 106, 107, 108};
    for (int kind = 0; kind != 10; ++kind) {
        CAPTURE(kind);
        CHECK(run(kind) == expected[kind]);
    }
}

TEST_CASE("delete of a class owner prvalue frees the complete allocation once when the destructor throws",
          "[gen][owner][delete-prvalue][class][exceptions][regression][jit]") {
    const std::string scenario = GENERATE(as<std::string>{},
        "primaryNormal", "primaryThrow", "secondaryNormal", "secondaryThrow");
    CAPTURE(scenario);
    auto jit = gen_jit_with_allocation_ledger(R"SRC(
        module gen_owner_delete_prvalue_class;
        failing : bool = false;
        class ReleaseError : public FatalError {
        public:
            ReleaseError() : FatalError(731) {}
        }
        class Primary {
        public:
            ~Primary() { if (failing) throw ReleaseError(); }
            probe() : int { return 1; }
        }
        class First { public: first() : int { return 1; } }
        class Second { public: second() : int { return 2; } }
        class Complete : public First, public Second {
        public:
            ~Complete() { if (failing) throw ReleaseError(); }
        }
        makePrimary() : Primary! { return new Primary(); }
        makeSecondary() : Second! { return new Complete(); }
        primaryNormal() : int {
            failing = false;
            try { delete makePrimary(); } catch (e : Throwable&) { return -2; }
            return 0;
        }
        primaryThrow() : int {
            failing = true;
            try { delete makePrimary(); }
            catch (e : ReleaseError&) { return e.getCode(); }
            return 0;
        }
        secondaryNormal() : int {
            failing = false;
            try { delete makeSecondary(); } catch (e : Throwable&) { return -2; }
            return 0;
        }
        secondaryThrow() : int {
            failing = true;
            try { delete makeSecondary(); }
            catch (e : ReleaseError&) { return e.getCode(); }
            return 0;
        }
    )SRC", "gen_owner_delete_prvalue_class.k");
    REQUIRE(jit);
    const std::string module_name = "gen_owner_delete_prvalue_class";
    auto fn = jit->lookup_symbol<int(*)()>("_KFN" + std::to_string(module_name.size()) + module_name
                                           + std::to_string(scenario.size()) + scenario + "Ev");
    REQUIRE(fn);

    ledger = {};
    ledger.armed = true;
    const int result = fn();
    ledger.armed = false;
    const bool throws = scenario.find("Throw") != std::string::npos;
    CHECK(result == (throws ? 731 : 0));
    CHECK(ledger.allocations == 1);
    CHECK(ledger.releases == 1);
    CHECK(ledger.invalid_releases == 0);
    CHECK(ledger.live.empty());
}

TEST_CASE("Owner assignment accepts a typedef owner source and keeps ownership accounting",
          "[gen][owner][typedef][alias-owner-assignment][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"SRC(
        module alias_owner_assignment;
        dropped : int = 0;
        order : int = 0;
        held : Resource!;
        struct Resource {
            value : int;
            Resource(v : int) : value(v) {}
            ~Resource() { ++dropped; order = order * 10 + value; }
        }
        typedef Handle : Resource!;
        makeHandle(v : int) : Handle { return new Resource(v); }
        keepConst(p : const Handle) { held = p; }
        run(kind : int) : int {
            dropped = 0;
            order = 0;
            status : int = 0;
            {
                if (kind == 0) {
                    h : Handle = null;
                    h = makeHandle(1);
                    if (dropped != 0) status = -1;
                } else if (kind == 1) {
                    h : Handle = makeHandle(1);
                    h = makeHandle(2);
                    if (dropped != 1 || order != 1) status = -1000 - dropped * 100 - order;
                } else if (kind == 2) {
                    src : Handle = makeHandle(3);
                    dst : Handle = null;
                    dst = src;
                    if ((Resource*)src != null || dropped != 0) status = -1;
                } else if (kind == 3) {
                    src : Handle = makeHandle(3);
                    dst : Resource! = null;
                    dst = src;
                    if ((Resource*)src != null || dropped != 0) status = -1;
                } else if (kind == 4) {
                    src : Handle = makeHandle(2);
                    dst : Resource! = new Resource(1);
                    dst = src;
                    if ((Resource*)src != null || dropped != 1 || order != 1) status = -1;
                } else if (kind == 5) {
                    h : Handle = makeHandle(4);
                    keepConst(h);
                    if ((Resource*)h != null || dropped != 0 || held == null) status = -1;
                    delete held;
                }
            }
            if (status != 0) return status;
            if (kind == 0) return dropped == 1 && order == 1 ? 0 : -2;
            if (kind == 1) return dropped == 2 && order == 12 ? 0 : -2;
            if (kind == 2 || kind == 3) return dropped == 1 && order == 3 ? 0 : -2;
            if (kind == 4) return dropped == 2 && order == 12 ? 0 : -2;
            return dropped == 1 && order == 4 ? 0 : -2;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int)>("run");
    REQUIRE(run);
    for (int kind = 0; kind != 6; ++kind) {
        CAPTURE(kind);
        CHECK(run(kind) == 0);
    }
}

TEST_CASE("Owner assignment into a typedef slot still requires the same typedef",
          "[gen][owner][typedef][alias-owner-assignment][error][regression]") {
    const std::string source = GENERATE(as<std::string>{},
        "p : Resource! = new Resource(1); h : Handle = makeHandle(2); h = p;",
        "o : Other = makeOther(1); h : Handle = makeHandle(2); h = o;");
    CAPTURE(source);
    REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
        module alias_owner_assignment_nominal;
        struct Resource {
            value : int;
            Resource(v : int) : value(v) {}
        }
        typedef Handle : Resource!;
        typedef Other : Resource!;
        makeHandle(v : int) : Handle { return new Resource(v); }
        makeOther(v : int) : Other { return new Resource(v); }
        test() {
            )SRC" + source + R"SRC(
        }
    )SRC"), k::log::compiler_error);
}

TEST_CASE("Explicit owner-to-observer casts are checked downcasts that only borrow the owner",
          "[gen][owner][cast][dyncast][owner-observer-downcast][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"SRC(
        module owner_observer_downcast;
        dropped : int = 0;
        class Primary {
        public:
            a : int;
            Primary() : a(11) {}
        }
        class Secondary {
        public:
            b : int;
            Secondary() : b(22) {}
        }
        class Derived : public Primary, public Secondary {
            Derived() {}
            ~Derived() { ++dropped; }
        }
        class Sibling : public Secondary {
            Sibling() {}
        }

        run(kind : int) : int {
            dropped = 0;
            status : int = 0;
            {
                original : Derived! = new Derived();
                root : Derived* = original;
                o : Secondary! = original;
                if (kind == 0) {
                    p : Derived* = (Derived*) o;
                    if (p != root || p->a != 11 || p->b != 22) status = -1;
                } else if (kind == 1) {
                    v : Derived? = (Derived?) o;
                    if (v != root || v->a != 11) status = -1;
                } else if (kind == 2) {
                    l : Derived+ = (Derived+) o;
                    if (l != root || l->a != 11) status = -1;
                } else if (kind == 3) {
                    p : Sibling* = (Sibling*) o;
                    if (p != null) status = -1;
                } else if (kind == 4) {
                    if (l : Sibling+ = (Sibling+) o) status = -1;
                    else status = 0;
                } else if (kind == 5) {
                    if (l : Derived+ = (Derived+) o) {
                        if (l != root || l->a != 11) status = -1;
                    } else {
                        status = -1;
                    }
                } else {
                    try {
                        l : Sibling+ = (Sibling+) o;
                        status = -7;
                    } catch (error : k::NullCastError&) {}
                }
                if (original != null || o == null || dropped != 0)
                    status = status != 0 ? status : -2;
                if (o->b != 22) status = status != 0 ? status : -3;
            }
            if (status != 0) return status;
            e : Secondary!;
            if ((Derived*) e != null) return -4;
            if (l : Derived+ = (Derived+) e) return -5;
            return dropped == 1 ? 0 : -6;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int)>("run");
    REQUIRE(run);
    for (int kind = 0; kind != 7; ++kind) {
        CAPTURE(kind);
        CHECK(run(kind) == 0);
    }
}
