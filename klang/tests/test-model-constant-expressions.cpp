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

#include <catch2/catch_all.hpp>

#include "helpers.hpp"
#include "../src/model/constant_value.hpp"
#include "../src/model/constant_evaluator.hpp"
#include "../src/model/context.hpp"

#include <cmath>
#include <limits>

namespace {

std::shared_ptr<k::model::expression> get_return_expr(
    const std::shared_ptr<k::compiler>& comp,
    const std::string& func_name
) {
    if (!comp || !comp->get_unit()) return nullptr;
    auto root_ns = comp->get_unit()->get_root_namespace();
    if (!root_ns) return nullptr;
    auto func = root_ns->get_function(func_name);
    if (!func || !func->get_block()) return nullptr;
    for (auto& stmt : func->get_block()->get_statements()) {
        if (auto ret = std::dynamic_pointer_cast<k::model::return_statement>(stmt)) {
            return ret->get_expression();
        }
    }
    return nullptr;
}

} // anonymous namespace

// ════════════════════════════════════════════════════════════════════════════
//  1. Scalar literals & primitives
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — scalar literals", "[model][const_expr][scalar]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_01;
        test_int() : int { return 42; }
        test_bool() : bool { return true; }
        test_char() : char { return 'z'; }
    )SRC");
    REQUIRE(comp != nullptr);

    auto e_int = get_return_expr(comp, "test_int");
    REQUIRE(e_int != nullptr);
    CHECK(e_int->is_constant());
    CHECK(e_int->get_constant_value().get_int64() == 42);

    auto e_bool = get_return_expr(comp, "test_bool");
    REQUIRE(e_bool != nullptr);
    CHECK(e_bool->is_constant());
    CHECK(e_bool->get_constant_value().get_bool() == true);

    auto e_char = get_return_expr(comp, "test_char");
    REQUIRE(e_char != nullptr);
    CHECK(e_char->is_constant());
    CHECK(e_char->get_constant_value().get_int64() == 'z');
}

// ════════════════════════════════════════════════════════════════════════════
//  2. Enumerations
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — enum entries", "[model][const_expr][enum]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_02;
        enum Color {
            Red = 1;
            Green = 2;
            Blue = 4;
        }
        test_enum() : Color { return Color::Green; }
    )SRC");
    REQUIRE(comp != nullptr);

    auto expr = get_return_expr(comp, "test_enum");
    REQUIRE(expr != nullptr);
    CHECK(expr->is_constant());
    CHECK(expr->get_constant_value().is_enum());
    CHECK(expr->get_constant_value().get_enum().raw_value == 2);
    CHECK(expr->get_constant_value().get_enum().name == "Green");
}

// ════════════════════════════════════════════════════════════════════════════
//  3. Binary and unary arithmetic operations
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — arithmetic operations", "[model][const_expr][arithmetic]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_03;
        test_add() : int { return 10 + 20; }
        test_sub() : int { return 100 - 35; }
        test_mul() : int { return 6 * 7; }
        test_div() : int { return 42 / 2; }
        test_mod() : int { return 43 % 10; }
        test_prec() : int { return 2 + 3 * 4; }
        test_shl() : int { return 1 << 4; }
        test_band() : int { return 0xFF & 0x0F; }
        test_bor() : int { return 0x10 | 0x01; }
        test_bxor() : int { return 0x11 ^ 0x01; }
        test_neg() : int { return -42; }
        test_bnot() : int { return ~0; }
    )SRC");
    REQUIRE(comp != nullptr);

    auto check_fn = [&](const std::string& name, int64_t expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_int64() == expected);
    };

    check_fn("test_add", 30);
    check_fn("test_sub", 65);
    check_fn("test_mul", 42);
    check_fn("test_div", 21);
    check_fn("test_mod", 3);
    check_fn("test_prec", 14);
    check_fn("test_shl", 16);
    check_fn("test_band", 15);
    check_fn("test_bor", 17);
    check_fn("test_bxor", 16);
    check_fn("test_neg", -42);
    check_fn("test_bnot", -1);
}

// ════════════════════════════════════════════════════════════════════════════
//  4. Binary comparisons and spaceship
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — comparisons", "[model][const_expr][comparison]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_04;
        test_eq() : bool { return 10 == 10; }
        test_ne() : bool { return 10 != 20; }
        test_lt() : bool { return 5 < 10; }
        test_le() : bool { return 10 <= 10; }
        test_gt() : bool { return 20 > 10; }
        test_ge() : bool { return 10 >= 15; }
        test_space_lt() : int { return 5 <=> 10; }
        test_space_eq() : int { return 10 <=> 10; }
        test_space_gt() : int { return 20 <=> 10; }
    )SRC");
    REQUIRE(comp != nullptr);

    auto check_bool = [&](const std::string& name, bool expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_bool() == expected);
    };

    auto check_int = [&](const std::string& name, int64_t expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_int64() == expected);
    };

    check_bool("test_eq", true);
    check_bool("test_ne", true);
    check_bool("test_lt", true);
    check_bool("test_le", true);
    check_bool("test_gt", true);
    check_bool("test_ge", false);

    check_int("test_space_lt", -1);
    check_int("test_space_eq", 0);
    check_int("test_space_gt", 1);
}

TEST_CASE("Constant expression — high-bit unsigned 64-bit comparisons",
          "[model][const_expr][comparison][unsigned][regression]") {
    using k::model::comparison_op;
    using k::model::constant_value;

    auto compare = [](comparison_op op, const constant_value& l, const constant_value& r) {
        auto res = k::model::constant_evaluator::eval_comparison(op, l, r);
        REQUIRE(res.has_value());
        return *res;
    };

    const constant_value high(uint64_t{1} << 63);
    const constant_value max(UINT64_MAX);
    const constant_value one(uint64_t{1});

    CHECK(compare(comparison_op::LESS, one, high).get_bool());
    CHECK(compare(comparison_op::LESS_EQUAL, high, max).get_bool());
    CHECK(compare(comparison_op::GREATER, max, one).get_bool());
    CHECK_FALSE(compare(comparison_op::GREATER_EQUAL, one, high).get_bool());
    CHECK(compare(comparison_op::SPACESHIP, high, one).get_int64() == 1);

    // Signed negatives are sign-extended and stay below any high-bit unsigned value.
    for (const auto& negative : {constant_value(static_cast<short>(-1)),
                                 constant_value(-1), constant_value(-1L)}) {
        CHECK_FALSE(compare(comparison_op::EQUAL, max, negative).get_bool());
        CHECK(compare(comparison_op::NOT_EQUAL, negative, max).get_bool());
        CHECK(compare(comparison_op::LESS, negative, high).get_bool());
        CHECK(compare(comparison_op::GREATER, high, negative).get_bool());
        CHECK(compare(comparison_op::SPACESHIP, negative, max).get_int64() == -1);
    }
}

TEST_CASE("Constant expression — high-bit unsigned values compared with floats",
          "[model][const_expr][comparison][unsigned][regression]") {
    using k::model::comparison_op;
    using k::model::constant_value;

    auto compare = [](comparison_op op, const constant_value& l, const constant_value& r) {
        auto res = k::model::constant_evaluator::eval_comparison(op, l, r);
        REQUIRE(res.has_value());
        return *res;
    };

    for (uint64_t value : {uint64_t{1} << 63, UINT64_MAX}) {
        const constant_value high(value);
        for (const auto& small : {constant_value(1.5), constant_value(1.5f)}) {
            CHECK(compare(comparison_op::GREATER, high, small).get_bool());
            CHECK(compare(comparison_op::LESS, small, high).get_bool());
            CHECK(compare(comparison_op::SPACESHIP, high, small).get_int64() == 1);
            CHECK(compare(comparison_op::SPACESHIP, small, high).get_int64() == -1);
        }
    }
    CHECK(compare(comparison_op::EQUAL, constant_value(uint64_t{1} << 63),
                  constant_value(9223372036854775808.0)).get_bool());
}

TEST_CASE("Constant expression — float to integer conversion boundaries",
          "[model][const_expr][cast][regression]") {
    using k::model::constant_value;
    using k::model::primitive_type;

    auto ctx = k::model::context::create();
    auto cast = [&](double value, primitive_type::PRIMITIVE_TYPE target) {
        return k::model::constant_evaluator::cast_to_type(constant_value(value), ctx->from_type(target));
    };

    struct target_t { primitive_type::PRIMITIVE_TYPE type; int width; bool is_signed; };
    for (const auto& t : {target_t{primitive_type::BYTE, 8, true},
                          target_t{primitive_type::UNSIGNED_BYTE, 8, false},
                          target_t{primitive_type::SHORT, 16, true},
                          target_t{primitive_type::UNSIGNED_SHORT, 16, false},
                          target_t{primitive_type::INT, 32, true},
                          target_t{primitive_type::UNSIGNED_INT, 32, false},
                          target_t{primitive_type::CHAR, 32, false},
                          target_t{primitive_type::LONG, 64, true},
                          target_t{primitive_type::UNSIGNED_LONG, 64, false},
                          target_t{primitive_type::LONG_LONG, 128, true},
                          target_t{primitive_type::UNSIGNED_LONG_LONG, 128, false}}) {
        INFO("width " << t.width << (t.is_signed ? " signed" : " unsigned"));
        const double limit = std::ldexp(1.0, t.is_signed ? t.width - 1 : t.width);
        const double minimum = t.is_signed ? -limit : 0.0;
        CHECK(cast(minimum, t.type).has_value());
        CHECK(cast(std::nextafter(limit, 0.0), t.type).has_value());
        CHECK_FALSE(cast(limit, t.type).has_value());
        // The next value below the minimum which does not truncate back into range.
        const double below = t.is_signed ? std::min(minimum - 1.0, std::nextafter(minimum, -HUGE_VAL)) : -1.0;
        CHECK_FALSE(cast(below, t.type).has_value());
        CHECK_FALSE(cast(std::numeric_limits<double>::quiet_NaN(), t.type).has_value());
        CHECK_FALSE(cast(std::numeric_limits<double>::infinity(), t.type).has_value());
        CHECK_FALSE(cast(-std::numeric_limits<double>::infinity(), t.type).has_value());
        if (!t.is_signed) CHECK(cast(-0.5, t.type).has_value());
    }
}

TEST_CASE("Constant expression — integer operations without undefined behaviour",
          "[model][const_expr][arithmetic][regression]") {
    using k::model::binary_arith_op;
    using k::model::constant_value;
    using k::model::primitive_type;

    auto ctx = k::model::context::create();
    auto eval = [&](binary_arith_op op, const constant_value& l, const constant_value& r,
                    primitive_type::PRIMITIVE_TYPE type) {
        return k::model::constant_evaluator::eval_binary_arithmetic(op, l, r, ctx->from_type(type));
    };

    const constant_value max(UINT64_MAX);
    const constant_value one(uint64_t{1});
    auto sum = eval(binary_arith_op::ADD, max, one, primitive_type::UNSIGNED_LONG);
    REQUIRE(sum.has_value());
    CHECK(sum->get_uint64() == 0);
    auto product = eval(binary_arith_op::MUL, max, max, primitive_type::UNSIGNED_LONG);
    REQUIRE(product.has_value());
    CHECK(product->get_uint64() == 1);

    const constant_value long_min(static_cast<long>(INT64_MIN));
    for (auto op : {binary_arith_op::DIV, binary_arith_op::MOD}) {
        CHECK_FALSE(eval(op, long_min, constant_value(-1L), primitive_type::LONG).has_value());
        CHECK_FALSE(eval(op, constant_value(INT32_MIN), constant_value(-1), primitive_type::INT).has_value());
    }

    for (auto op : {binary_arith_op::SHIFT_LEFT, binary_arith_op::SHIFT_RIGHT}) {
        CHECK_FALSE(eval(op, one, constant_value(uint64_t{64}), primitive_type::UNSIGNED_LONG).has_value());
        CHECK_FALSE(eval(op, constant_value(1), constant_value(-1), primitive_type::INT).has_value());
        CHECK_FALSE(eval(op, constant_value(1u), constant_value(32u), primitive_type::UNSIGNED_INT).has_value());
        CHECK(eval(op, constant_value(1u), constant_value(31u), primitive_type::UNSIGNED_INT).has_value());
    }
}

// ════════════════════════════════════════════════════════════════════════════
//  5. Logical expressions and ternary conditionals
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — logical and ternary", "[model][const_expr][logical]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_05;
        test_and_t() : bool { return true && true; }
        test_and_f() : bool { return true && false; }
        test_or_t() : bool { return false || true; }
        test_or_f() : bool { return false || false; }
        test_not() : bool { return !true; }
        test_ternary_t() : int { return true ? 42 : 100; }
        test_ternary_f() : int { return false ? 42 : 100; }
    )SRC");
    REQUIRE(comp != nullptr);

    auto check_bool = [&](const std::string& name, bool expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_bool() == expected);
    };

    auto check_int = [&](const std::string& name, int64_t expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_int64() == expected);
    };

    check_bool("test_and_t", true);
    check_bool("test_and_f", false);
    check_bool("test_or_t", true);
    check_bool("test_or_f", false);
    check_bool("test_not", false);

    check_int("test_ternary_t", 42);
    check_int("test_ternary_f", 100);
}

// ════════════════════════════════════════════════════════════════════════════
//  6. Primitive casts
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — primitive casts", "[model][const_expr][cast]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_06;
        test_cast_int() : int { return (int)3.14; }
        test_cast_byte() : unsigned byte { return (unsigned byte)257; }
    )SRC");
    REQUIRE(comp != nullptr);

    auto e1 = get_return_expr(comp, "test_cast_int");
    REQUIRE(e1 != nullptr);
    CHECK(e1->is_constant());
    CHECK(e1->get_constant_value().get_int64() == 3);

    auto e2 = get_return_expr(comp, "test_cast_byte");
    REQUIRE(e2 != nullptr);
    CHECK(e2->is_constant());
    CHECK(e2->get_constant_value().get_uint64() == 1);
}

// ════════════════════════════════════════════════════════════════════════════
//  7. Struct designated initializers and member access
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — struct construction and field access", "[model][const_expr][struct]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_07;
        struct Point {
            public x : int;
            public y : int;
        }

        struct Rect {
            public origin : Point;
            public width : int;
            public height : int;
        }

        test_field_x() : int {
            return Point{ .x = 10, .y = 20 }.x;
        }

        test_field_y() : int {
            return Point{ .x = 10, .y = 20 }.y;
        }

        test_field_arith() : int {
            return Point{ .x = 10, .y = 20 }.x + Point{ .x = 3, .y = 7 }.y;
        }

        test_partial_init() : int {
            return Point{ .x = 15 }.y;
        }

        test_nested_struct() : int {
            return Rect{ .origin = Point{ .x = 5, .y = 12 }, .width = 100, .height = 50 }.origin.y;
        }
    )SRC");
    REQUIRE(comp != nullptr);

    auto check_fn = [&](const std::string& name, int64_t expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_int64() == expected);
    };

    check_fn("test_field_x", 10);
    check_fn("test_field_y", 20);
    check_fn("test_field_arith", 17);
    check_fn("test_partial_init", 0);
    check_fn("test_nested_struct", 12);
}

// ════════════════════════════════════════════════════════════════════════════
//  8. Union construction and alternative access
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — union construction and alternative access", "[model][const_expr][union]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_08;
        union Value {
            i : int;
            d : double;
        }

        test_union_direct() : int {
            return Value(42).i;
        }

        test_union_arith() : int {
            return Value(21).i * 2;
        }
    )SRC");
    REQUIRE(comp != nullptr);

    auto check_fn = [&](const std::string& name, int64_t expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_int64() == expected);
    };

    check_fn("test_union_direct", 42);
    check_fn("test_union_arith", 42);
}

// ════════════════════════════════════════════════════════════════════════════
//  9. Complex combined expressions (struct + enum + union + arithmetic)
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — combined operations", "[model][const_expr][combined]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_09;
        enum Flags {
            A = 1;
            B = 2;
            C = 4;
        }

        struct Point {
            public x : int;
            public y : int;
        }

        struct Rect {
            public origin : Point;
            public width : int;
            public height : int;
        }

        union Val {
            i : int;
            d : double;
        }

        test_enum_arith() : int {
            return Flags::A + Flags::B * 3;
        }

        test_enum_cmp() : bool {
            return (Flags::A < Flags::B) && (Flags::B == Flags::B);
        }

        test_complex_struct_union() : int {
            return Point{ .x = 10, .y = 20 }.x * 2 +
                   Rect{ .origin = Point{ .x = 5, .y = 15 }, .width = 100, .height = 50 }.origin.y +
                   Val(30).i;
        }
    )SRC");
    REQUIRE(comp != nullptr);

    auto e1 = get_return_expr(comp, "test_enum_arith");
    REQUIRE(e1 != nullptr);
    CHECK(e1->is_constant());
    CHECK(e1->get_constant_value().get_int64() == 7);

    auto e2 = get_return_expr(comp, "test_enum_cmp");
    REQUIRE(e2 != nullptr);
    CHECK(e2->is_constant());
    CHECK(e2->get_constant_value().get_bool() == true);

    auto e3 = get_return_expr(comp, "test_complex_struct_union");
    REQUIRE(e3 != nullptr);
    CHECK(e3->is_constant());
    CHECK(e3->get_constant_value().get_int64() == (10 * 2 + 15 + 30));
}

// ════════════════════════════════════════════════════════════════════════════
//  10. Propagation of const-declared variables (local and global)
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — const variable propagation", "[model][const_expr][const_var]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_10;

        const GLOBAL_CONST : int = 100;

        struct Point {
            public x : int;
            public y : int;
        }

        const GLOBAL_POINT : Point = Point{ .x = 5, .y = 10 };

        union Val {
            i : int;
            d : double;
        }

        const GLOBAL_UNION : Val = Val(42);

        test_local_const() : int {
            const a : int = 10;
            return a + 5;
        }

        test_chained_const() : int {
            const x : int = 2;
            const y : int = x * 10;
            return y + 3;
        }

        test_global_const() : int {
            return GLOBAL_CONST * 2;
        }

        test_local_struct_const() : int {
            const pt : Point = Point{ .x = 10, .y = 20 };
            return pt.x + pt.y;
        }

        test_local_struct_brace_const() : int {
            const pt : Point { .x = 15, .y = 25 };
            return pt.x * 2 + pt.y;
        }

        test_global_struct_const() : int {
            return GLOBAL_POINT.x + GLOBAL_POINT.y;
        }

        test_global_union_const() : int {
            return GLOBAL_UNION.i + 8;
        }

        test_mutable_not_propagated() : int {
            x : int = 10;
            return x + 5;
        }
    )SRC");
    REQUIRE(comp != nullptr);

    auto check_const = [&](const std::string& name, int64_t expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_int64() == expected);
    };

    check_const("test_local_const", 15);
    check_const("test_chained_const", 23);
    check_const("test_global_const", 200);
    check_const("test_local_struct_const", 30);
    check_const("test_local_struct_brace_const", 55);
    check_const("test_global_struct_const", 15);
    check_const("test_global_union_const", 50);

    auto e_mut = get_return_expr(comp, "test_mutable_not_propagated");
    REQUIRE(e_mut != nullptr);
    CHECK_FALSE(e_mut->is_constant());
}

// ════════════════════════════════════════════════════════════════════════════
//  11. Constant arrays (literals, indexing, .size)
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — constant arrays", "[model][const_expr][array]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_11;

        const GLOBAL_ARR : int[4] { 2, 4, 6, 8 };

        struct Point {
            public x : int;
            public y : int;
        }

        const GLOBAL_PTS : Point[2] {
            Point{ .x = 1, .y = 2 },
            Point{ .x = 3, .y = 4 }
        };

        test_array_literal_index() : int {
            return int[]{ 10, 20, 30 }[1];
        }

        test_array_literal_size() : unsigned int {
            return int[]{ 1, 2, 3, 4 }.size;
        }

        test_local_array_const() : int {
            const arr : int[3] { 100, 200, 300 };
            return arr[0] + arr[2];
        }

        test_local_array_size() : unsigned int {
            const arr : int[3] { 100, 200, 300 };
            return arr.size;
        }

        test_global_array_const() : int {
            return GLOBAL_ARR[3] * (int)GLOBAL_ARR.size;
        }

        test_struct_array_const() : int {
            return GLOBAL_PTS[1].x + GLOBAL_PTS[0].y;
        }

        test_out_of_bounds() : int {
            const arr : int[3] { 10, 20, 30 };
            return arr[10];
        }
    )SRC");
    REQUIRE(comp != nullptr);

    auto check_const = [&](const std::string& name, int64_t expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_int64() == expected);
    };

    check_const("test_array_literal_index", 20);
    check_const("test_array_literal_size", 4);
    check_const("test_local_array_const", 400);
    check_const("test_local_array_size", 3);
    check_const("test_global_array_const", 32);
    check_const("test_struct_array_const", 5);

    auto e_oob = get_return_expr(comp, "test_out_of_bounds");
    REQUIRE(e_oob != nullptr);
    CHECK_FALSE(e_oob->is_constant());
}

// ════════════════════════════════════════════════════════════════════════════
//  12. Non-constant expressions boundary checks
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — non-constant expressions remain non-const", "[model][const_expr][boundary]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_12;
        test_param(x : int) : int {
            return x + 10;
        }

        class MyClass {
            public v : int;
        }

        test_class() : int {
            c : MyClass;
            return c.v;
        }
    )SRC");
    REQUIRE(comp != nullptr);

    auto e_param = get_return_expr(comp, "test_param");
    REQUIRE(e_param != nullptr);
    CHECK_FALSE(e_param->is_constant());

    auto e_class = get_return_expr(comp, "test_class");
    REQUIRE(e_class != nullptr);
    CHECK_FALSE(e_class->is_constant());
}

// ════════════════════════════════════════════════════════════════════════════
//  13. Direct LLVM IR emission optimization verification
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — direct LLVM IR constant emission", "[model][const_expr][llvm_opt]") {
    auto jit = gen_jit(R"SRC(
        module model_constant_expressions_13;

        struct Point {
            public x : int;
            public y : int;
        }

        const G_PT : Point = Point{ .x = 10, .y = 20 };
        const G_ARR : int[3] { 100, 200, 300 };

        test_fold() : int {
            const a : int = 15;
            const b : int = 25;
            return (a + b) * 2 + G_PT.x + G_ARR[1];
        }
    )SRC", false, false); // optimize=false to verify unoptimized frontend emission

    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_fold");
    REQUIRE(fn != nullptr);
    // (15 + 25) * 2 + 10 + 200 = 290
    CHECK(fn() == 290);
}

// ════════════════════════════════════════════════════════════════════════════
//  14. Advanced in-line array initialization (empty slots, padding, uniform)
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — in-line array empty slots, padding and uniform init", "[model][const_expr][array_advanced]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_14;

        const ARR_EMPTY_SLOTS : int[5] { 10, , 30 };
        const ARR_PADDING : int[4] { 7, 8 };
        const ARR_UNIFORM : int(42)[4];

        test_empty_slot_val() : int { return ARR_EMPTY_SLOTS[0]; }
        test_empty_slot_default() : int { return ARR_EMPTY_SLOTS[1]; }
        test_empty_slot_after() : int { return ARR_EMPTY_SLOTS[2]; }
        test_empty_slot_pad() : int { return ARR_EMPTY_SLOTS[3]; }
        test_empty_slot_size() : unsigned int { return ARR_EMPTY_SLOTS.size; }

        test_padding_val0() : int { return ARR_PADDING[0]; }
        test_padding_val1() : int { return ARR_PADDING[1]; }
        test_padding_pad2() : int { return ARR_PADDING[2]; }
        test_padding_pad3() : int { return ARR_PADDING[3]; }

        test_uniform_0() : int { return ARR_UNIFORM[0]; }
        test_uniform_3() : int { return ARR_UNIFORM[3]; }
        test_uniform_size() : unsigned int { return ARR_UNIFORM.size; }
    )SRC");
    REQUIRE(comp != nullptr);

    auto check_fn = [&](const std::string& name, int64_t expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_int64() == expected);
    };

    check_fn("test_empty_slot_val", 10);
    check_fn("test_empty_slot_default", 0);
    check_fn("test_empty_slot_after", 30);
    check_fn("test_empty_slot_pad", 0);
    check_fn("test_empty_slot_size", 5);

    check_fn("test_padding_val0", 7);
    check_fn("test_padding_val1", 8);
    check_fn("test_padding_pad2", 0);
    check_fn("test_padding_pad3", 0);

    check_fn("test_uniform_0", 42);
    check_fn("test_uniform_3", 42);
    check_fn("test_uniform_size", 4);
}

// ════════════════════════════════════════════════════════════════════════════
//  15. Structs containing arrays and array comparisons
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Constant expression — struct with array and array comparisons", "[model][const_expr][array_struct_cmp]") {
    auto comp = compile_model(R"SRC(
        module model_constant_expressions_15;

        struct Packet {
            public header : int;
            public payload : int[3];
        }

        const PKT : Packet = Packet{ .header = 100, .payload = int[]{ 10, 20, 30 } };
        const PKT_NESTED : Packet = Packet{ .header = 200, .payload = { 40, 50, 60 } };

        test_pkt_header() : int { return PKT.header; }
        test_pkt_payload_0() : int { return PKT.payload[0]; }
        test_pkt_payload_2() : int { return PKT.payload[2]; }
        test_pkt_payload_size() : unsigned int { return PKT.payload.size; }

        test_pkt_nested_0() : int { return PKT_NESTED.payload[0]; }
        test_pkt_nested_1() : int { return PKT_NESTED.payload[1]; }

        test_arr_elem_eq() : bool { return int[]{ 1, 2, 3 }[1] == int[]{ 1, 2, 3 }[1]; }
        test_arr_elem_ne() : bool { return int[]{ 1, 2, 3 }[2] != int[]{ 1, 2, 4 }[2]; }
    )SRC");
    REQUIRE(comp != nullptr);

    auto check_int = [&](const std::string& name, int64_t expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_int64() == expected);
    };

    auto check_bool = [&](const std::string& name, bool expected) {
        auto expr = get_return_expr(comp, name);
        REQUIRE(expr != nullptr);
        CHECK(expr->is_constant());
        CHECK(expr->get_constant_value().get_bool() == expected);
    };

    check_int("test_pkt_header", 100);
    check_int("test_pkt_payload_0", 10);
    check_int("test_pkt_payload_2", 30);
    check_int("test_pkt_payload_size", 3);

    check_int("test_pkt_nested_0", 40);
    check_int("test_pkt_nested_1", 50);

    check_bool("test_arr_elem_eq", true);
    check_bool("test_arr_elem_ne", true);
}












