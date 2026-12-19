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

using namespace k::parse;
using namespace k::parse::ast;

//
// Phase 1: Parser tests for brace initializer lists
//

TEST_CASE("Parse brace init — primitive array with literal expressions", "[parser][brace-init]") {
    test_logger log;
    k::source src{"arr : int[3] {1, 2, 3};"};
    k::parse::parser parser(log, src);
    auto var = parser.parse_variable_decl();
    REQUIRE(var);
    REQUIRE(var->name.content == "arr");
    REQUIRE(var->is_brace_init == true);
    REQUIRE(var->is_constructor == false);
    REQUIRE(var->init != nullptr);

    auto init = std::dynamic_pointer_cast<brace_init_list>(var->init);
    REQUIRE(init);
    REQUIRE(init->elements.size() == 3);
    // All elements should be non-null expressions
    REQUIRE(init->elements[0] != nullptr);
    REQUIRE(init->elements[1] != nullptr);
    REQUIRE(init->elements[2] != nullptr);
}

TEST_CASE("Parse brace init — empty brace list", "[parser][brace-init]") {
    test_logger log;
    k::source src{"arr : int[0] {};"};
    k::parse::parser parser(log, src);
    auto var = parser.parse_variable_decl();
    REQUIRE(var);
    REQUIRE(var->is_brace_init == true);
    auto init = std::dynamic_pointer_cast<brace_init_list>(var->init);
    REQUIRE(init);
    REQUIRE(init->elements.size() == 0);
}

TEST_CASE("Parse brace init — expressions with arithmetic", "[parser][brace-init]") {
    test_logger log;
    k::source src{"arr : int[5] {1, 1+1, 2+1, 2*2, 10/2};"};
    k::parse::parser parser(log, src);
    auto var = parser.parse_variable_decl();
    REQUIRE(var);
    REQUIRE(var->is_brace_init == true);
    auto init = std::dynamic_pointer_cast<brace_init_list>(var->init);
    REQUIRE(init);
    REQUIRE(init->elements.size() == 5);
    for (size_t i = 0; i < 5; ++i) {
        REQUIRE(init->elements[i] != nullptr);
    }
}

TEST_CASE("Parse brace init — empty slots for default construction", "[parser][brace-init]") {
    test_logger log;
    k::source src{"arr : int[3] {1, , 3};"};
    k::parse::parser parser(log, src);
    auto var = parser.parse_variable_decl();
    REQUIRE(var);
    REQUIRE(var->is_brace_init == true);
    auto init = std::dynamic_pointer_cast<brace_init_list>(var->init);
    REQUIRE(init);
    REQUIRE(init->elements.size() == 3);
    REQUIRE(init->elements[0] != nullptr);
    REQUIRE(init->elements[1] == nullptr); // empty slot
    REQUIRE(init->elements[2] != nullptr);
}

TEST_CASE("Parse brace init — unsized array", "[parser][brace-init]") {
    test_logger log;
    k::source src{"arr : int[] {10, 20, 30, 40};"};
    k::parse::parser parser(log, src);
    auto var = parser.parse_variable_decl();
    REQUIRE(var);
    REQUIRE(var->is_brace_init == true);
    auto init = std::dynamic_pointer_cast<brace_init_list>(var->init);
    REQUIRE(init);
    REQUIRE(init->elements.size() == 4);
}

TEST_CASE("Parse brace init — single element", "[parser][brace-init]") {
    test_logger log;
    k::source src{"arr : int[1] {42};"};
    k::parse::parser parser(log, src);
    auto var = parser.parse_variable_decl();
    REQUIRE(var);
    REQUIRE(var->is_brace_init == true);
    auto init = std::dynamic_pointer_cast<brace_init_list>(var->init);
    REQUIRE(init);
    REQUIRE(init->elements.size() == 1);
    REQUIRE(init->elements[0] != nullptr);
}

TEST_CASE("Parse brace init — all empty slots", "[parser][brace-init]") {
    test_logger log;
    k::source src{"arr : int[3] {,,};"};
    k::parse::parser parser(log, src);
    auto var = parser.parse_variable_decl();
    REQUIRE(var);
    REQUIRE(var->is_brace_init == true);
    auto init = std::dynamic_pointer_cast<brace_init_list>(var->init);
    REQUIRE(init);
    REQUIRE(init->elements.size() == 2);
    REQUIRE(init->elements[0] == nullptr);
    REQUIRE(init->elements[1] == nullptr);
}

//
// Phase 2+: Code generation tests for array brace initialization
//

TEST_CASE("Array brace init — local int array with literal values", "[gen][brace-init]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_01;
    get_elem(idx : int) : int {
        arr : int[3] {10, 20, 30};
        return arr[idx];
    }
    )SRC");
    REQUIRE(jit);

    auto get_elem = jit->lookup_symbol<int(*)(int)>("get_elem");
    REQUIRE(get_elem != nullptr);
    REQUIRE(get_elem(0) == 10);
    REQUIRE(get_elem(1) == 20);
    REQUIRE(get_elem(2) == 30);
}

TEST_CASE("Array brace init — expressions as initializers", "[gen][brace-init]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_02;
    get_elem(idx : int) : int {
        arr : int[5] {1, 1+1, 2+1, 2*2, 10/2};
        return arr[idx];
    }
    )SRC");
    REQUIRE(jit);

    auto get_elem = jit->lookup_symbol<int(*)(int)>("get_elem");
    REQUIRE(get_elem != nullptr);
    REQUIRE(get_elem(0) == 1);
    REQUIRE(get_elem(1) == 2);
    REQUIRE(get_elem(2) == 3);
    REQUIRE(get_elem(3) == 4);
    REQUIRE(get_elem(4) == 5);
}

TEST_CASE("Array brace init — empty slots default to zero", "[gen][brace-init]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_03;
    get_elem(idx : int) : int {
        arr : int[3] {42, , 99};
        return arr[idx];
    }
    )SRC");
    REQUIRE(jit);

    auto get_elem = jit->lookup_symbol<int(*)(int)>("get_elem");
    REQUIRE(get_elem != nullptr);
    REQUIRE(get_elem(0) == 42);
    REQUIRE(get_elem(1) == 0);  // default-init = 0
    REQUIRE(get_elem(2) == 99);
}

TEST_CASE("Array brace init — fewer elements than size (padding)", "[gen][brace-init]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_04;
    get_elem(idx : int) : int {
        arr : int[5] {10, 20};
        return arr[idx];
    }
    )SRC");
    REQUIRE(jit);

    auto get_elem = jit->lookup_symbol<int(*)(int)>("get_elem");
    REQUIRE(get_elem != nullptr);
    REQUIRE(get_elem(0) == 10);
    REQUIRE(get_elem(1) == 20);
    REQUIRE(get_elem(2) == 0);  // default padded
    REQUIRE(get_elem(3) == 0);
    REQUIRE(get_elem(4) == 0);
}

TEST_CASE("Array brace init — too many elements errors", "[gen][brace-init]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
    module gen_array_init_05;
    gen_array_init_05() : int {
        arr : int[2] {1, 2, 3};
        return arr[0];
    }
    )SRC"));
}

TEST_CASE("Array brace init — empty brace list for zero-size array", "[gen][brace-init]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_06;
    gen_array_init_06() : int {
        arr : int[0] {};
        return 42;
    }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("gen_array_init_06");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 42);
}

TEST_CASE("Array brace init — size inferred from init list", "[gen][brace-init]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_07;
    get_elem(idx : int) : int {
        arr : int[] {100, 200, 300, 400};
        return arr[idx];
    }
    )SRC");
    REQUIRE(jit);

    auto get_elem = jit->lookup_symbol<int(*)(int)>("get_elem");
    REQUIRE(get_elem != nullptr);
    REQUIRE(get_elem(0) == 100);
    REQUIRE(get_elem(1) == 200);
    REQUIRE(get_elem(2) == 300);
    REQUIRE(get_elem(3) == 400);
}

TEST_CASE("Array brace init — single element", "[gen][brace-init]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_08;
    gen_array_init_08() : int {
        arr : int[1] {42};
        return arr[0];
    }
    )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("gen_array_init_08");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 42);
}

TEST_CASE("Array brace init — double type", "[gen][brace-init]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_09;
    get_elem(idx : int) : double {
        arr : double[3] {1.5d, 2.5d, 3.5d};
        return arr[idx];
    }
    )SRC");
    REQUIRE(jit);

    auto get_elem = jit->lookup_symbol<double(*)(int)>("get_elem");
    REQUIRE(get_elem != nullptr);
    REQUIRE(get_elem(0) == Catch::Approx(1.5));
    REQUIRE(get_elem(1) == Catch::Approx(2.5));
    REQUIRE(get_elem(2) == Catch::Approx(3.5));
}

//
// Phase 5: Global array variables with brace initialization
//

TEST_CASE("Array brace init — global array with constant values (static init)", "[gen][brace-init][global]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_10;
    garr : int[3] {10, 20, 30};
    get_elem(idx : int) : int {
        return garr[idx];
    }
    )SRC");
    REQUIRE(jit);

    auto get_elem = jit->lookup_symbol<int(*)(int)>("get_elem");
    REQUIRE(get_elem != nullptr);
    REQUIRE(get_elem(0) == 10);
    REQUIRE(get_elem(1) == 20);
    REQUIRE(get_elem(2) == 30);
}

TEST_CASE("Array brace init — global array with expression values (dynamic init)", "[gen][brace-init][global]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_11;
    base : int = 100;
    garr : int[3] {base, base+1, base+2};
    get_elem(idx : int) : int {
        return garr[idx];
    }
    )SRC");
    REQUIRE(jit);

    auto get_elem = jit->lookup_symbol<int(*)(int)>("get_elem");
    REQUIRE(get_elem != nullptr);
    REQUIRE(get_elem(0) == 100);
    REQUIRE(get_elem(1) == 101);
    REQUIRE(get_elem(2) == 102);
}

TEST_CASE("Array brace init — global array inferred size", "[gen][brace-init][global]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_12;
    garr : int[] {5, 10, 15, 20};
    get_elem(idx : int) : int {
        return garr[idx];
    }
    )SRC");
    REQUIRE(jit);

    auto get_elem = jit->lookup_symbol<int(*)(int)>("get_elem");
    REQUIRE(get_elem != nullptr);
    REQUIRE(get_elem(0) == 5);
    REQUIRE(get_elem(1) == 10);
    REQUIRE(get_elem(2) == 15);
    REQUIRE(get_elem(3) == 20);
}

TEST_CASE("Array brace init — global const array with compile-time expressions", "[gen][brace-init][global][const]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_13;
    const G_ARR : int[3] { 10 + 5, 20 * 2, 30 - 3 };
    get_elem(idx : int) : int {
        return G_ARR[idx];
    }
    sum() : int {
        return G_ARR[0] + G_ARR[1] + G_ARR[2];
    }
    )SRC");
    REQUIRE(jit);

    auto get_elem = jit->lookup_symbol<int(*)(int)>("get_elem");
    REQUIRE(get_elem != nullptr);
    REQUIRE(get_elem(0) == 15);
    REQUIRE(get_elem(1) == 40);
    REQUIRE(get_elem(2) == 27);

    auto sum = jit->lookup_symbol<int(*)()>("sum");
    REQUIRE(sum != nullptr);
    REQUIRE(sum() == (15 + 40 + 27));
}

TEST_CASE("Array brace init — global const array of structs", "[gen][brace-init][global][struct]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_14;
    struct Point {
        public x : int;
        public y : int;
    }
    const G_PTS : Point[2] {
        Point{ .x = 10, .y = 20 },
        Point{ .x = 30, .y = 40 }
    };
    get_pt_x(idx : int) : int {
        return G_PTS[idx].x;
    }
    get_pt_y(idx : int) : int {
        return G_PTS[idx].y;
    }
    )SRC");
    REQUIRE(jit);

    auto get_pt_x = jit->lookup_symbol<int(*)(int)>("get_pt_x");
    REQUIRE(get_pt_x != nullptr);
    REQUIRE(get_pt_x(0) == 10);
    REQUIRE(get_pt_x(1) == 30);

    auto get_pt_y = jit->lookup_symbol<int(*)(int)>("get_pt_y");
    REQUIRE(get_pt_y != nullptr);
    REQUIRE(get_pt_y(0) == 20);
    REQUIRE(get_pt_y(1) == 40);
}

TEST_CASE("Array brace init — local const array folding in return", "[gen][brace-init][local][fold]") {
    auto jit = gen_jit(R"SRC(
    module gen_array_init_15;
    test_fold() : int {
        const arr : int[4] { 1, 2, 3, 4 };
        return arr[0] + arr[1] * arr[2] + arr[3];
    }
    )SRC");
    REQUIRE(jit);

    auto test_fold = jit->lookup_symbol<int(*)()>("test_fold");
    REQUIRE(test_fold != nullptr);
    // 1 + 2 * 3 + 4 = 11
    REQUIRE(test_fold() == 11);
}

TEST_CASE("Sized class arrays default-construct receivers before virtual assignment",
          "[gen][array][class][vptr][regression]") {
    auto jit = gen_jit(R"SRC(
        module class_array_default_receivers;
        constructed : int = 0;
        destroyed : int = 0;
        class Value {
            public value : int = 7;
            public Value() { ++constructed; }
            public Value(number : int) : value(number) { ++constructed; }
            public ~Value() { ++destroyed; }
            public get() : int { return value; }
            public operator =(other : const Value&) : Value& {
                value = other.value;
                return this;
            }
        }
        test() : int {
            constructed = 0;
            destroyed = 0;
            result : int = 0;
            {
                values : Value[2];
                if (constructed != 2 || values[0].get() != 7 || values[1].get() != 7) return -1;
                values[0] = Value(19);
                values[1] = Value(23);
                result = values[0].get() + values[1].get();
            }
            return constructed == 4 && destroyed == 4 ? result : -2;
        }
    )SRC");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(run);
    CHECK(run() == 42);
}

TEST_CASE("Sized aggregate arrays destroy only completed default constructors",
          "[gen][array][lifecycle][exceptions][regression]") {
    auto jit = gen_jit(R"SRC(
        module array_default_constructor_lifetime;
        attempts : int = 0;
        drops : int = 0;
        order : int = 0;
        failAt : int = 0;
        struct Element {
            id : int;
            Element() {
                id = ++attempts;
                if (id == failAt) throw Exception(924);
            }
            ~Element() { ++drops; order = order * 10 + id; }
        }
        reset(failure : int) { attempts = 0; drops = 0; order = 0; failAt = failure; }
        normal() : int {
            reset(0);
            { values : Element[3]; }
            return attempts == 3 && drops == 3 && order == 321 ? 1 : 0;
        }
        partial() : int {
            reset(3);
            code : int = 0;
            try { values : Element[4]; }
            catch (error : Throwable&) { code = error.getCode(); }
            return code == 924 && attempts == 3 && drops == 2 && order == 21 ? 1 : 0;
        }
        beforeDeclaration() : int {
            reset(0);
            code : int = 0;
            try {
                throw Exception(925);
                values : Element[2];
            } catch (error : Throwable&) { code = error.getCode(); }
            return code == 925 && attempts == 0 && drops == 0 ? 1 : 0;
        }
        struct Container {
            values : Element[3];
            Container() {}
        }
        memberNormal() : int {
            reset(0);
            { container : Container; }
            return attempts == 3 && drops == 3 && order == 321 ? 1 : 0;
        }
        memberPartial() : int {
            reset(3);
            code : int = 0;
            try { container : Container; }
            catch (error : Throwable&) { code = error.getCode(); }
            return code == 924 && attempts == 3 && drops == 2 && order == 21 ? 1 : 0;
        }
        attemptCount() : int { return attempts; }
        dropCount() : int { return drops; }
        destructionOrder() : int { return order; }
    )SRC");
    REQUIRE(jit);
    auto attempts = jit->lookup_symbol<int (*)()>("attemptCount");
    auto drops = jit->lookup_symbol<int (*)()>("dropCount");
    auto order = jit->lookup_symbol<int (*)()>("destructionOrder");
    REQUIRE(attempts);
    REQUIRE(drops);
    REQUIRE(order);
    for (const auto* name : {"normal", "partial", "beforeDeclaration", "memberNormal", "memberPartial"}) {
        INFO(name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        int result = 0;
        REQUIRE_NOTHROW(result = run());
        INFO("attempts=" << attempts() << " drops=" << drops() << " order=" << order());
        CHECK(result == 1);
    }
}

TEST_CASE("Sized aggregate arrays validate their default constructor",
          "[gen][array][constructor][regression]") {
    SECTION("no matching default constructor") {
        REQUIRE_THROWS(gen_jit_throws(R"SRC(
            module array_missing_default_constructor;
            class Value { public Value(number : int) {} }
            test() { values : Value[2]; }
        )SRC"));
    }
    SECTION("private default constructor") {
        REQUIRE_THROWS(gen_jit_throws(R"SRC(
            module array_private_default_constructor;
            class Value { private Value() {} }
            test() { values : Value[2]; }
        )SRC"));
    }
    SECTION("abstract class") {
        REQUIRE_THROWS(gen_jit_throws(R"SRC(
            module array_abstract_default_constructor;
            abstract class Value { public abstract get() : int; }
            test() { values : Value[2]; }
        )SRC"));
    }
    SECTION("zero-size array does not require default construction") {
        auto jit = gen_jit(R"SRC(
            module array_empty_without_default_constructor;
            class Value { public Value(number : int) {} }
            test() : int { values : Value[0]; return values.size; }
        )SRC");
        REQUIRE(jit);
        auto run = jit->lookup_symbol<int (*)()>("test");
        REQUIRE(run);
        CHECK(run() == 0);
    }
}

TEST_CASE("Sized global aggregate arrays default-construct and finalize their elements",
          "[gen][array][global][lifecycle][regression]") {
    auto jit = gen_jit(R"SRC(
        module global_array_default_lifetime;
        attempts : int = 0;
        order : int = 0;
        class Element {
            id : int;
            public Element() { id = ++attempts; }
            public ~Element() { order = order * 10 + id; }
            public get() : int { return id; }
        }
        values : Element[3];
        count() : int { return attempts; }
        last() : int { return values[2].get(); }
        destructionOrder() : int { return order; }
    )SRC");
    REQUIRE(jit);
    auto count = jit->lookup_symbol<int (*)()>("count");
    auto last = jit->lookup_symbol<int (*)()>("last");
    auto order = jit->lookup_symbol<int (*)()>("destructionOrder");
    REQUIRE(count);
    REQUIRE(last);
    REQUIRE(order);
    CHECK(count() == 3);
    CHECK(last() == 3);
    CHECK(order() == 0);
    jit->finalize_runtime();
    CHECK(order() == 321);
}

TEST_CASE("Nested sized aggregate arrays default-construct every leaf in index order",
          "[gen][array][nested][constructor][lifecycle][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"SRC(
        module nested_aggregate_default;
        attempts : int = 0;
        drops : int = 0;
        misordered : int = 0;
        struct Tracked {
            public id : int = 0;
            public value : int = 1;
            Tracked() { id = ++attempts; }
            ~Tracked() {
                if (id != attempts - drops) ++misordered;
                ++drops;
            }
        }
        reset() { attempts = 0; drops = 0; misordered = 0; }
        square() : int {
            reset();
            {
                grid : Tracked[2][2];
                if (grid.size != 2u) return 10;
                if (grid[0].size != 2u || grid[1].size != 2u) return 11;
                if (grid[0][0].value != 1 || grid[1][1].value != 1) return 12;
                if (grid[0][0].id != 1 || grid[0][1].id != 2) return 13;
                if (grid[1][0].id != 3 || grid[1][1].id != 4) return 14;
                if (attempts != 4 || drops != 0) return 15;
            }
            return attempts == 4 && drops == 4 && misordered == 0 ? 0 : 16;
        }
        rectangle() : int {
            reset();
            {
                rows : Tracked[3][2];
                if (rows.size != 2u) return 20;
                if (rows[0].size != 3u || rows[1].size != 3u) return 21;
                if (rows[0][0].id != 1 || rows[0][2].id != 3) return 22;
                if (rows[1][0].id != 4 || rows[1][2].id != 6) return 23;
                if (rows[1][2].value != 1) return 24;
                if (attempts != 6 || drops != 0) return 25;
            }
            return attempts == 6 && drops == 6 && misordered == 0 ? 0 : 26;
        }
        column() : int {
            reset();
            {
                tall : Tracked[1][3];
                wide : Tracked[3][1];
                if (tall.size != 3u || tall[0].size != 1u || tall[2].size != 1u) return 30;
                if (wide.size != 1u || wide[0].size != 3u) return 31;
                if (tall[2][0].id != 3 || wide[0][2].id != 6) return 32;
                if (attempts != 6 || drops != 0) return 33;
            }
            return attempts == 6 && drops == 6 && misordered == 0 ? 0 : 34;
        }
        cuboid() : int {
            reset();
            {
                cube : Tracked[2][3][2];
                if (cube.size != 2u) return 40;
                i : int = 0;
                while (i < 2) {
                    if (cube[i].size != 3u) return 41;
                    j : int = 0;
                    while (j < 3) {
                        if (cube[i][j].size != 2u) return 42;
                        k : int = 0;
                        while (k < 2) {
                            if (cube[i][j][k].id != (i * 3 + j) * 2 + k + 1) return 43;
                            if (cube[i][j][k].value != 1) return 44;
                            ++k;
                        }
                        ++j;
                    }
                    ++i;
                }
                if (attempts != 12 || drops != 0) return 45;
            }
            return attempts == 12 && drops == 12 && misordered == 0 ? 0 : 46;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    for (const auto* name : {"square", "rectangle", "column", "cuboid"}) {
        INFO(name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        CHECK(run() == 0);
    }
}

TEST_CASE("Nested sized aggregate arrays destroy only completed leaves when a constructor throws",
          "[gen][array][nested][constructor][exceptions][lifecycle][regression]") {
    auto jit = gen_jit(R"SRC(
        module nested_aggregate_default_failure;
        attempts : int = 0;
        drops : int = 0;
        order : int = 0;
        failAt : int = 0;
        struct Element {
            id : int;
            Element() {
                id = ++attempts;
                if (id == failAt) throw Exception(924);
            }
            ~Element() { ++drops; order = order * 10 + id; }
        }
        struct Holder {
            values : Element[3][2];
            Holder() {}
        }
        reset(failure : int) { attempts = 0; drops = 0; order = 0; failAt = failure; }
        localAttempt(failure : int) : int {
            reset(failure);
            code : int = 0;
            try { grid : Element[3][2]; }
            catch (error : Throwable&) { code = error.getCode(); }
            return code;
        }
        memberAttempt(failure : int) : int {
            reset(failure);
            code : int = 0;
            try { holder : Holder; }
            catch (error : Throwable&) { code = error.getCode(); }
            return code;
        }
        attemptCount() : int { return attempts; }
        dropCount() : int { return drops; }
        destructionOrder() : int { return order; }
    )SRC");
    REQUIRE(jit);
    auto attempts = jit->lookup_symbol<int (*)()>("attemptCount");
    auto drops = jit->lookup_symbol<int (*)()>("dropCount");
    auto order = jit->lookup_symbol<int (*)()>("destructionOrder");
    REQUIRE(attempts);
    REQUIRE(drops);
    REQUIRE(order);
    struct Expectation { int failAt; int code; int attempts; int drops; int order; };
    const Expectation expectations[] = {
        {0, 0, 6, 6, 654321},
        {1, 924, 1, 0, 0},
        {2, 924, 2, 1, 1},
        {3, 924, 3, 2, 21},
        {4, 924, 4, 3, 321},
        {5, 924, 5, 4, 4321},
        {6, 924, 6, 5, 54321},
    };
    for (const auto* name : {"localAttempt", "memberAttempt"}) {
        auto run = jit->lookup_symbol<int (*)(int)>(name);
        REQUIRE(run);
        for (const auto& expected : expectations) {
            INFO(name << " failAt=" << expected.failAt);
            int code = -1;
            REQUIRE_NOTHROW(code = run(expected.failAt));
            INFO("attempts=" << attempts() << " drops=" << drops() << " order=" << order());
            CHECK(code == expected.code);
            CHECK(attempts() == expected.attempts);
            CHECK(drops() == expected.drops);
            CHECK(order() == expected.order);
        }
    }
}

TEST_CASE("Nested sized aggregate array members default-construct their leaves",
          "[gen][array][nested][constructor][lifecycle][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"SRC(
        module nested_aggregate_default_member;
        attempts : int = 0;
        drops : int = 0;
        misordered : int = 0;
        class Element {
            public id : int = 0;
            public value : int = 1;
            public Element() { id = ++attempts; }
            public ~Element() {
                if (id != attempts - drops) ++misordered;
                ++drops;
            }
        }
        class Holder {
            public values : Element[2][3];
            public Holder() {}
        }
        run() : int {
            attempts = 0; drops = 0; misordered = 0;
            {
                holder : Holder;
                if (holder.values.size != 3u) return 1;
                if (holder.values[0].size != 2u || holder.values[2].size != 2u) return 2;
                if (holder.values[0][0].id != 1 || holder.values[2][1].id != 6) return 3;
                if (holder.values[1][1].value != 1) return 4;
                if (attempts != 6 || drops != 0) return 5;
            }
            return attempts == 6 && drops == 6 && misordered == 0 ? 0 : 6;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("run");
    REQUIRE(run);
    CHECK(run() == 0);
}

TEST_CASE("Nested sized aggregate array members use synthesized default constructors",
          "[gen][array][nested][constructor][lifecycle][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"SRC(
        module nested_aggregate_implicit_container;
        attempts : int = 0;
        drops : int = 0;
        misordered : int = 0;
        struct Element {
            public id : int = 0;
            public Element() { id = ++attempts; }
            public ~Element() {
                if (id != attempts - drops) ++misordered;
                ++drops;
            }
        }
        class Slot {
            public id : int = 0;
            public Slot() { id = ++attempts; }
            public ~Slot() {
                if (id != attempts - drops) ++misordered;
                ++drops;
            }
        }
        struct Cell { public value : int = 7; }
        struct ImplicitHolder { public values : Element[2][3]; }
        class ImplicitSlots { public values : Slot[2][3]; }
        struct ImplicitCells { public cells : Cell[2][3]; }
        reset() { attempts = 0; drops = 0; misordered = 0; }
        structHolder() : int {
            reset();
            {
                holder : ImplicitHolder;
                if (holder.values.size != 3u) return 1;
                if (holder.values[0].size != 2u || holder.values[2].size != 2u) return 2;
                if (holder.values[0][0].id != 1 || holder.values[2][1].id != 6) return 3;
                if (attempts != 6 || drops != 0) return 4;
            }
            return attempts == 6 && drops == 6 && misordered == 0 ? 0 : 5;
        }
        classHolder() : int {
            reset();
            {
                holder : ImplicitSlots;
                if (holder.values.size != 3u) return 1;
                if (holder.values[0].size != 2u || holder.values[2].size != 2u) return 2;
                if (holder.values[0][0].id != 1 || holder.values[2][1].id != 6) return 3;
                if (attempts != 6 || drops != 0) return 4;
            }
            return attempts == 6 && drops == 6 && misordered == 0 ? 0 : 5;
        }
        defaultedLeaves() : int {
            cells : ImplicitCells;
            if (cells.cells.size != 3u || cells.cells[1].size != 2u) return 1;
            if (cells.cells[0][0].value != 7 || cells.cells[2][1].value != 7) return 2;
            return 0;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    for (const auto* name : {"structHolder", "classHolder", "defaultedLeaves"}) {
        INFO(name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        CHECK(run() == 0);
    }
}

TEST_CASE("Nested global aggregate arrays default-construct and finalize their leaves",
          "[gen][array][nested][global][lifecycle][regression]") {
    auto jit = gen_jit(R"SRC(
        module nested_global_array_default_lifetime;
        attempts : int = 0;
        order : int = 0;
        class Element {
            id : int;
            public Element() { id = ++attempts; }
            public ~Element() { order = order * 10 + id; }
            public get() : int { return id; }
        }
        grid : Element[2][3];
        count() : int { return attempts; }
        shape() : int {
            if (grid.size != 3u) return 1;
            if (grid[0].size != 2u || grid[2].size != 2u) return 2;
            if (grid[0][0].get() != 1 || grid[2][1].get() != 6) return 3;
            return 0;
        }
        destructionOrder() : int { return order; }
    )SRC");
    REQUIRE(jit);
    auto count = jit->lookup_symbol<int (*)()>("count");
    auto shape = jit->lookup_symbol<int (*)()>("shape");
    auto order = jit->lookup_symbol<int (*)()>("destructionOrder");
    REQUIRE(count);
    REQUIRE(shape);
    REQUIRE(order);
    CHECK(count() == 6);
    CHECK(shape() == 0);
    CHECK(order() == 0);
    jit->finalize_runtime();
    CHECK(order() == 654321);
}

TEST_CASE("Nested sized aggregate arrays evaluate defaulted constructor parameters for every leaf",
          "[gen][array][nested][constructor][lifecycle][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"SRC(
        module nested_aggregate_defaulted_parameter;
        attempts : int = 0;
        drops : int = 0;
        failAt : int = 0;
        struct Element {
            public id : int = 0;
            public value : int = 0;
            public Element(number : int = 7) {
                id = ++attempts;
                value = number;
                if (id == failAt) throw Exception(931);
            }
            public ~Element() { ++drops; }
        }
        struct Holder { public values : Element[2][3]; }
        reset(failure : int) { attempts = 0; drops = 0; failAt = failure; }
        local() : int {
            reset(0);
            {
                grid : Element[2][3];
                if (grid.size != 3u || grid[0].size != 2u || grid[2].size != 2u) return 1;
                if (grid[0][0].value != 7 || grid[2][1].value != 7) return 2;
                if (grid[0][0].id != 1 || grid[2][1].id != 6) return 3;
                if (attempts != 6 || drops != 0) return 4;
            }
            return attempts == 6 && drops == 6 ? 0 : 5;
        }
        member() : int {
            reset(0);
            {
                holder : Holder;
                if (holder.values.size != 3u || holder.values[1].size != 2u) return 1;
                if (holder.values[0][1].value != 7 || holder.values[2][0].value != 7) return 2;
                if (attempts != 6 || drops != 0) return 3;
            }
            return attempts == 6 && drops == 6 ? 0 : 4;
        }
        failure() : int {
            reset(4);
            code : int = 0;
            try { grid : Element[2][3]; }
            catch (error : Throwable&) { code = error.getCode(); }
            return code == 931 && attempts == 4 && drops == 3 ? 0 : 1;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    for (const auto* name : {"local", "member", "failure"}) {
        INFO(name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        CHECK(run() == 0);
    }
}

TEST_CASE("Nested sized aggregate arrays reject uniform constructor arguments",
          "[gen][array][nested][constructor][regression]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module nested_aggregate_uniform_arguments;
        struct Element { public Element(number : int) {} }
        test() { grid : Element[2](5)[3]; }
    )SRC"));
}

TEST_CASE("Nested sized aggregate arrays finish replacement after multiple destructor failures",
          "[gen][array][nested][lifetime][exceptions][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"SRC(
        module nested_aggregate_replaced_throw;
        armed : bool = false;
        oldSeen : int = 0;
        oldDrops : int = 0;
        newDrops : int = 0;

        struct Tracked {
            public value : int = 1;
            Tracked() {}
            ~Tracked() {
                if (value == 1) {
                    ++oldDrops;
                    ++oldSeen;
                    if (armed && (oldSeen == 2 || oldSeen == 3)) throw FatalError(940);
                } else {
                    ++newDrops;
                }
            }
        }

        make() : Tracked[2][2] {
            result : Tracked[2][2];
            result[0][0].value = 7;
            result[0][1].value = 8;
            result[1][0].value = 9;
            result[1][1].value = 10;
            return result;
        }

        test() : int {
            oldSeen = 0; oldDrops = 0; newDrops = 0; armed = false;
            code : int = 0;
            {
                destination : Tracked[2][2];
                armed = true;
                try { destination = make(); }
                catch (error : FatalError&) { code = error.getCode(); }
                armed = false;
                if (code != 940) return 1;
                if (oldDrops != 4) return 2;
                if (newDrops != 0) return 3;
                if (destination[0][0].value != 7 || destination[0][1].value != 8) return 4;
                if (destination[1][0].value != 9 || destination[1][1].value != 10) return 5;
            }
            if (oldDrops != 4) return 6;
            return newDrops == 4 ? 0 : 7;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

TEST_CASE("Nested sized aggregate arrays validate their default constructor",
          "[gen][array][nested][constructor][regression]") {
    SECTION("no matching default constructor") {
        REQUIRE_THROWS(gen_jit_throws(R"SRC(
            module nested_array_missing_default_constructor;
            class Value { public Value(number : int) {} }
            test() { values : Value[2][2]; }
        )SRC"));
    }
    SECTION("private default constructor") {
        REQUIRE_THROWS(gen_jit_throws(R"SRC(
            module nested_array_private_default_constructor;
            class Value { private Value() {} }
            test() { values : Value[2][2]; }
        )SRC"));
    }
    SECTION("abstract class") {
        REQUIRE_THROWS(gen_jit_throws(R"SRC(
            module nested_array_abstract_default_constructor;
            abstract class Value { public abstract get() : int; }
            test() { values : Value[2][2]; }
        )SRC"));
    }
    SECTION("member without a matching default constructor") {
        REQUIRE_THROWS(gen_jit_throws(R"SRC(
            module nested_member_missing_default_constructor;
            class Value { public Value(number : int) {} }
            class Holder { public values : Value[2][2]; public Holder() {} }
            test() { holder : Holder; }
        )SRC"));
    }
    SECTION("zero extent does not require default construction") {
        auto jit = gen_jit(R"SRC(
            module nested_array_empty_without_default_constructor;
            class Value { public Value(number : int) {} }
            test() : int {
                noRows : Value[2][0];
                emptyRows : Value[0][2];
                if (noRows.size != 0u) return 1;
                if (emptyRows.size != 2u || emptyRows[0].size != 0u || emptyRows[1].size != 0u) return 2;
                return 0;
            }
        )SRC");
        REQUIRE(jit);
        auto run = jit->lookup_symbol<int (*)()>("test");
        REQUIRE(run);
        CHECK(run() == 0);
    }
}
