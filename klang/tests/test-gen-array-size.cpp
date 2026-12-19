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
 * Tests for virtual array member "size".
 *
 * Arrays expose a virtual read-only member `size` that returns the element
 * count as an unsigned int (i32), stored in field 0 of the LLVM struct.
 * Access is via `.` (direct / reference) or `->` (pointer / link / view / owner).
 */

#include <catch2/catch_all.hpp>

#include "helpers.hpp"

// ─────────────────────────────────────────────────────────────────────────────
// Direct / reference access (.)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("Array .size — sized array direct access", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_01;

        gen_array_size_01() : unsigned int {
            arr : int[5]{10, 20, 30, 40, 50};
            return arr.size;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_01");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 5);
}

TEST_CASE("Array .size — sized array via reference parameter", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_02;

        get_size(a : int[3]&) : unsigned int {
            return a.size;
        }

        gen_array_size_02() : unsigned int {
            arr : int[3]{1, 2, 3};
            return get_size(arr);
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_02");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 3);
}

// NOTE: int[] (unsized) parameter and indirection tests (int[]*, int[]+, int[]?)
// are not included here because sized→unsized array conversion (e.g. int[4] → int[])
// is not yet supported. The .size feature itself handles unsized arrays correctly;
// only the conversion path is missing.

TEST_CASE("Array .size — empty sized array", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_03;

        gen_array_size_03() : unsigned int {
            arr : int[0]{};
            return arr.size;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_03");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 0);
}

// ─────────────────────────────────────────────────────────────────────────────
// Pointer access (->)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("Array ->size — pointer to sized array", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_04;

        get_size(p : int[4]*) : unsigned int {
            return p->size;
        }

        gen_array_size_04() : unsigned int {
            arr : int[4]{10, 20, 30, 40};
            p : int[4]* = &arr;
            return get_size(p);
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_04");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 4);
}

// ─────────────────────────────────────────────────────────────────────────────
// Link access (->)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("Array ->size — link to sized array", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_05;

        get_size(l : int[3]+) : unsigned int {
            return l->size;
        }

        gen_array_size_05() : unsigned int {
            arr : int[3]{1, 2, 3};
            l : int[3]+ = &arr;
            return get_size(l);
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_05");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 3);
}

// ─────────────────────────────────────────────────────────────────────────────
// Pinned access (->)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("Array ->size — view to sized array", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_06;

        get_size(p : int[2]?) : unsigned int {
            return p->size;
        }

        gen_array_size_06() : unsigned int {
            arr : int[2]{7, 8};
            p : int[2]? = &arr;
            return get_size(p);
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_06");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 2);
}

// ─────────────────────────────────────────────────────────────────────────────
// Owner access (->)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("Array ->size — owner to sized array (new)", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_07;

        gen_array_size_07() : unsigned int {
            o : int[5]! = new int[]{10, 20, 30, 40, 50};
            return o->size;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_07");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 5);
}

// ─────────────────────────────────────────────────────────────────────────────
// Size in expressions
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("Array .size — used in arithmetic expression", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_08;

        gen_array_size_08() : unsigned int {
            arr : int[4]{1, 2, 3, 4};
            return arr.size * 2u;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_08");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 8);
}

TEST_CASE("Array .size — used as loop bound", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_09;

        gen_array_size_09() : int {
            arr : int[4]{10, 20, 30, 40};
            sum : int = 0;
            i : unsigned int = 0u;
            while(i < arr.size) {
                sum += arr[i];
                ++i;
            }
            return sum;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("gen_array_size_09");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 100);
}

// ─────────────────────────────────────────────────────────────────────────────
// Array of arrays: .size on outer and inner
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("Array .size — outer size of array of links to sized arrays", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_10;

        gen_array_size_10() : unsigned int {
            a : int[3]{1, 2, 3};
            b : int[3]{4, 5, 6};
            outer : int[3]+[]{&a, &b};
            return outer.size;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_10");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 2);
}

TEST_CASE("Array ->size — inner array via link (same size)", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_11;

        gen_array_size_11() : unsigned int {
            a : int[3]{1, 2, 3};
            b : int[3]{4, 5, 6};
            outer : int[3]+[]{&a, &b};
            lnk : int[3]+ = outer[1];
            return lnk->size;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_11");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 3);
}

// ─────────────────────────────────────────────────────────────────────────────
// Array of owners to sized arrays
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("Array ->size — array of owners to sized arrays (int[3]![])", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_12;

        gen_array_size_12() : unsigned int {
            arr : int[3]![]{new int[]{1, 2, 3}, new int[]{4, 5, 6}};
            return arr[1]->size;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_12");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 3);
}

TEST_CASE("Array .size — outer size of array of owners", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_13;

        gen_array_size_13() : unsigned int {
            arr : int[3]![]{new int[]{1, 2, 3}, new int[]{4, 5, 6}};
            return arr.size;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_13");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 2);
}

// ─────────────────────────────────────────────────────────────────────────────
// Size as function argument
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("Array .size — passed as function argument", "[gen][array-size]") {
    auto jit = gen_jit(R"SRC(
        module gen_array_size_14;

        identity(n : unsigned int) : unsigned int {
            return n;
        }

        gen_array_size_14() : unsigned int {
            arr : int[7]{1, 2, 3, 4, 5, 6, 7};
            return identity(arr.size);
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<unsigned(*)()>("gen_array_size_14");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 7);
}


TEST_CASE("Array size literals are range checked",
          "[gen][array-size][integer-literal][regression]") {
    SECTION("size above int maximum") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
            module gen_array_size_range_01;
            f() : int { a : int[4294967296L]; return 0; }
        )SRC"), k::log::compiler_error);
    }
    SECTION("size beyond any literal type") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
            module gen_array_size_range_02;
            f() : int { a : int[99999999999999999999999999999999999999999L]; return 0; }
        )SRC"), k::log::compiler_error);
    }
}

TEST_CASE("Array .size - default nested fixed arrays publish inner counts",
          "[gen][array-size][array][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"SRC(
        module gen_array_size_nested_default_2d;

        run() : int {
            grid : int[2][3];
            if (grid.size != 3u) return 1;
            if (grid[0].size != 2u) return 2;
            if (grid[1].size != 2u) return 3;
            if (grid[2].size != 2u) return 4;
            if (grid[0][0] != 0 || grid[1][1] != 0 || grid[2][1] != 0) return 5;
            grid[0][0] = 1;
            grid[1][1] = 4;
            grid[2][1] = 9;
            if (grid.size != 3u || grid[2].size != 2u) return 6;
            return grid[0][0] + grid[1][1] + grid[2][1] == 14 ? 0 : 7;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("run");
    REQUIRE(run != nullptr);
    CHECK(run() == 0);
}

TEST_CASE("Array .size - default deeper nested fixed arrays keep unequal extents",
          "[gen][array-size][array][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"SRC(
        module gen_array_size_nested_default_3d;

        run() : int {
            cube : int[4][3][2];
            if (cube.size != 2u) return 1;
            i : int = 0;
            while (i < 2) {
                if (cube[i].size != 3u) return 2;
                j : int = 0;
                while (j < 3) {
                    if (cube[i][j].size != 4u) return 3;
                    ++j;
                }
                ++i;
            }

            unit : int[1][5];
            if (unit.size != 5u || unit[4].size != 1u) return 4;
            column : int[5][1];
            if (column.size != 1u || column[0].size != 5u) return 5;

            cube[1][2][3] = 42;
            if (cube[1][2].size != 4u || cube[0][0].size != 4u) return 6;
            return cube[1][2][3] == 42 && cube[0][2][3] == 0 ? 0 : 7;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("run");
    REQUIRE(run != nullptr);
    CHECK(run() == 0);
}

TEST_CASE("Array .size - nested fixed array members and globals publish inner counts",
          "[gen][array-size][array][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"SRC(
        module gen_array_size_nested_default_storage;

        created : int = 0;
        destroyed : int = 0;
        table : int[2][3];

        class Cell {
            public tag : int;
            public grid : int[2][3];
            public Cell() : tag(7) { ++created; }
            public ~Cell() { ++destroyed; }
        }

        run() : int {
            if (table.size != 3u || table[2].size != 2u) return 1;
            result : int = 0;
            {
                cells : Cell[2];
                if (created != 2) return 2;
                i : int = 0;
                while (i < 2) {
                    if (cells[i].tag != 7) return 3;
                    if (cells[i].grid.size != 3u) return 4;
                    if (cells[i].grid[0].size != 2u || cells[i].grid[2].size != 2u) return 5;
                    ++i;
                }
                cells[1].grid[2][1] = 5;
                if (cells[1].grid[2][1] != 5 || cells[0].grid[2][1] != 0) return 6;
                result = cells[1].grid[2][1];
            }
            return created == 2 && destroyed == 2 ? result : 7;
        }
    )SRC", false, optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("run");
    REQUIRE(run != nullptr);
    CHECK(run() == 5);
}

