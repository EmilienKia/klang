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

#include <algorithm>
#include <dlfcn.h>
#include <llvm/IR/DerivedTypes.h>

#include "../src/errors.hpp"
#include "../src/model/expressions.hpp"
#include "../src/model/mangler.hpp"
#include "../src/model/model_builder.hpp"
#include "../src/model/tools/kdi_exporter.hpp"
#include "helpers.hpp"

using namespace k::parse;
using namespace k::parse::ast;

// ============================================================
// Phase 1: Parser tests for enum declarations
// ============================================================

TEST_CASE("Parse enum — simple enum with explicit values", "[parser][enum]") {
    test_logger log;
    k::source src{"enum Color { RED = 0; GREEN = 1; BLUE = 2; }"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);
    CHECK(std::string{decl->name.content} == "Color");
    REQUIRE(decl->entries.size() == 3);
    CHECK(std::string{decl->entries[0]->name.content} == "RED");
    CHECK(std::string{decl->entries[1]->name.content} == "GREEN");
    CHECK(std::string{decl->entries[2]->name.content} == "BLUE");
    CHECK(decl->entries[0]->is_default == false);
    CHECK(decl->entries[1]->is_default == false);
    CHECK(decl->entries[2]->is_default == false);
}

TEST_CASE("Parse enum — auto-increment values", "[parser][enum]") {
    test_logger log;
    k::source src{"enum Dir { NORTH; SOUTH; EAST; WEST; }"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);
    CHECK(std::string{decl->name.content} == "Dir");
    REQUIRE(decl->entries.size() == 4);
    // No explicit values — parser doesn't resolve, just records absence
    CHECK(!decl->entries[0]->literal_value.has_value());
    CHECK(!decl->entries[0]->ref_value.has_value());
}

TEST_CASE("Parse enum — default keyword", "[parser][enum]") {
    test_logger log;
    k::source src{"enum Status { OK = 0; ERR = 1 default; WARN = 2; }"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);
    REQUIRE(decl->entries.size() == 3);
    CHECK(decl->entries[0]->is_default == false);
    CHECK(decl->entries[1]->is_default == true);
    CHECK(decl->entries[2]->is_default == false);
}

TEST_CASE("Parse enum — reference to another entry", "[parser][enum]") {
    test_logger log;
    k::source src{"enum X { A = 1; B = A; }"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);
    REQUIRE(decl->entries.size() == 2);
    CHECK(decl->entries[1]->ref_value.has_value());
    CHECK(std::string{decl->entries[1]->ref_value->content} == "A");
}

TEST_CASE("Parse enum — empty enum", "[parser][enum]") {
    test_logger log;
    k::source src{"enum Empty { }"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);
    CHECK(decl->entries.empty());
}

TEST_CASE("Parse enum — no trailing semicolon required", "[parser][enum]") {
    test_logger log;
    k::source src{"enum Color { RED = 0; GREEN = 1; BLUE = 2; }"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);
    CHECK(std::string{decl->name.content} == "Color");
    REQUIRE(decl->entries.size() == 3);
}

TEST_CASE("Parse enum — optional trailing semicolon", "[parser][enum]") {
    test_logger log;
    k::source src{"enum Color { RED = 0; GREEN = 1; BLUE = 2; };"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);
    CHECK(std::string{decl->name.content} == "Color");
    REQUIRE(decl->entries.size() == 3);
}

TEST_CASE("Parse enum — no trailing semicolon between declarations", "[parser][enum]") {
    test_logger log;
    // Two enums back-to-back without trailing ';' followed by a function.
    k::source src{"enum A { X; } enum B { Y; } f() : int { return 0; }"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();
    REQUIRE(unit);
    REQUIRE(unit->declarations.size() == 3);
    CHECK_FALSE(log.has_warning());
}

namespace {
    bool has_spurious_semicolon_warning(const test_logger& log) {
        for (const auto& d : log.diagnostics) {
            if (d.level == k::log::diagnostic::severity::warning
                && d.code == static_cast<unsigned int>(k::diag::parser_diag::WARN_SPURIOUS_SEMICOLON)) {
                return true;
            }
        }
        return false;
    }
}

TEST_CASE("Parse enum — stray trailing ';' is a warned empty declaration", "[parser][enum][warning]") {
    test_logger log;
    k::source src{"enum Color { RED; GREEN; };"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();
    REQUIRE(unit);
    REQUIRE(unit->declarations.size() == 1);
    CHECK(has_spurious_semicolon_warning(log));
}

TEST_CASE("Parse — stray ';' between declarations is warned, one per ';'", "[parser][warning]") {
    test_logger log;
    k::source src{"struct A { } ;; struct B { } ;"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();
    REQUIRE(unit);
    REQUIRE(unit->declarations.size() == 2);
    unsigned int warnings = 0;
    for (const auto& d : log.diagnostics) {
        if (d.level == k::log::diagnostic::severity::warning
            && d.code == static_cast<unsigned int>(k::diag::parser_diag::WARN_SPURIOUS_SEMICOLON)) {
            ++warnings;
        }
    }
    CHECK(warnings == 3);
}

TEST_CASE("Parse — stray ';' warned inside namespace and aggregate", "[parser][warning]") {
    test_logger log;
    k::source src{"namespace n { struct S { } ; } enum E { A; } ;"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();
    REQUIRE(unit);
    unsigned int warnings = 0;
    for (const auto& d : log.diagnostics) {
        if (d.level == k::log::diagnostic::severity::warning
            && d.code == static_cast<unsigned int>(k::diag::parser_diag::WARN_SPURIOUS_SEMICOLON)) {
            ++warnings;
        }
    }
    CHECK(warnings == 2);
}

TEST_CASE("Parse — required ';' of non-block declarations is not warned", "[parser][warning]") {
    test_logger log;
    // 'using' and a global variable declaration both legitimately end with ';'.
    k::source src{"using foo::bar; x : int = 3; enum E { A; }"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();
    REQUIRE(unit);
    REQUIRE(unit->declarations.size() == 3);
    CHECK_FALSE(has_spurious_semicolon_warning(log));
}

// ============================================================
// Phase 2: JIT tests — basic enum construction and access
// ============================================================

TEST_CASE("Enum — qualified access MonEnum::entry", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_01;
        enum Color {
            RED = 0;
            GREEN = 1;
            BLUE = 2;
        }
        get_red() : int {
            c : Color = Color::RED;
            return c;
        }
        get_green() : int {
            c : Color = Color::GREEN;
            return c;
        }
        get_blue() : int {
            c : Color = Color::BLUE;
            return c;
        }
    )");
    REQUIRE(jit);
    auto get_red = jit->lookup_symbol<int(*)()>("get_red");
    auto get_green = jit->lookup_symbol<int(*)()>("get_green");
    auto get_blue = jit->lookup_symbol<int(*)()>("get_blue");
    REQUIRE(get_red);
    REQUIRE(get_green);
    REQUIRE(get_blue);
    CHECK(get_red() == 0);
    CHECK(get_green() == 1);
    CHECK(get_blue() == 2);
}

TEST_CASE("Enum — constructor with entry name MonEnum(entry)", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_02;
        enum Color {
            RED = 0;
            GREEN = 1;
            BLUE = 2;
        }
        get() : int {
            c : Color(GREEN);
            return c;
        }
    )");
    REQUIRE(jit);
    auto get = jit->lookup_symbol<int(*)()>("get");
    REQUIRE(get);
    CHECK(get() == 1);
}

TEST_CASE("Enum — constructor with numeric value MonEnum(3)", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_03;
        enum Color {
            RED = 0;
            GREEN = 1;
            BLUE = 2;
        }
        get() : int {
            c : Color(2);
            return c;
        }
    )");
    REQUIRE(jit);
    auto get = jit->lookup_symbol<int(*)()>("get");
    REQUIRE(get);
    CHECK(get() == 2);
}

TEST_CASE("Enum — default construction", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_04;
        enum Status {
            OK = 0;
            ERR = 1 default;
            WARN = 2;
        }
        get() : int {
            s : Status;
            return s;
        }
    )");
    REQUIRE(jit);
    auto get = jit->lookup_symbol<int(*)()>("get");
    REQUIRE(get);
    CHECK(get() == 1);  // ERR is the default
}

TEST_CASE("Enum — default construction uses first entry when no explicit default", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_05;
        enum Color {
            RED = 10;
            GREEN = 20;
            BLUE = 30;
        }
        get() : int {
            c : Color;
            return c;
        }
    )");
    REQUIRE(jit);
    auto get = jit->lookup_symbol<int(*)()>("get");
    REQUIRE(get);
    CHECK(get() == 10);  // RED is first, so it's the default
}

TEST_CASE("Enum defaults in namespaced constructor parameters use declaration scope",
          "[gen][enum][default-argument][enum-default-scope][regression]") {
    auto jit = gen_jit(R"K(
        module k;
        enum CAbi { DEFAULT = 99; }
        namespace ffi {
            namespace c {
                enum CAbi { DEFAULT = 0; OTHER = 7; }
                final class CSignature {
                    _abi : CAbi;
                public:
                    CSignature(marker : int, abi : CAbi = CAbi::DEFAULT) : _abi(abi) {}
                    CSignature(marker : long, abi : CAbi = CAbi::DEFAULT) : _abi(abi) {}
                    const getAbi() : CAbi { return _abi; }
                }
                defaultAbi() : int {
                    signature : CSignature(1);
                    return signature.getAbi();
                }
                defaultLongAbi() : int {
                    signature : CSignature(1L);
                    return signature.getAbi();
                }
                explicitAbi() : int {
                    signature : CSignature(1, CAbi::OTHER);
                    return signature.getAbi();
                }
                functionAbi(abi : CAbi = CAbi::DEFAULT) : int { return abi; }
                defaultFunctionAbi() : int { return functionAbi(); }
            }
        }
        getDefault() : int { return ffi::c::defaultAbi(); }
        getLongDefault() : int { return ffi::c::defaultLongAbi(); }
        getExplicit() : int { return ffi::c::explicitAbi(); }
        getFunctionDefault() : int { return ffi::c::defaultFunctionAbi(); }
    )K");
    REQUIRE(jit);
    auto get_default = jit->lookup_symbol<int(*)()>("getDefault");
    auto get_long_default = jit->lookup_symbol<int(*)()>("getLongDefault");
    auto get_explicit = jit->lookup_symbol<int(*)()>("getExplicit");
    auto get_function_default = jit->lookup_symbol<int(*)()>("getFunctionDefault");
    REQUIRE(get_default);
    REQUIRE(get_long_default);
    REQUIRE(get_explicit);
    REQUIRE(get_function_default);
    CHECK(get_default() == 0);
    CHECK(get_long_default() == 0);
    CHECK(get_explicit() == 7);
    CHECK(get_function_default() == 0);
}

TEST_CASE("Instantiated constructor defaults retain independent parameter scopes",
          "[gen][enum][template][default-argument][enum-default-scope][regression]") {
    auto compiler = compile_model(R"K(
        module k;
        template<typename T>
        struct Box {
            value : T;
            Box(marker : int = 3) {}
        }
        instantiate() {
            first : Box<int>;
            second : Box<long>;
        }
    )K");
    REQUIRE(compiler);
    auto root = compiler->get_unit()->get_root_namespace();
    auto definition = root->get_aggregate("Box");
    REQUIRE(definition);
    std::vector<std::shared_ptr<k::model::expression>> defaults;
    for (const auto& [name, aggregate] : root->aggregates()) {
        for (const auto& constructor : aggregate->constructors()) {
            auto parameter = constructor->get_parameter("marker");
            if (!parameter) continue;
            auto expr = parameter->get_default_expr();
            REQUIRE(expr);
            CHECK(expr->parent<k::model::element>() == parameter);
            defaults.push_back(expr);
        }
    }
    REQUIRE(defaults.size() == 3);
    CHECK(defaults[0] != defaults[1]);
    CHECK(defaults[0] != defaults[2]);
    CHECK(defaults[1] != defaults[2]);
}

TEST_CASE("Enum — assignment from numeric value", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_06;
        enum Color {
            RED = 0;
            GREEN = 1;
            BLUE = 2;
        }
        get() : int {
            c : Color = 2;
            return c;
        }
    )");
    REQUIRE(jit);
    auto get = jit->lookup_symbol<int(*)()>("get");
    REQUIRE(get);
    CHECK(get() == 2);
}

// ============================================================
// Phase 3: Auto-increment and alias support
// ============================================================

TEST_CASE("Enum — auto-increment values", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_07;
        enum Dir {
            NORTH;
            SOUTH;
            EAST;
            WEST;
        }
        get_north() : int { return Dir::NORTH; }
        get_south() : int { return Dir::SOUTH; }
        get_east() : int { return Dir::EAST; }
        get_west() : int { return Dir::WEST; }
    )");
    REQUIRE(jit);
    auto get_north = jit->lookup_symbol<int(*)()>("get_north");
    auto get_south = jit->lookup_symbol<int(*)()>("get_south");
    auto get_east = jit->lookup_symbol<int(*)()>("get_east");
    auto get_west = jit->lookup_symbol<int(*)()>("get_west");
    REQUIRE(get_north);
    REQUIRE(get_south);
    REQUIRE(get_east);
    REQUIRE(get_west);
    CHECK(get_north() == 0);
    CHECK(get_south() == 1);
    CHECK(get_east() == 2);
    CHECK(get_west() == 3);
}

TEST_CASE("Enum — auto-increment after explicit value", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_08;
        enum E {
            A = 5;
            B;
            C;
            D = 10;
            E_;
        }
        get_a() : int { return E::A; }
        get_b() : int { return E::B; }
        get_c() : int { return E::C; }
        get_d() : int { return E::D; }
        get_e() : int { return E::E_; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_a")() == 5);
    CHECK(jit->lookup_symbol<int(*)()>("get_b")() == 6);
    CHECK(jit->lookup_symbol<int(*)()>("get_c")() == 7);
    CHECK(jit->lookup_symbol<int(*)()>("get_d")() == 10);
    CHECK(jit->lookup_symbol<int(*)()>("get_e")() == 11);
}

TEST_CASE("Enum — alias entries (same value)", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_09;
        enum E {
            A = 1;
            B = A;
        }
        get_a() : int { return E::A; }
        get_b() : int { return E::B; }
        check_equal() : int {
            a : E = E::A;
            b : E = E::B;
            if (a == b) { return 1; }
            return 0;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_a")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_b")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("check_equal")() == 1);
}

// ============================================================
// Phase 4: Comparison operators
// ============================================================

TEST_CASE("Enum — equality operator", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_10;
        enum Color {
            RED = 0;
            GREEN = 1;
            BLUE = 2;
        }
        test_eq() : int {
            a : Color = Color::RED;
            b : Color = Color::RED;
            if (a == b) { return 1; }
            return 0;
        }
        test_neq() : int {
            a : Color = Color::RED;
            b : Color = Color::GREEN;
            if (a != b) { return 1; }
            return 0;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_eq")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("test_neq")() == 1);
}

TEST_CASE("Enum — relational operators", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_11;
        enum Priority {
            LOW = 1;
            MEDIUM = 5;
            HIGH = 10;
        }
        test_less() : int {
            a : Priority = Priority::LOW;
            b : Priority = Priority::HIGH;
            if (a < b) { return 1; }
            return 0;
        }
        test_greater() : int {
            a : Priority = Priority::HIGH;
            b : Priority = Priority::LOW;
            if (a > b) { return 1; }
            return 0;
        }
        test_leq() : int {
            a : Priority = Priority::MEDIUM;
            b : Priority = Priority::MEDIUM;
            if (a <= b) { return 1; }
            return 0;
        }
        test_geq() : int {
            a : Priority = Priority::HIGH;
            b : Priority = Priority::MEDIUM;
            if (a >= b) { return 1; }
            return 0;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_less")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("test_greater")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("test_leq")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("test_geq")() == 1);
}

// ============================================================
// Phase 5: Enum ↔ int implicit conversions
// ============================================================

TEST_CASE("Enum — implicit conversion to int", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_12;
        enum Color {
            RED = 0;
            GREEN = 1;
            BLUE = 2;
        }
        to_int() : int {
            c : Color = Color::BLUE;
            result : int = c;
            return result;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("to_int")() == 2);
}

TEST_CASE("Enum — pass enum to function expecting int", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_13;
        enum Color {
            RED = 0;
            GREEN = 1;
            BLUE = 2;
        }
        identity(x : int) : int { return x; }
        get() : int {
            c : Color = Color::GREEN;
            return identity(c);
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get")() == 1);
}

TEST_CASE("Qualified local enum arguments share constructor and function parameter identity across files",
          "[gen][enum][multi-source][enum-qualified-argument][regression]") {
    const std::string producer = R"K(
        module k;
        namespace ffi {
            enum SymbolLookupErrorCode { NOT_FOUND = 2; OUT_OF_MEMORY = 4; }
            final class SymbolLookupError {
                _code : SymbolLookupErrorCode;
            public:
                SymbolLookupError(code : SymbolLookupErrorCode) : _code(code) {}
                const code() : SymbolLookupErrorCode { return _code; }
            }
            accept(code : SymbolLookupErrorCode) : int { return code; }
        }
    )K";
    const std::string consumer = R"K(
        module k;
        makeError() : int {
            error : ffi::SymbolLookupError(ffi::SymbolLookupErrorCode::OUT_OF_MEMORY);
            return error.code();
        }
        makeRootedError() : int {
            error : ffi::SymbolLookupError(::k::ffi::SymbolLookupErrorCode::OUT_OF_MEMORY);
            return error.code();
        }
        passError() : int { return ffi::accept(::ffi::SymbolLookupErrorCode::NOT_FOUND); }
        namespace client {
            passLexicalError() : int { return ffi::accept(ffi::SymbolLookupErrorCode::OUT_OF_MEMORY); }
        }
        passNestedError() : int { return client::passLexicalError(); }
    )K";
    for (const bool consumer_first : {false, true}) {
        INFO("consumer first: " << consumer_first);
        std::vector<std::pair<std::string, std::string>> sources;
        if (consumer_first) {
            sources = {{"consumer.k", consumer}, {"producer.k", producer}};
        } else {
            sources = {{"producer.k", producer}, {"consumer.k", consumer}};
        }
        auto jit = gen_jit_multi(std::move(sources));
        REQUIRE(jit);
        auto make_error = jit->lookup_symbol<int(*)()>("makeError");
        auto make_rooted_error = jit->lookup_symbol<int(*)()>("makeRootedError");
        auto pass_error = jit->lookup_symbol<int(*)()>("passError");
        auto pass_nested_error = jit->lookup_symbol<int(*)()>("passNestedError");
        REQUIRE(make_error);
        REQUIRE(make_rooted_error);
        REQUIRE(pass_error);
        REQUIRE(pass_nested_error);
        CHECK(make_error() == 4);
        CHECK(make_rooted_error() == 4);
        CHECK(pass_error() == 2);
        CHECK(pass_nested_error() == 4);
    }
}

TEST_CASE("Qualified local enum arguments keep unrelated homonyms incompatible",
          "[gen][enum][enum-qualified-argument][error][regression]") {
    REQUIRE_THROWS_AS(gen_jit_multi_throws({
        {"producer.k", R"K(
            module k;
            namespace ffi {
                enum Code { OUT_OF_MEMORY = 4; }
                struct Error {
                    Error(code : Code) {}
                }
            }
            namespace other {
                enum Code { OUT_OF_MEMORY = 4; }
            }
        )K"},
        {"consumer.k", R"K(
            module k;
            rejectUnrelated() {
                error : ffi::Error(other::Code::OUT_OF_MEMORY);
            }
        )K"}
    }), k::log::compiler_error);
}

TEST_CASE("Local enum fields and signatures retain lexical identity before layout",
          "[gen][enum][enum-default-scope][enum-qualified-argument][regression]") {
    auto compiler = compile_model(R"K(
        module k;
        enum Code { ROOT = 1; }
        probe() : int {
            error : ffi::Error(ffi::Code::VALUE);
            return error.code();
        }
        qualified() : ::k::ffi::Code { return ffi::Code::VALUE; }
        namespace ffi {
            enum Code { VALUE = 65536; }
            struct Error {
                value : Code;
                Error(code : Code = Code::VALUE) : value(code) {}
                code() : Code { return value; }
            }
            accept(code : const Code&) : int { return 0; }
        }
    )K");
    REQUIRE(compiler);
    auto root = compiler->get_unit()->get_root_namespace();
    auto ffi = root->get_child_namespace("ffi");
    REQUIRE(ffi);
    auto en = ffi->get_enum("Code");
    auto root_en = root->get_enum("Code");
    auto error = ffi->get_aggregate("Error");
    REQUIRE(en);
    REQUIRE(root_en);
    REQUIRE(error);
    auto enum_type = en->get_enum_type();
    REQUIRE(enum_type);
    CHECK_FALSE(k::model::type::are_equal(enum_type, root_en->get_enum_type()));

    auto field = error->get_variable("value");
    auto code = error->get_function("code");
    auto qualified = root->get_function("qualified");
    auto accept = ffi->get_function("accept");
    REQUIRE(field);
    REQUIRE(code);
    REQUIRE(qualified);
    REQUIRE(accept);
    REQUIRE(error->constructors().size() == 1);
    auto ctor_param = error->constructors().front()->get_parameter(0);
    REQUIRE(ctor_param);
    REQUIRE(ctor_param->get_default_expr());
    CHECK(field->get_type() == enum_type);
    CHECK(ctor_param->get_type() == enum_type);
    CHECK(ctor_param->get_default_expr()->get_type() == enum_type);
    CHECK(code->get_return_type() == enum_type);
    CHECK(qualified->get_return_type() == enum_type);
    CHECK(k::model::type::are_equal(
        accept->get_parameter(0)->get_type(), enum_type->get_const()->get_reference()));

    REQUIRE(error->get_struct_type());
    auto field_layout = error->get_struct_type()->get_member("value");
    REQUIRE(field_layout);
    auto llvm_type = llvm::dyn_cast<llvm::StructType>(error->get_struct_type()->get_llvm_type());
    REQUIRE(llvm_type);
    CHECK(llvm_type->getElementType(field_layout->index)->isIntegerTy(32));
}

TEST_CASE("Enum — return enum from function returning int", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_14;
        enum Color {
            RED = 0;
            GREEN = 1;
            BLUE = 2;
        }
        get_color() : Color {
            return Color::BLUE;
        }
        get() : int {
            c : Color = get_color();
            return c;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get")() == 2);
}

TEST_CASE("Enum return casts retain the nominal type in module k",
          "[gen][enum][return-cast][type-provenance][regression]") {
    auto compiler = compile_model(R"K(
        module k;
        enum Visibility {
            PUBLIC = 0;
            PROTECTED = 1;
            PRIVATE = 2;
        }
        final const class Function {
            flags: unsigned int;
            const getVisibility(): Visibility {
                return (Visibility) (flags & 3u);
            }
            static decodeVisibility(flags: unsigned int): Visibility {
                return (Visibility) (flags & 3u);
            }
            static globalVisibility(flags: unsigned int): ::k::Visibility {
                return (::k::Visibility) (flags & 3u);
            }
        }
    )K");
    REQUIRE(compiler);
    CHECK(compiler->get_unit()->get_imports().empty());
    auto root = compiler->get_unit()->get_root_namespace();
    CHECK(root->get_fq_name() == "::k");
    auto visibility = root->get_enum("Visibility");
    auto descriptor = root->get_aggregate("Function");
    REQUIRE(visibility);
    REQUIRE(descriptor);
    for (const auto* name : {"getVisibility", "decodeVisibility", "globalVisibility"}) {
        auto function = descriptor->get_function(name);
        REQUIRE(function);
        CHECK(function->get_return_type() == visibility->get_enum_type());
        auto body = function->get_existing_block();
        REQUIRE(body);
        REQUIRE(body->get_statements().size() == 1);
        auto statement = std::dynamic_pointer_cast<k::model::return_statement>(
            body->get_statements().front());
        REQUIRE(statement);
        REQUIRE(statement->get_expression());
        CHECK(statement->get_expression()->get_type() == visibility->get_enum_type());
    }
}

TEST_CASE("Enum return casts resolve lexical homonyms instead of a global Visibility",
          "[gen][enum][return-cast][type-provenance][shadow][regression]") {
    auto compiler = compile_model(R"K(
        module k;
        enum Visibility: long { GLOBAL = 17; }
        namespace reflection {
            namespace nested {
                enum Visibility: unsigned int { PUBLIC = 0; PROTECTED = 1; PRIVATE = 2; }
                final const class Function {
                    flags: unsigned int;
                    const getVisibility(): Visibility {
                        return (Visibility) (flags & 3u);
                    }
                    static decodeVisibility(flags: unsigned int): Visibility {
                        return (Visibility) (flags & 3u);
                    }
                    static globalVisibility(flags: unsigned int): ::k::Visibility {
                        return (::k::Visibility) (flags & 3u);
                    }
                }
            }
        }
        namespace other {
            namespace nested {
                enum Visibility: unsigned short { PUBLIC = 0; PROTECTED = 1; PRIVATE = 2; }
                final const class Function {
                    flags: unsigned int;
                    const getVisibility(): Visibility {
                        return (Visibility) (flags & 3u);
                    }
                    static decodeVisibility(flags: unsigned int): Visibility {
                        return (Visibility) (flags & 3u);
                    }
                    static globalVisibility(flags: unsigned int): ::k::Visibility {
                        return (::k::Visibility) (flags & 3u);
                    }
                }
            }
        }
    )K");
    REQUIRE(compiler);
    auto root = compiler->get_unit()->get_root_namespace();
    auto global = root->get_enum("Visibility");
    REQUIRE(global);
    CHECK(global->get_mangled_name() == k::model::mangler::mangle_fq_name(global->get_name(), true));
    std::shared_ptr<k::model::enum_type> previous;
    for (const auto* name : {"reflection", "other"}) {
        auto scope = root->get_child_namespace(name)->get_child_namespace("nested");
        auto visibility = scope->get_enum("Visibility");
        auto descriptor = scope->get_aggregate("Function");
        REQUIRE(visibility);
        REQUIRE(descriptor);
        CHECK(visibility->get_enum_type() != global->get_enum_type());
        CHECK(visibility->get_enum_type() != previous);
        CHECK(visibility->get_mangled_name()
              == k::model::mangler::mangle_fq_name(visibility->get_name(), true));
        CHECK(visibility->get_mangled_name() != global->get_mangled_name());
        if (previous) {
            CHECK(visibility->get_mangled_name() != previous->get_enumeration()->get_mangled_name());
        }
        for (const auto* method : {"getVisibility", "decodeVisibility"}) {
            auto function = descriptor->get_function(method);
            REQUIRE(function);
            CHECK(function->get_return_type() == visibility->get_enum_type());
            auto body = function->get_existing_block();
            REQUIRE(body);
            REQUIRE(body->get_statements().size() == 1);
            auto statement = std::dynamic_pointer_cast<k::model::return_statement>(
                body->get_statements().front());
            REQUIRE(statement);
            REQUIRE(statement->get_expression());
            CHECK(statement->get_expression()->get_type() == visibility->get_enum_type());
        }
        auto global_function = descriptor->get_function("globalVisibility");
        REQUIRE(global_function);
        CHECK(global_function->get_return_type() == global->get_enum_type());
        auto global_body = global_function->get_existing_block();
        REQUIRE(global_body);
        REQUIRE(global_body->get_statements().size() == 1);
        auto global_return = std::dynamic_pointer_cast<k::model::return_statement>(
            global_body->get_statements().front());
        REQUIRE(global_return);
        REQUIRE(global_return->get_expression());
        CHECK(global_return->get_expression()->get_type() == global->get_enum_type());
        previous = visibility->get_enum_type();
    }
}

TEST_CASE("Enum return mismatch diagnostics include qualified nominal types",
          "[gen][enum][return-cast][diagnostics][regression]") {
    auto compiler = k::compiler::create();
    try {
        compiler->parse_source("enum-return-mismatch.k", R"K(
            module k;
            enum Visibility { PUBLIC = 0; }
            struct Wrong {}
            wrongVisibility(): Visibility {
                value: Wrong;
                return value;
            }
        )K", true, false);
        FAIL("Expected a return type mismatch diagnostic");
    } catch (const k::log::compiler_error& error) {
        const auto& diagnostic = error.get_diagnostic();
        const auto message = k::log::format_diagnostic_message(diagnostic);
        CHECK(diagnostic.code ==
              static_cast<unsigned int>(k::diag::statement_diag::ERR_RETURN_TYPE_MISMATCH));
        CHECK(message.find("::k::Wrong") != std::string::npos);
        CHECK(message.find("::k::Visibility") != std::string::npos);
        CHECK(message.find("::k::wrongVisibility") != std::string::npos);
    }
}

// ============================================================
// Phase 6: Mixed usage and edge cases
// ============================================================

TEST_CASE("Enum — use in if-else chain", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_15;
        enum Color {
            RED = 0;
            GREEN = 1;
            BLUE = 2;
        }
        describe(c : Color) : int {
            if (c == Color::RED) { return 10; }
            if (c == Color::GREEN) { return 20; }
            if (c == Color::BLUE) { return 30; }
            return -1;
        }
        get_red() : int { return describe(Color::RED); }
        get_green() : int { return describe(Color::GREEN); }
        get_blue() : int { return describe(Color::BLUE); }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_red")() == 10);
    CHECK(jit->lookup_symbol<int(*)()>("get_green")() == 20);
    CHECK(jit->lookup_symbol<int(*)()>("get_blue")() == 30);
}

TEST_CASE("Enum — constructor form with qualified entry", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_16;
        enum Color {
            RED = 0;
            GREEN = 1;
            BLUE = 2;
        }
        get() : int {
            c : Color = Color::GREEN;
            return c;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get")() == 1);
}

TEST_CASE("Enum — multiple enums in same module", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_17;
        enum Color {
            RED = 0;
            GREEN = 1;
        }
        enum Shape {
            CIRCLE = 10;
            SQUARE = 20;
        }
        get_color() : int {
            c : Color = Color::GREEN;
            return c;
        }
        get_shape() : int {
            s : Shape = Shape::SQUARE;
            return s;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_color")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_shape")() == 20);
}

TEST_CASE("Enum — entry with default and explicit value", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_18;
        enum E {
            A = 10;
            B = 20 default;
            C = 30;
        }
        get_default() : int {
            e : E;
            return e;
        }
        get_a() : int { return E::A; }
        get_b() : int { return E::B; }
        get_c() : int { return E::C; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_default")() == 20);
    CHECK(jit->lookup_symbol<int(*)()>("get_a")() == 10);
    CHECK(jit->lookup_symbol<int(*)()>("get_b")() == 20);
    CHECK(jit->lookup_symbol<int(*)()>("get_c")() == 30);
}

TEST_CASE("Enum — auto-increment produces duplicate values (allowed)", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_19;
        enum E {
            A = 1;
            B;
            C = 1;
            D;
        }
        get_a() : int { return E::A; }
        get_b() : int { return E::B; }
        get_c() : int { return E::C; }
        get_d() : int { return E::D; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_a")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_b")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("get_c")() == 1);  // Same as A
    CHECK(jit->lookup_symbol<int(*)()>("get_d")() == 2);  // Same as B
}

TEST_CASE("Enum — comparison between enum and integer literal", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_20;
        enum Color {
            RED = 0;
            GREEN = 1;
            BLUE = 2;
        }
        check() : int {
            c : Color = Color::GREEN;
            if (c == 1) { return 1; }
            return 0;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("check")() == 1);
}

// ============================================================
// Phase 3: Enum derivation — Parser tests
// ============================================================

TEST_CASE("Parse enum — derivation clause", "[parser][enum]") {
    test_logger log;
    k::source src{"enum Derived : Base { X = 10; }"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);
    CHECK(std::string{decl->name.content} == "Derived");
    REQUIRE(decl->base_name.has_value());
    CHECK(*decl->base_name == "Base");
    REQUIRE(decl->entries.size() == 1);
}

TEST_CASE("Parse enum — derivation with qualified base name", "[parser][enum]") {
    test_logger log;
    k::source src{"enum D : ns::Base { X; }"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);
    REQUIRE(decl->base_name.has_value());
    CHECK(*decl->base_name == "ns::Base");
}

TEST_CASE("Parse enum — no derivation clause", "[parser][enum]") {
    test_logger log;
    k::source src{"enum E { A; B; }"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);
    CHECK_FALSE(decl->base_name.has_value());
}

// ============================================================
// Phase 4: Enum derivation — JIT tests
// ============================================================

TEST_CASE("Enum derivation — inherited entries accessible", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_21;
        enum Base { A = 1; B = 2; }
        enum Derived : Base { C = 3; }
        get_a() : int { return Derived::A; }
        get_b() : int { return Derived::B; }
        get_c() : int { return Derived::C; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_a")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_b")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("get_c")() == 3);
}

TEST_CASE("Enum derivation — auto-increment continues from base", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_22;
        enum Base { A = 5; B = 6; }
        enum Derived : Base { C; D; }
        get_c() : int { return Derived::C; }
        get_d() : int { return Derived::D; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_c")() == 7);
    CHECK(jit->lookup_symbol<int(*)()>("get_d")() == 8);
}

TEST_CASE("Enum derivation — new entry references base entry", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_23;
        enum Base { A = 10; B = 20; }
        enum Derived : Base { C = A; D = B; }
        get_c() : int { return Derived::C; }
        get_d() : int { return Derived::D; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_c")() == 10);
    CHECK(jit->lookup_symbol<int(*)()>("get_d")() == 20);
}

TEST_CASE("Enum derivation — inherits default from base", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_24;
        enum Base { A = 1; B = 2 default; }
        enum Derived : Base { C = 3; }
        get_default() : int {
            d : Derived;
            return d;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_default")() == 2);
}

TEST_CASE("Enum derivation — override default in derived", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_25;
        enum Base { A = 1; B = 2 default; }
        enum Derived : Base { C = 3 default; }
        get_default() : int {
            d : Derived;
            return d;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_default")() == 3);
}

TEST_CASE("Enum derivation — default is first entry when no explicit default", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_26;
        enum Base { A = 1; B = 2; }
        enum Derived : Base { C = 3; }
        get_default() : int {
            d : Derived;
            return d;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_default")() == 1);
}

TEST_CASE("Enum derivation — constructor with inherited entry name", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_27;
        enum Base { A = 10; B = 20; }
        enum Derived : Base { C = 30; }
        get_val() : int {
            d : Derived(A);
            return d;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_val")() == 10);
}

TEST_CASE("Enum derivation — constructor with numeric value", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_28;
        enum Base { A = 1; }
        enum Derived : Base { B = 2; }
        get_val() : int {
            d : Derived(1);
            return d;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_val")() == 1);
}

TEST_CASE("Enum derivation — multi-level inheritance", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_29;
        enum A { X = 1; }
        enum B : A { Y = 2; }
        enum C : B { Z = 3; }
        get_x() : int { return C::X; }
        get_y() : int { return C::Y; }
        get_z() : int { return C::Z; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_x")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_y")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("get_z")() == 3);
}

TEST_CASE("Enum derivation — multi-level auto-increment", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_30;
        enum A { X = 1; }
        enum B : A { Y; }
        enum C : B { Z; }
        get_y() : int { return C::Y; }
        get_z() : int { return C::Z; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_y")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("get_z")() == 3);
}

TEST_CASE("Enum derivation — duplicate values with base (alias)", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_31;
        enum Base { A = 1; }
        enum Derived : Base { B = 1; }
        get_a() : int { return Derived::A; }
        get_b() : int { return Derived::B; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_a")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_b")() == 1);
}

TEST_CASE("Enum derivation — Derived to int conversion", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_32;
        enum Base { A = 1; B = 2; }
        enum Derived : Base { C = 3; }
        get_val() : int {
            d : Derived = Derived::C;
            return d;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_val")() == 3);
}

TEST_CASE("Enum derivation — comparison between inherited and new entries", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_33;
        enum Base { A = 1; B = 2; }
        enum Derived : Base { C = 3; }
        check_eq() : int {
            d : Derived = Derived::A;
            if (d == Derived::A) { return 1; }
            return 0;
        }
        check_lt() : int {
            d : Derived = Derived::A;
            if (d < Derived::C) { return 1; }
            return 0;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("check_eq")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("check_lt")() == 1);
}

TEST_CASE("Enum derivation — forward declaration order (base after derived)", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_34;
        enum Derived : Base { C = 3; }
        enum Base { A = 1; B = 2; }
        get_a() : int { return Derived::A; }
        get_c() : int { return Derived::C; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_a")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_c")() == 3);
}

TEST_CASE("Enum derivation — multiple derived enums from same base", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_35;
        enum Base { A = 1; }
        enum D1 : Base { B = 2; }
        enum D2 : Base { C = 3; }
        get_d1b() : int { return D1::B; }
        get_d2c() : int { return D2::C; }
        get_d1a() : int { return D1::A; }
        get_d2a() : int { return D2::A; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_d1b")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("get_d2c")() == 3);
    CHECK(jit->lookup_symbol<int(*)()>("get_d1a")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_d2a")() == 1);
}

TEST_CASE("Enum derivation — cycle detection", "[gen][enum]") {
    // This should fail with a circular derivation error
    REQUIRE_THROWS(gen_jit_throws(R"(
        module gen_enum_36;
        enum A : B { X = 1; }
        enum B : A { Y = 2; }
    )"));
}

TEST_CASE("Enum derivation — base not found error", "[gen][enum]") {
    REQUIRE_THROWS(gen_jit_throws(R"(
        module gen_enum_37;
        enum D : NonExistent { X = 1; }
    )"));
}

TEST_CASE("Enum derivation — Derived to Base implicit conversion", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_38;
        enum Base { A = 1; B = 2; }
        enum Derived : Base { C = 3; }
        accept_base(b : Base) : int { return b; }
        test_upcast() : int {
            d : Derived = Derived::C;
            return accept_base(d);
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_upcast")() == 3);
}

TEST_CASE("Enum derivation — empty derived enum", "[gen][enum]") {
    auto jit = gen_jit(R"(
        module gen_enum_39;
        enum Base { A = 1; B = 2 default; }
        enum Derived : Base { }
        get_a() : int { return Derived::A; }
        get_default() : int {
            d : Derived;
            return d;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_a")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_default")() == 2);
}

// ============================================================
// Phase 7: Typed enum tests
// ============================================================

TEST_CASE("Typed enum — parser supports object-backed entry forms", "[parser][enum][typed]") {

    test_logger log;
    k::source src{R"(
        enum MyEnum : MyStruct {
            FIRST_VALUE(1, 2);
            SECOND_VALUE() default;
            THIRD_VALUE{.a = 42};
            ANOTHER_SECOND_VALUE = SECOND_VALUE;
        }
    )"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);

    CHECK(std::string{decl->name.content} == "MyEnum");
    REQUIRE(decl->explicit_underlying_type != nullptr);
    REQUIRE(decl->base_name.has_value());
    CHECK(*decl->base_name == "MyStruct");

    REQUIRE(decl->entries.size() == 4);
    CHECK(std::string{decl->entries[0]->name.content} == "FIRST_VALUE");
    CHECK(std::string{decl->entries[1]->name.content} == "SECOND_VALUE");
    CHECK(std::string{decl->entries[2]->name.content} == "THIRD_VALUE");
    CHECK(std::string{decl->entries[3]->name.content} == "ANOTHER_SECOND_VALUE");

    CHECK(decl->entries[0]->has_paren_initializer());
    CHECK(decl->entries[0]->ctor_args.size() == 2);
    CHECK_FALSE(decl->entries[0]->is_default);

    CHECK(decl->entries[1]->has_paren_initializer());
    CHECK(decl->entries[1]->ctor_args.empty());
    CHECK(decl->entries[1]->is_default);

    CHECK(decl->entries[2]->has_brace_initializer());
    CHECK_FALSE(decl->entries[2]->is_default);

    CHECK(decl->entries[3]->has_ref_initializer());
    REQUIRE(decl->entries[3]->ref_value.has_value());
    CHECK(std::string{decl->entries[3]->ref_value->content} == "SECOND_VALUE");
}

TEST_CASE("Typed enum — parser parses class-backed implicit entries", "[parser][enum][typed]") {
    test_logger log;
    k::source src{R"(
        enum E : MyClass {
            A;
            B;
            C;
        }
    )"};
    k::parse::parser parser(log, src);
    auto decl = parser.parse_enum_decl();
    REQUIRE(decl);

    CHECK(std::string{decl->name.content} == "E");
    REQUIRE(decl->explicit_underlying_type != nullptr);
    REQUIRE(decl->base_name.has_value());
    CHECK(*decl->base_name == "MyClass");

    REQUIRE(decl->entries.size() == 3);
    CHECK(std::string{decl->entries[0]->name.content} == "A");
    CHECK(std::string{decl->entries[1]->name.content} == "B");
    CHECK(std::string{decl->entries[2]->name.content} == "C");
    CHECK_FALSE(decl->entries[0]->has_explicit_initializer());
    CHECK_FALSE(decl->entries[1]->has_explicit_initializer());
    CHECK_FALSE(decl->entries[2]->has_explicit_initializer());
}

TEST_CASE("Typed enum — model preserves empty constructor initializer",
          "[gen][enum][typed][initializer][regression]") {
    auto compiler = compile_model(R"(
        module k;
        struct Marker { value : int; }
        enum Base : Marker { FIRST; EMPTY(); NEXT; }
        enum Derived : Base { LAST(); }
    )");
    REQUIRE(compiler);
    auto base = find_enum(compiler, "Base");
    auto derived = find_enum(compiler, "Derived");
    REQUIRE(base);
    REQUIRE(derived);
    REQUIRE(base->entries().size() == 3);
    REQUIRE(derived->entries().size() == 4);
    CHECK_FALSE(base->entries()[0].has_paren_init);
    CHECK(base->entries()[1].has_paren_init);
    CHECK(base->entries()[1].ctor_args.empty());
    CHECK_FALSE(base->entries()[1].is_implicit_increment);
    CHECK(base->entries()[2].is_implicit_increment);
    CHECK(derived->entries()[1].has_paren_init);
    CHECK(derived->entries()[3].has_paren_init);
    REQUIRE(base->entries()[1].ast_entry);
    CHECK(std::string{base->entries()[1].ast_entry->name.content} == "EMPTY");
}

TEST_CASE("Typed enum — empty initializer does not increment the preceding value",
          "[gen][enum][typed][initializer][regression]") {
    auto jit = gen_jit(R"(
        module enum_empty_initializer;
        struct Marker { value : int; }
        enum E : Marker { FIRST{.value = 7}; EMPTY(); NEXT; }
        read_empty() : int { value : const Marker& = E::EMPTY; return value.value; }
        read_next() : int { value : const Marker& = E::NEXT; return value.value; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("read_empty")() == 0);
    CHECK(jit->lookup_symbol<int(*)()>("read_next")() == 1);
}

TEST_CASE("Typed enum — object entry rejects integer value initializer",
          "[gen][enum][typed][initializer][regression]") {
    try {
        gen_jit_throws(R"(
            module enum_object_integer_initializer;
            struct Marker { value : int; }
            enum E : Marker { INVALID = 7; }
        )");
        FAIL("Expected an object-backed initializer error");
    } catch (const k::log::compiler_error& error) {
        CHECK(error.get_diagnostic().code
              == static_cast<unsigned int>(k::diag::structure_diag::ERR_ENUM_OBJECT_VALUE_INITIALIZER));
    }
}

TEST_CASE("Typed enum — explicit integer underlying keeps classic behavior", "[gen][enum][typed][expected]") {
    auto jit = gen_jit(R"(
        module gen_enum_40;
        enum Small : unsigned byte {
            A = 1;
            B = 2;
        }
        test() : int {
            v : Small = Small::B;
            return v;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test")() == 2);
}

TEST_CASE("Typed enum — derived enum inherits explicit integer underlying", "[gen][enum][typed][expected]") {
    auto jit = gen_jit(R"(
        module gen_enum_41;
        enum Small : unsigned byte {
            A = 250;
            B;
        }
        enum SmallMore : Small {
            C;
        }
        get_a() : int { return SmallMore::A; }
        get_b() : int { return SmallMore::B; }
        get_c() : int { return SmallMore::C; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_a")() == 250);
    CHECK(jit->lookup_symbol<int(*)()>("get_b")() == 251);
    CHECK(jit->lookup_symbol<int(*)()>("get_c")() == 252);
}

TEST_CASE("Typed enum — object-backed zero-init entry", "[gen][enum][typed][expected]") {
    auto jit = gen_jit(R"(
        module gen_enum_42;
        struct Vec2 {
            x : int;
            y : int;
        }
        enum Dir : Vec2 {
            UP;
        }
        test() : int {
            p: const Vec2& = Dir::UP;
            return p.x + p.y;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test")() == 0);
}

TEST_CASE("Typed enum — forward alias does not increment the first backing slot",
          "[gen][enum][typed][initializer][regression]") {
    auto jit = gen_jit(R"(
        module enum_first_alias;
        struct Value { number : int; }
        enum Base : Value { ALIAS = FIRST; FIRST; SECOND; }
        enum Derived : Base { THIRD; }
        test() : int {
            a : const Value& = Derived::ALIAS;
            b : const Value& = Derived::SECOND;
            c : const Value& = Derived::THIRD;
            return a.number + b.number * 10 + c.number + Derived::THIRD;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test")() == 14);
}

TEST_CASE("Typed enum — class-backed implicit auto-increment values", "[gen][enum][typed][expected]") {
    auto jit = gen_jit(R"(
        module gen_enum_43;
        class Marker {
            public id : int;
        }
        enum Kind : Marker {
            FIRST;
            SECOND;
            THIRD;
            RESET();
            AFTER_RESET;
        }
        get_first() : int { return Kind::FIRST; }
        get_second() : int { return Kind::SECOND; }
        get_third() : int { return Kind::THIRD; }
        get_second_id() : int {
            marker : const Marker& = Kind::SECOND;
            return marker.id;
        }
        get_third_id() : int {
            marker : const Marker& = Kind::THIRD;
            return marker.id;
        }
        get_second_hash() : int {
            marker : const Marker& = Kind::SECOND;
            return marker.hash();
        }
        get_reset_id() : int {
            marker : const Marker& = Kind::RESET;
            return marker.id;
        }
        get_after_reset_id() : int {
            marker : const Marker& = Kind::AFTER_RESET;
            return marker.id;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_first")() == 0);
    CHECK(jit->lookup_symbol<int(*)()>("get_second")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_third")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("get_second_id")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_third_id")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("get_second_hash")() == 0);
    CHECK(jit->lookup_symbol<int(*)()>("get_reset_id")() == 0);
    CHECK(jit->lookup_symbol<int(*)()>("get_after_reset_id")() == 1);
}

TEST_CASE("Typed enum — class-backed implicit ++ from previous value", "[gen][enum][typed][expected]") {
    auto jit = gen_jit(R"(
        module gen_enum_44;
        class Counter {
            public value : int;
            public Counter() : value(0) {}
            public Counter(v : int) : value(v) {}
        }
        enum Numbers : Counter {
            TEN{.value = 10};
            ELEVEN;
            TWELVE;
        }
        get_eleven_value() : int {
            c : const Counter& = Numbers::ELEVEN;
            return c.value;
        }
        get_twelve_value() : int {
            c : const Counter& = Numbers::TWELVE;
            return c.value;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_eleven_value")() == 11);
    CHECK(jit->lookup_symbol<int(*)()>("get_twelve_value")() == 12);
}

TEST_CASE("Typed enum — implicit entries do not call trivial backing constructors",
          "[gen][enum][typed][initializer][regression]") {
    auto jit = gen_jit(R"(
        module enum_implicit_constructor;
        struct Value {
            number : int;
            Value() : number(5) {}
            Value(n : int) : number(n) {}
        }
        enum E : Value { FIRST; SECOND; }
        first() : int { value : const Value& = E::FIRST; return value.number; }
        second() : int { value : const Value& = E::SECOND; return value.number; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("first")() == 0);
    CHECK(jit->lookup_symbol<int(*)()>("second")() == 1);
}

TEST_CASE("Typed enum — implicit entries preserve trivial struct bases",
          "[gen][enum][typed][initializer][regression]") {
    auto jit = gen_jit(R"(
        module enum_trivial_base;
        struct Base { x : int; }
        struct Value : Base { y : int; }
        enum E : Value { FIRST{.y = 7}; SECOND; }
        second() : int { value : const Value& = E::SECOND; return value.y; }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("second")() == 8);
}

TEST_CASE("Typed enum — enum entry to const underlying reference", "[gen][enum][typed][expected]") {
    auto jit = gen_jit(R"(
        module gen_enum_45;
        struct Vec2 {
            x: int;
            y: int;
        }
        enum Dir : Vec2 {
            UP{.x = 0, .y = 1};
            RIGHT{.x = 1, .y = 0};
        }
        sum_right() : int {
            p: const Vec2& = Dir::RIGHT;
            return p.x + p.y;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("sum_right")() == 1);
}

TEST_CASE("Typed enum — backing references accept enum values and references",
          "[gen][enum][typed][conversion][regression]") {
    auto jit = gen_jit(R"(
        module enum_backing_argument;
        struct Value { number : int; }
        alias ValueAlias : Value;
        enum E : Value {
            FIRST{.number = 17};
            SECOND{.number = 42};
        }
        enum Integer { ZERO; ONE; }
        calls : int = 0;
        read(value : const Value&) : int { return value.number; }
        read_alias(value : const ValueAlias&) : int { return value.number; }
        read_enum(value : E&) : int { return value; }
        read_integer(value : int) : int { return value; }
        choose(value : E) : int { return 100; }
        choose(value : const Value&) : int { return 200; }
        make() : E { ++calls; return E::SECOND; }
        from_ref(value : E&) : int { return read(value); }
        from_const_ref(value : const E&) : int { return read(value); }
        struct Holder {
            value : E = E::SECOND;
            const read_value() : int { return read(value); }
        }
        test() : int {
            value : E = E::FIRST;
            ref : E& = value;
            cref : const E& = value;
            integer : Integer = Integer::ONE;
            backing : const Value& = cref;
            holder : Holder();
            result : int = read(E::FIRST) + read(make()) + read(value) + read(ref)
                + read(cref) + from_ref(value) + from_const_ref(value)
                + backing.number + holder.read_value() + choose(value)
                + read_enum(value) + read_integer(integer) + read_alias(ref);
            if (calls != 1) return -1;
            value = E::SECOND;
            if (read(ref) != 42 || read(cref) != 42) return -2;
            return result;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test")() == 321);
}

TEST_CASE("Typed enum — backing reference conversions reject incompatible targets",
          "[gen][enum][typed][conversion][error][regression]") {
    SECTION("mutable backing reference") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"(
            module enum_mutable_backing_argument;
            struct Value { number : int; }
            enum E : Value { FIRST{.number = 17}; }
            mutate(value : Value&) {}
            test() { value : E = E::FIRST; mutate(value); }
        )"), k::log::compiler_error);
    }
    SECTION("mutable backing reference from enum entry") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"(
            module enum_mutable_backing_entry;
            struct Value { number : int; }
            enum E : Value { FIRST{.number = 17}; }
            mutate(value : Value&) {}
            test() { mutate(E::FIRST); }
        )"), k::log::compiler_error);
    }
    SECTION("mutable backing reference variable") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"(
            module enum_mutable_backing_variable;
            struct Value { number : int; }
            enum E : Value { FIRST{.number = 17}; }
            test() { value : Value& = E::FIRST; }
        )"), k::log::compiler_error);
    }
    SECTION("unrelated aggregate") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"(
            module enum_wrong_backing_argument;
            struct Value { number : int; }
            struct Other { number : int; }
            enum E : Value { FIRST{.number = 17}; }
            read(value : const Other&) {}
            test() { value : E = E::FIRST; read(value); }
        )"), k::log::compiler_error);
    }
    SECTION("integer-backed enum") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"(
            module integer_enum_backing_argument;
            struct Value { number : int; }
            enum E { FIRST; }
            read(value : const Value&) {}
            test() { value : E = E::FIRST; read(value); }
        )"), k::log::compiler_error);
    }
}

TEST_CASE("Typed enum — aggregate alias chains preserve backing table references",
          "[gen][enum][typed][alias][regression]") {
    auto jit = gen_jit(R"(
        module enum_aggregate_alias;
        namespace api {
            alias PointAlias : values::Point;
            alias Backing : PointAlias;
            enum Direction : Backing {
                FIRST{.x = 17};
                SECOND{.x = 42};
            }
            namespace values {
                struct Point { x: int; }
            }
        }
        get_index() : int { return api::Direction::SECOND; }
        get_first() : int {
            p: const api::PointAlias& = api::Direction::FIRST;
            return p.x;
        }
        get_second() : int {
            p: const api::values::Point& = api::Direction::SECOND;
            return p.x;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("get_index")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("get_first")() == 17);
    CHECK(jit->lookup_symbol<int(*)()>("get_second")() == 42);
}

TEST_CASE("Typed enum — aliases to imported aggregates preserve backing references",
          "[gen][enum][typed][alias][import][regression]") {
    constexpr std::string_view producer = R"(
        module enum_alias_source;
        struct Point { x: int; }
        alias ExportedPoint : Point;
        enum State { START = 3; }
    )";
    constexpr std::string_view consumer = R"(
        module enum_alias_consumer;
        import enum_alias_source;
        alias PointAlias : enum_alias_source::Point;
        alias Backing : PointAlias;
        alias BarePoint : Point;
        enum Direct : Point {
            VALUE{.x = 31};
        }
        enum BareAlias : BarePoint {
            VALUE{.x = 37};
        }
        enum Extended : State { END = 4; }
        namespace local {
            enum Point { START = 7; }
            enum Derived : Point { END = 8; }
        }
        enum Direction : Backing {
            FIRST{.x = 17};
            SECOND{.x = 42};
        }
        enum Other : enum_alias_source::ExportedPoint {
            VALUE{.x = 23};
        }
        main() : int {
            first: const PointAlias& = Direction::FIRST;
            second: const enum_alias_source::Point& = Direction::SECOND;
            other: const enum_alias_source::Point& = Other::VALUE;
            direct: const Point& = Direct::VALUE;
            bare: const BarePoint& = BareAlias::VALUE;
            if (first.x != 17 || second.x != 42 || other.x != 23) return 1;
            if (Direction::SECOND != 1) return 2;
            if (direct.x != 31 || bare.x != 37) return 3;
            if (Extended::START != 3 || local::Derived::START != 7) return 4;
            return 42;
        }
    )";
    auto result = build_exec_with_lib(producer, consumer);
    INFO(result.err);
    CHECK(result.exit_code == 42);
}

TEST_CASE("Typed enum — a namespace does not resolve as an imported aggregate base",
          "[gen][enum][typed][import][regression]") {
    TmpKdi lib(R"(
        module enum_namespace_source;
        struct Point { x: int; }
    )");
    auto compiler = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("enum_namespace_source", lib.kdi_path);
    compiler->set_file_resolver(resolver);
    try {
        compiler->parse_source("enum_namespace_consumer.k", R"(
            module enum_namespace_consumer;
            import enum_namespace_source;
            namespace Point {}
            enum E : Point { VALUE{.x = 42}; }
        )");
        FAIL("Expected an invalid enum base error");
    } catch (const k::log::compiler_error& error) {
        CHECK(error.get_diagnostic().code
              == static_cast<unsigned int>(k::diag::structure_diag::ERR_ENUM_ENTRY_NOT_FOUND));
    }
}

TEST_CASE("Typed enum — aggregate alias target follows a using declaration",
          "[gen][enum][typed][alias][regression]") {
    auto jit = gen_jit(R"(
        module enum_alias_using;
        using Selected = values::Point;
        alias Backing : Selected;
        enum E : Backing { VALUE{.x = 42}; }
        namespace values { struct Point { x: int; } }
        read() : int {
            p: const values::Point& = E::VALUE;
            return p.x;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("read")() == 42);
}

TEST_CASE("Typed enum — synthetic imported aggregate scopes are not namespaces",
          "[gen][enum][typed][alias][import][regression]") {
    TmpKdi lib(R"(
        module enum_alias_fake_source;
        struct Point { x: int; }
    )");
    test_logger logger;
    k::source source{R"(
        module enum_alias_fake_consumer;
        import enum_alias_fake_source;
        alias Backing : enum_alias_fake_source::Point;
        enum E : Backing { VALUE{.x = 42}; }
    )"};
    k::parse::parser parser(logger, source);
    auto ast = parser.parse_unit();
    REQUIRE(ast);
    auto context = k::model::context::create();
    auto unit = k::model::unit::create(context);
    k::model::model_builder::visit(logger, context, *ast, *unit);
    k::path_lookup_file_resolver files;
    files.add_explicit_path("enum_alias_fake_source", lib.kdi_path);
    k::model::kdi_importer importer(*unit, files, logger);
    importer.import_all();
    importer.materialise_all(context);
    auto imported_scope = unit->get_root_namespace()->get_child_namespace("enum_alias_fake_source");
    REQUIRE(imported_scope);
    auto point = imported_scope->get_aggregate("Point");
    REQUIRE(point);
    auto synthetic_scope = imported_scope->get_child_namespace("Point");
    REQUIRE_FALSE(synthetic_scope->is_declared_namespace());

    k::model::gen::symbol_resolver symbols(logger, context, *unit);
    REQUIRE_NOTHROW(symbols.resolve());
    auto en = unit->get_root_namespace()->get_enum("E");
    REQUIRE(en);
    CHECK(en->get_object_type() == point->get_struct_type());
}

TEST_CASE("Typed enum — aliases prefer imported aggregates over serialized lookup scopes",
          "[gen][enum][typed][alias][import][regression]") {
    auto producer = compile_model(R"(
        module enum_alias_serialized_source;
        struct Point { x: int; }
    )");
    REQUIRE(producer);
    k::model::kdi_builder builder(*producer->get_context_for_test());
    producer->get_unit()->accept(builder);
    auto metadata = builder.take();
    metadata.header.dependencies.clear();
    bool has_point_scope = false;
    for (const auto& child : metadata.unit.root_ns.namespaces) {
        if (child.name == "Point") has_point_scope = true;
    }
    if (!has_point_scope) {
        kdi::kdi_namespace synthetic;
        synthetic.name = "Point";
        synthetic.fq_name = "::enum_alias_serialized_source::Point";
        metadata.unit.root_ns.namespaces.push_back(std::move(synthetic));
    }
    auto path = std::filesystem::current_path() / "enum_alias_serialized_source_fixture.kdi";
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove(path, ec); }
    } cleanup{path};
    REQUIRE(kdi::kdi_write_cbor_file(metadata, path.string()));

    test_logger logger;
    k::source source{R"(
        module enum_alias_serialized_consumer;
        import enum_alias_serialized_source;
        alias Qualified : enum_alias_serialized_source::Point;
        alias Rooted : ::enum_alias_serialized_source::Point;
        enum First : Qualified { VALUE{.x = 17}; }
        enum Second : Rooted { VALUE{.x = 42}; }
        namespace client {
            alias Backing : enum_alias_serialized_source::Point;
            enum Third : Backing { VALUE{.x = 23}; }
        }
    )"};
    k::parse::parser parser(logger, source);
    auto ast = parser.parse_unit();
    REQUIRE(ast);
    auto context = k::model::context::create();
    auto unit = k::model::unit::create(context);
    k::model::model_builder::visit(logger, context, *ast, *unit);
    k::path_lookup_file_resolver files;
    files.add_explicit_path("enum_alias_serialized_source", path.string());
    k::model::kdi_importer importer(*unit, files, logger);
    importer.import_all();
    importer.materialise_all(context);

    auto imported_scope = unit->get_root_namespace()->get_child_namespace("enum_alias_serialized_source");
    auto point = imported_scope->get_aggregate("Point");
    auto synthetic_scope = imported_scope->get_child_namespace("Point");
    REQUIRE(point);
    REQUIRE(synthetic_scope->is_declared_namespace());
    REQUIRE_FALSE(synthetic_scope->is_source_declared_namespace());

    k::model::gen::symbol_resolver symbols(logger, context, *unit);
    REQUIRE_NOTHROW(symbols.resolve());
    auto root = unit->get_root_namespace();
    for (const auto& en : {root->get_enum("First"), root->get_enum("Second"),
                           root->get_child_namespace("client")->get_enum("Third")}) {
        REQUIRE(en);
        CHECK(en->get_object_type() == point->get_struct_type());
    }
}

TEST_CASE("Typed enum — cyclic aggregate aliases retain the alias cycle diagnostic",
          "[gen][enum][typed][alias][regression]") {
    try {
        gen_jit_throws(R"(
            module enum_alias_cycle;
            alias A : B;
            alias B : A;
            enum E : A { VALUE; }
        )");
        FAIL("Expected an alias cycle error");
    } catch (const k::log::compiler_error& error) {
        CHECK(error.get_diagnostic().code
              == static_cast<unsigned int>(k::diag::alias_diag::ERR_ALIAS_CYCLE));
    }
}

TEST_CASE("Typed enum — namespace alias targets remain invalid",
          "[gen][enum][typed][alias][regression]") {
    try {
        gen_jit_throws(R"(
            module enum_alias_namespace;
            namespace values { struct Point { x: int; } }
            alias Backing : values;
            enum E : Backing { VALUE; }
        )");
        FAIL("Expected a namespace alias error");
    } catch (const k::log::compiler_error& error) {
        CHECK(error.get_diagnostic().code
              == static_cast<unsigned int>(k::diag::alias_diag::ERR_ALIAS_NAMESPACE_TARGET));
    }
}

TEST_CASE("Typed enum — imported namespaces cannot be alias targets",
          "[gen][enum][typed][alias][import][regression]") {
    TmpKdi lib(R"(
        module enum_alias_namespace_source;
        struct Point { x: int; }
        namespace values { struct Marker { x: int; } }
    )");
    for (auto source : {
        R"(
            module enum_alias_namespace_consumer;
            import enum_alias_namespace_source;
            alias Backing : enum_alias_namespace_source::values;
            enum E : Backing { VALUE; }
        )",
        R"(
            module enum_alias_namespace_consumer;
            import enum_alias_namespace_source;
            namespace enum_alias_namespace_source::Point {}
            alias Backing : enum_alias_namespace_source::Point;
            enum E : Backing { VALUE; }
        )",
        R"(
            module enum_alias_namespace_consumer;
            import enum_alias_namespace_source;
            typedef Backing : ::enum_alias_namespace_source::values;
        )",
        R"(
            module enum_alias_namespace_consumer;
            import enum_alias_namespace_source;
            namespace enum_alias_namespace_source::Point::Nested {}
            alias Backing : ::enum_alias_namespace_source::Point;
        )"
    }) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("enum_alias_namespace_source", lib.kdi_path);
        compiler->set_file_resolver(resolver);
        try {
            compiler->parse_source("enum_alias_namespace_consumer.k", source);
            FAIL("Expected a namespace alias error");
        } catch (const k::log::compiler_error& error) {
            CHECK(error.get_diagnostic().code
                  == static_cast<unsigned int>(k::diag::alias_diag::ERR_ALIAS_NAMESPACE_TARGET));
        }
    }
}

TEST_CASE("Typed enum — object to enum conversion and soft-fail in if", "[gen][enum][typed][expected]") {
    auto jit = gen_jit(R"(
        module gen_enum_46;
        struct S {
            a: int;
            equals(other: S&) : bool { return a == other.a; }
        }
        enum E : S {
            V1{.a = 1} default;
            V2{.a = 2};
        }
        test_match() : int {
            s : S{.a = 2};
            e : E = s;
            return e;
        }
        test_softfail_if() : int {
            s : S{.a = 99};
            if(e : E = s) {
                return 10 + e;
            } else {
                return 7;
            }
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_match")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("test_softfail_if")() == 7);
}

TEST_CASE("Typed enum — object to enum conversion hard-fails outside if", "[gen][enum][typed][expected]") {
    auto res = build_and_exec(R"(
        module gen_enum_47;
        struct S {
            a: int;
            equals(other: S&) : bool { return a == other.a; }
        }
        enum E : S {
            V1{.a = 1} default;
            V2{.a = 2};
        }
        main() : int {
            s : S{.a = 99};
            e : E = s;
            return e;
        }
    )");
    REQUIRE(res.exit_code != 0);
}

TEST_CASE("Typed enum — reverse lookup visits each aliased slot once",
          "[gen][enum][typed][alias][regression]") {
    auto jit = gen_jit(R"(
        module enum_alias_reverse_lookup;
        comparisons : int = 0;
        struct S {
            a : int;
            equals(other : S&) : bool {
                comparisons = comparisons + 1;
                return a == other.a;
            }
        }
        enum E : S {
            FIRST{.a = 1};
            FIRST_ALIAS = FIRST;
            SECOND{.a = 2};
            SECOND_ALIAS = SECOND;
        }
        match_alias() : int {
            comparisons = 0;
            s : S{.a = 2};
            e : E = s;
            ref : const S& = E::SECOND_ALIAS;
            return comparisons * 100 + e * 10 + ref.a;
        }
        miss_alias() : int {
            comparisons = 0;
            s : S{.a = 99};
            if (e : E = s) {
                return -1;
            } else {
                return comparisons;
            }
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("match_alias")() == 212);
    CHECK(jit->lookup_symbol<int(*)()>("miss_alias")() == 2);
}

TEST_CASE("Typed enum — constructor arguments cannot stand in for fields",
          "[gen][enum][typed][initializer][regression]") {
    REQUIRE_THROWS(gen_jit_throws(R"(
        module k;
        struct Point { x : int; y : int; }
        enum Dir : Point { UP(0, 1); }
    )"));
}

TEST_CASE("Typed enum — constructor resolution retains adapted arguments",
          "[gen][enum][typed][initializer][regression]") {
    auto compiler = k::compiler::create();
    try {
        compiler->parse_source("enum_constructor_resolution.k", R"K(
            module k;
            enum Token { ZERO; }
            struct Value {
                Value(number : long, token : Token = Token::ZERO) {}
            }
            enum Derived : Base { SECOND(2); }
            enum Base : Value { FIRST(1); }
        )K");
        FAIL("Runtime table construction must not be silently synthesized");
    } catch (const k::log::compiler_error& error) {
        REQUIRE(error.get_diagnostic().code == static_cast<unsigned int>(
            k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER));
    }
    auto base = find_enum(compiler, "Base");
    auto derived = find_enum(compiler, "Derived");
    REQUIRE(base);
    REQUIRE(derived);
    REQUIRE(base->entries().size() == 1);
    REQUIRE(derived->entries().size() == 2);
    const auto& first = base->entries()[0];
    const auto& second = derived->entries()[1];
    REQUIRE(first.resolved_constructor);
    REQUIRE(second.resolved_constructor == first.resolved_constructor);
    CHECK(derived->entries()[0].resolved_constructor == first.resolved_constructor);
    REQUIRE(first.ctor_args.size() == 1);
    REQUIRE(first.adapted_ctor_args.size() == 2);
    CHECK(first.adapted_ctor_args[0] != first.ctor_args[0]);
    CHECK(k::model::type::are_equal(first.adapted_ctor_args[0]->get_type(),
                                   first.resolved_constructor->parameters()[0]->get_type()));
    CHECK(first.adapted_ctor_args[0]->parent<k::model::element>() == base);
    CHECK(first.adapted_ctor_args[1]->parent<k::model::element>()
          == first.resolved_constructor->parameters()[1]);
    CHECK(derived->entries()[0].adapted_ctor_args[0] == first.adapted_ctor_args[0]);
}

TEST_CASE("Typed enum — resolves constructor overloads in declaration scope",
          "[gen][enum][typed][initializer][regression]") {
    auto compiler = k::compiler::create();
    try {
        compiler->parse_source("enum_constructor_overload.k", R"K(
            module k;
            namespace outer {
                seed : int = 4;
                struct Value {
                    Value(number : int) {}
                    Value(number : long) {}
                }
                enum E : Value { INT(seed); LONG(1L); }
            }
        )K");
        FAIL("Runtime table construction must not be silently synthesized");
    } catch (const k::log::compiler_error& error) {
        REQUIRE(error.get_diagnostic().code == static_cast<unsigned int>(
            k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER));
    }
    auto root = compiler->get_unit()->get_root_namespace();
    auto outer = root->get_child_namespace("outer");
    REQUIRE(outer);
    auto en = outer->get_enum("E");
    REQUIRE(en);
    REQUIRE(en->entries().size() == 2);
    REQUIRE(en->entries()[0].resolved_constructor);
    REQUIRE(en->entries()[1].resolved_constructor);
    CHECK(en->entries()[0].resolved_constructor != en->entries()[1].resolved_constructor);
    CHECK(en->entries()[0].ctor_args[0]->ancestor<k::model::enumeration>() == en);
}

TEST_CASE("Typed enum — constructor and implicit initializer failures diagnose",
          "[gen][enum][typed][initializer][regression]") {
    std::string_view source;
    std::string_view expected_message;
    unsigned int expected;
    SECTION("missing zero-argument constructor") {
        source = R"(module k; struct Value { Value(v : int) {} } enum E : Value { BAD(); })";
        expected = static_cast<unsigned int>(k::diag::symbol_diag::ERR_STATIC_CTOR_INIT_FAILED);
        expected_message = "No constructor found";
    }
    SECTION("wrong argument count") {
        source = R"(module k; struct Value { Value(v : int) {} } enum E : Value { BAD(1, 2); })";
        expected = static_cast<unsigned int>(k::diag::symbol_diag::ERR_STATIC_CTOR_INIT_FAILED);
        expected_message = "No constructor found";
    }
    SECTION("wrong argument type") {
        source = R"(module k; struct Value { Value(v : int) {} } enum E : Value { BAD(null); })";
        expected = static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_AMBIGUOUS);
        expected_message = "No viable constructor";
    }
    SECTION("private constructor") {
        source = R"(module k; class Value { private Value(v : int) {} } enum E : Value { BAD(1); })";
        expected = static_cast<unsigned int>(k::diag::function_diag::ERR_FUNC_CTOR_VISIBILITY_MISMATCH);
        expected_message = "constructor of struct";
    }
    SECTION("ambiguous overloads") {
        source = R"(module k;
            value : short = 1;
            struct Value { Value(v : int) {} Value(v : long) {} }
            enum E : Value { BAD(value); })";
        expected = static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_AMBIGUOUS);
        expected_message = "Ambiguous constructor";
    }
    SECTION("nontrivial implicit entry") {
        source = R"(module k; struct Value { ~Value() {} } enum E : Value { BAD; })";
        expected = static_cast<unsigned int>(k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER);
        expected_message = "Implicit entry";
    }
    SECTION("implicit increment with a nontrivial destructor") {
        source = R"(module k; struct Value { v : int; ~Value() {} }
                    enum E : Value { FIRST{.v = 1}; BAD; })";
        expected = static_cast<unsigned int>(k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER);
        expected_message = "Implicit entry 'BAD' requires a trivially copyable backing type";
    }
    SECTION("implicit entry with a runtime-constructed base") {
        source = R"(module k;
                    struct Base { x : int; Base() : x(5) {} }
                    struct Value : Base { y : int; }
                    enum E : Value { BAD; })";
        expected = static_cast<unsigned int>(k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER);
        expected_message = "Implicit entry 'BAD' requires a trivially copyable backing type";
    }
    SECTION("implicit increment without an integer field") {
        source = R"(module k; struct Value { p : int*; } enum E : Value { FIRST; BAD; })";
        expected = static_cast<unsigned int>(k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER);
        expected_message = "implicit increment requires an integer field";
    }
    SECTION("nonliteral designated entry") {
        source = R"(module k; number : int = 2; struct Value { v : int; }
                    enum E : Value { BAD{.v = number}; })";
        expected = static_cast<unsigned int>(k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER);
        expected_message = "designated field value is not an integer literal";
    }
    SECTION("designated entry after runtime constructor") {
        source = R"(module k; struct Value { id : int; Value(v : int) : id(v) {} }
                    enum E : Value { FIRST(1); BAD{.id = 2}; })";
        expected = static_cast<unsigned int>(k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER);
        expected_message = "Enum entry 'BAD' cannot mix designated initialization with runtime constructors";
    }
    SECTION("designated entry before runtime constructor") {
        source = R"(module k; struct Value { id : int; Value(v : int) : id(v) {} }
                    enum E : Value { BAD{.id = 2}; ALIAS = BAD; FIRST(1); })";
        expected = static_cast<unsigned int>(k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER);
        expected_message = "Enum entry 'BAD' cannot mix designated initialization with runtime constructors";
    }
    SECTION("designated entry after zero-argument runtime constructor") {
        source = R"(module k; struct Value { id : int; Value() : id(3) {} }
                    enum E : Value { FIRST(); BAD{.id = 2}; })";
        expected = static_cast<unsigned int>(k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER);
        expected_message = "Enum entry 'BAD' cannot mix designated initialization with runtime constructors";
    }
    SECTION("mixed entries in a derived declaration") {
        source = R"(module k; struct Value { id : int; Value(v : int) : id(v) {} }
                    enum Base : Value { FIRST{.id = 1}; }
                    enum Derived : Base { SECOND(2); BAD{.id = 3}; })";
        expected = static_cast<unsigned int>(k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER);
        expected_message = "Enum entry 'BAD' cannot mix designated initialization with runtime constructors";
    }
    test_logger logger;
    REQUIRE_FALSE(compile_collect_diagnostics(source, nullptr, logger));
    REQUIRE_FALSE(logger.diagnostics.empty());
    CHECK(logger.diagnostics.back().code == expected);
    CHECK(k::log::format_diagnostic_message(logger.diagnostics.back()).find(expected_message)
          != std::string::npos);
}

TEST_CASE("Typed enum — a protected member-template constructor follows the enumeration site",
          "[gen][enum][typed][initializer][ranked-copy][regression]") {
    const std::string value = R"(
        struct Value {
            Value() : id(0) {}
        protected:
            id : int;
            template<typename U> Value(v : U) : id(v) {}
        }
    )";
    SECTION("an enum declared in a derived aggregate may select it") {
        test_logger logger;
        CHECK(compile_collect_diagnostics("module k;" + value + R"(
            struct Derived : Value { enum E : Value { FIRST(1); SECOND(2L); } }
        )", nullptr, logger));
    }
    SECTION("an unrelated enum reports the access before the recipe body") {
        test_logger logger;
        CHECK_FALSE(compile_collect_diagnostics(R"(module k;
            struct Value {
                Value() : id(0) {}
            protected:
                id : int;
                template<typename U> Value(v : U) : id(v) { v.nonexistent(); }
            }
            enum E : Value { FIRST(1); }
        )", nullptr, logger));
        REQUIRE_FALSE(logger.diagnostics.empty());
        CHECK(logger.diagnostics.front().code == static_cast<unsigned int>(
            k::diag::function_diag::ERR_FUNC_CTOR_VISIBILITY_MISMATCH));
    }
    SECTION("an unrelated enum is rejected for a valid recipe as well") {
        test_logger logger;
        CHECK_FALSE(compile_collect_diagnostics("module k;" + value + "enum E : Value { FIRST(1); }",
                                                nullptr, logger));
        REQUIRE_FALSE(logger.diagnostics.empty());
        CHECK(logger.diagnostics.back().code == static_cast<unsigned int>(
            k::diag::function_diag::ERR_FUNC_CTOR_VISIBILITY_MISMATCH));
    }
}

TEST_CASE("Typed enum — mixed local initializers on an imported base diagnose",
          "[gen][enum][typed][initializer][import][regression]") {
    TmpKdi lib(R"(
        module enum_mixed_source;
        struct Value { id : int; Value(v : int) : id(v) {} }
        enum Base : Value { FIRST(1); }
    )");
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("enum_mixed_source", lib.kdi_path);
    test_logger logger;
    REQUIRE_FALSE(compile_collect_diagnostics(R"(
        module enum_mixed_consumer;
        import enum_mixed_source;
        enum Derived : enum_mixed_source::Base { SECOND(2); BAD{.id = 3}; }
    )", resolver, logger));
    REQUIRE_FALSE(logger.diagnostics.empty());
    CHECK(logger.diagnostics.back().code == static_cast<unsigned int>(
        k::diag::structure_diag::ERR_ENUM_UNSUPPORTED_INITIALIZER));
    CHECK(k::log::format_diagnostic_message(logger.diagnostics.back()).find(
        "Enum entry 'BAD' cannot mix designated initialization with runtime constructors") != std::string::npos);
}

TEST_CASE("Typed enum — alias shares backing object slot", "[gen][enum][typed][expected]") {
    auto jit = gen_jit(R"(
        module gen_enum_49;
        struct S {
            a: int;
        }
        enum E : S {
            V1{.a = 10};
            A1 = V1;
        }
        read_alias() : int {
            s : const S& = E::A1;
            return s.a;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("read_alias")() == 10);
}

TEST_CASE("Enum visibility specifiers override visibility groups", "[gen][enum][visibility][regression]") {
    auto compiler = compile_model(R"K(
        module k;
        enum Default { VALUE; }
        private:
        enum GroupPrivate { VALUE; }
        public enum ExplicitPublic { VALUE; }
        protected enum ExplicitProtected { VALUE; }
        public:
        private enum ExplicitPrivate { VALUE; }
        enum GroupPublic { VALUE; }
    )K");
    REQUIRE(compiler);
    auto root = compiler->get_unit()->get_root_namespace();
    const std::pair<const char*, k::model::visibility> cases[] = {
        {"Default", k::model::PUBLIC},
        {"GroupPrivate", k::model::PRIVATE},
        {"ExplicitPublic", k::model::PUBLIC},
        {"ExplicitProtected", k::model::PROTECTED},
        {"ExplicitPrivate", k::model::PRIVATE},
        {"GroupPublic", k::model::PUBLIC},
    };
    for (const auto& [name, expected] : cases) {
        INFO(name);
        auto en = root->get_enum(name);
        REQUIRE(en);
        CHECK(en->get_visibility() == expected);
    }
}

TEST_CASE("Typed enum — String backing constructs literal entries once",
          "[gen][enum][typed][runtime][regression]") {
    auto jit = gen_jit(R"(
        module enum_runtime_string;
        alias Text : String;
        enum Label : String {
            HELLO("hello");
            HELLO_ALIAS = HELLO;
            EMPTY("");
            AGAIN("hello");
        }
        enum AliasedLabel : Text {
            HELLO("hello");
        }
        lengths() : int {
            a : const String& = Label::HELLO;
            b : const String& = Label::HELLO_ALIAS;
            c : const String& = Label::EMPTY;
            d : const String& = Label::AGAIN;
            e : const String& = AliasedLabel::HELLO;
            return a.size() * 10000 + b.size() * 1000 + c.size() * 100 + d.size() * 10 + e.size();
        }
    )");
    REQUIRE(jit);
    auto lengths = jit->lookup_symbol<int(*)()>("lengths");
    REQUIRE(lengths);
    CHECK(lengths() == 55055);
    CHECK(lengths() == 55055);
}

TEST_CASE("Typed enum — JIT imports initialized runtime backing through its accessor",
          "[gen][enum][typed][runtime][import][regression]") {
    namespace fs = std::filesystem;
    struct Artifacts {
        fs::path path;
        ~Artifacts() {
            std::error_code error;
            fs::remove_all(path, error);
        }
    } artifacts;
    static std::atomic<unsigned> sequence{0};
    while (artifacts.path.empty()) {
        auto candidate = fs::current_path() /
            (".klang-enum-runtime-jit-" + std::to_string(++sequence));
        if (fs::create_directory(candidate)) artifacts.path = std::move(candidate);
    }

    REQUIRE(ensure_libk_loaded());
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    resolver->add_search_dir(artifacts.path.string());
    auto producer = k::compiler::create(make_pic_target_machine());
    producer->set_file_resolver(resolver);
    producer->parse_source("enum-runtime-producer.k", R"K(
        module enumruntimejit;
        private:
        public enum Label : String { ALIAS = FIRST; FIRST("one"); SECOND("second"); }
        public:
        private enum Secret : String { VALUE("inside"); }
        constructions : int = 0;
        public struct Value {
            id : int;
            Value(v : int) : id(v) { constructions += 1; }
            equals(other : Value&) : bool { return id == other.id; }
        }
        public enum Number : Value { FIRST(10); SECOND(20); }
        public struct Point { x : int; }
        public enum Constant : Point { FIRST{.x = 7}; SECOND{.x = 9}; }
        public count() : int { return constructions; }
        public hiddenSize() : int {
            value : const String& = Secret::VALUE;
            return value.size();
        }
    )K", false, false);
    REQUIRE_FALSE(producer->has_compilation_error());
    auto secret = producer->get_unit()->get_root_namespace()->get_enum("Secret");
    REQUIRE(secret);
    auto private_accessor = secret->get_table_symbol();
    REQUIRE(private_accessor.ends_with(".get"));
    auto library = artifacts.path / "libenumruntimejit.so";
    REQUIRE(producer->gen_shared_library(library.string()));
    auto kdi_path = library;
    kdi_path.replace_extension(".kdi");
    resolver->add_explicit_path("enumruntimejit", kdi_path);

    auto metadata = kdi::kdi_read_cbor_file(kdi_path.string());
    auto find_enum = [&](const char* name) -> const kdi::kdi_enum* {
        const auto& enums = metadata.unit.root_ns.enums;
        auto it = std::find_if(enums.begin(), enums.end(),
            [&](const auto& en) { return en.name == name; });
        return it == enums.end() ? nullptr : &*it;
    };
    auto* label = find_enum("Label");
    auto* constant = find_enum("Constant");
    REQUIRE(label);
    REQUIRE(label->object_table_symbol);
    REQUIRE(constant);
    REQUIRE(constant->object_table_symbol);
    CHECK_FALSE(find_enum("Secret"));
    CHECK(label->object_table_kind == "runtime");
    CHECK_FALSE(constant->object_table_kind);
    CHECK(label->object_table_symbol->ends_with(".get"));
    CHECK_FALSE(constant->object_table_symbol->ends_with(".get"));

    struct SharedLibrary {
        void* handle;
        ~SharedLibrary() { if (handle) dlclose(handle); }
    } loaded{dlopen(library.c_str(), RTLD_NOW | RTLD_GLOBAL)};
    const char* load_error = loaded.handle ? nullptr : dlerror();
    INFO("dlopen error: " << (load_error ? load_error : ""));
    REQUIRE(loaded.handle);
    REQUIRE(dlsym(loaded.handle, label->object_table_symbol->c_str()));
    REQUIRE(dlsym(loaded.handle, constant->object_table_symbol->c_str()));
    auto runtime_storage = label->object_table_symbol->substr(
        0, label->object_table_symbol->size() - std::string(".get").size());
    CHECK_FALSE(dlsym(loaded.handle, runtime_storage.c_str()));
    CHECK_FALSE(dlsym(loaded.handle, (runtime_storage + ".guard").c_str()));
    CHECK_FALSE(dlsym(loaded.handle, (runtime_storage + ".count").c_str()));
    CHECK_FALSE(dlsym(loaded.handle, (runtime_storage + ".destroy").c_str()));
    CHECK_FALSE(dlsym(loaded.handle, private_accessor.c_str()));

    auto consumer = k::compiler::create();
    consumer->set_file_resolver(resolver);
    consumer->parse_source("enum-runtime-consumer.k", R"K(
        module enumruntimeconsumer;
        import enumruntimejit;
        enum Extended : enumruntimejit::Label { MORE("longer"); SAME = MORE; }
        enum Further : Extended { LAST("end"); }
        run() : int {
            a : const String& = enumruntimejit::Label::FIRST;
            b : const String& = enumruntimejit::Label::ALIAS;
            c : const String& = enumruntimejit::Label::SECOND;
            n : const enumruntimejit::Value& = enumruntimejit::Number::SECOND;
            p : const enumruntimejit::Point& = enumruntimejit::Constant::SECOND;
            return a.size() + b.size() + c.size() + n.id + p.x + enumruntimejit::hiddenSize();
        }
        reverse() : int {
            value : enumruntimejit::Value(20);
            result : enumruntimejit::Number = value;
            return result;
        }
        count() : int { return enumruntimejit::count(); }
        derived() : int {
            a : const String& = Extended::FIRST;
            b : const String& = Extended::ALIAS;
            c : const String& = Further::SECOND;
            d : const String& = Further::SAME;
            e : const String& = Further::LAST;
            return a.size() + b.size() + c.size() + d.size() + e.size() + Further::LAST;
        }
    )K", false, false);
    REQUIRE_FALSE(consumer->has_compilation_error());
    auto jit = consumer->to_jit();
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    auto reverse = jit->lookup_symbol<int(*)()>("reverse");
    auto count = jit->lookup_symbol<int(*)()>("count");
    auto derived = jit->lookup_symbol<int(*)()>("derived");
    REQUIRE(run);
    REQUIRE(reverse);
    REQUIRE(count);
    REQUIRE(derived);
    CHECK(count() == 0);
    CHECK(reverse() == 1);
    CHECK(count() == 3);
    CHECK(run() == 47);
    CHECK(count() == 3);
    CHECK(run() == 47);
    CHECK(count() == 3);
    CHECK(derived() == 24);
    CHECK(derived() == 24);
    jit->finalize_runtime();
}

TEST_CASE("Typed enum — runtime table destroys unique slots in reverse order",
          "[gen][enum][typed][runtime][lifecycle][regression]") {
    auto jit = gen_jit(R"(
        module enum_runtime_lifecycle;
        constructions : int = 0;
        destructions : int = 0;
        order : int = 0;
        struct Value {
            id : int;
            Value(v : int) : id(v) { constructions += 1; }
            ~Value() { destructions += 1; order = order * 10 + id; }
        }
        enum E : Value {
            FIRST(1);
            ALIAS = FIRST;
            SECOND(2);
            THIRD(3);
        }
        use() : int {
            a : const Value& = E::FIRST;
            b : const Value& = E::ALIAS;
            c : const Value& = E::THIRD;
            return a.id + b.id + c.id;
        }
    )");
    REQUIRE(jit);
    auto constructions = jit->lookup_symbol<int*>("constructions");
    auto destructions = jit->lookup_symbol<int*>("destructions");
    auto order = jit->lookup_symbol<int*>("order");
    auto use = jit->lookup_symbol<int(*)()>("use");
    REQUIRE(constructions);
    REQUIRE(destructions);
    REQUIRE(order);
    REQUIRE(use);
    CHECK(*constructions == 0);
    CHECK(use() == 5);
    CHECK(use() == 5);
    CHECK(*constructions == 3);
    CHECK(*destructions == 0);
    jit->finalize_runtime();
    CHECK(*destructions == 3);
    CHECK(*order == 321);
}

TEST_CASE("Typed enum — derived tables copy inherited entries and own their lifetimes",
          "[gen][enum][typed][runtime][lifecycle][regression]") {
    auto jit = gen_jit(R"(
        module enum_runtime_derived;
        copies : int = 0;
        drops : int = 0;
        struct Value {
            id : int;
            Value(v : int) : id(v) {}
            Value(other : const Value&) : id(other.id) { copies += 1; }
            ~Value() { drops += 1; }
        }
        enum Base : Value { FIRST(1); ALIAS = FIRST; SECOND(2); }
        enum Derived : Base { THIRD(3); AGAIN = FIRST; }
        enum Labels : String { FIRST("one"); ALIAS = FIRST; }
        enum MoreLabels : Labels { SECOND("two"); }
        use() : int {
            a : const Value& = Derived::ALIAS;
            b : const Value& = Derived::THIRD;
            c : const String& = MoreLabels::ALIAS;
            d : const String& = MoreLabels::SECOND;
            return a.id + b.id + c.size() + d.size();
        }
    )");
    REQUIRE(jit);
    auto copies = jit->lookup_symbol<int*>("copies");
    auto drops = jit->lookup_symbol<int*>("drops");
    auto use = jit->lookup_symbol<int(*)()>("use");
    REQUIRE(copies);
    REQUIRE(drops);
    REQUIRE(use);
    CHECK(use() == 10);
    CHECK(use() == 10);
    CHECK(*copies == 2);
    CHECK(*drops == 0);
    jit->finalize_runtime();
    CHECK(*drops == 5);
}

TEST_CASE("Typed enum — derived runtime tables retain separately initialized entries",
          "[gen][enum][typed][runtime][initializer][regression]") {
    auto jit = gen_jit(R"(
        module enum_runtime_mixed_derivation;
        struct Value {
            id : int;
            Value(v : int) : id(v) {}
        }
        enum ConstantBase : Value { FIRST{.id = 17}; NEXT; }
        enum ConstructorDerived : ConstantBase { THIRD(31); }
        enum RuntimeBase : Value { FIRST(4); }
        enum DesignatedDerived : RuntimeBase { SECOND{.id = 9}; THIRD; }
        read() : int {
            a : const Value& = ConstructorDerived::FIRST;
            b : const Value& = ConstructorDerived::NEXT;
            c : const Value& = ConstructorDerived::THIRD;
            d : const Value& = DesignatedDerived::FIRST;
            e : const Value& = DesignatedDerived::SECOND;
            f : const Value& = DesignatedDerived::THIRD;
            return a.id + b.id + c.id + d.id + e.id + f.id;
        }
    )");
    REQUIRE(jit);
    auto read = jit->lookup_symbol<int(*)()>("read");
    REQUIRE(read);
    CHECK(read() == 89);
}

TEST_CASE("Typed enum — failed table construction rolls back and can retry",
          "[gen][enum][typed][runtime][lifecycle][regression]") {
    auto jit = gen_jit(R"(
        module enum_runtime_rollback;
        attempts : int = 0;
        destructions : int = 0;
        fail : bool = true;
        struct Value {
            id : int;
            Value(v : int) : id(v) {
                attempts += 1;
                if (v == 2 && fail) throw Exception(924);
            }
            ~Value() { destructions += 1; }
        }
        enum E : Value { FIRST(1); SECOND(2); }
        access() : int {
            try {
                value : const Value& = E::SECOND;
                return value.id;
            } catch (e : Throwable&) { return e.getCode(); }
        }
        retry() : int { fail = false; return access(); }
    )");
    REQUIRE(jit);
    auto attempts = jit->lookup_symbol<int*>("attempts");
    auto destructions = jit->lookup_symbol<int*>("destructions");
    auto access = jit->lookup_symbol<int(*)()>("access");
    auto retry = jit->lookup_symbol<int(*)()>("retry");
    REQUIRE(attempts);
    REQUIRE(destructions);
    REQUIRE(access);
    REQUIRE(retry);
    CHECK(access() == 924);
    CHECK(*attempts == 2);
    CHECK(*destructions == 1);
    CHECK(retry() == 2);
    CHECK(*attempts == 4);
    jit->finalize_runtime();
    CHECK(*destructions == 3);
}

TEST_CASE("Typed enum — reverse lookup initializes a runtime table",
          "[gen][enum][typed][runtime][regression]") {
    auto jit = gen_jit(R"(
        module enum_runtime_reverse;
        struct Value {
            id : int;
            Value(v : int) : id(v) {}
            equals(other : Value&) : bool { return id == other.id; }
        }
        enum E : Value { FIRST(1); SAME = FIRST; SECOND(2); }
        lookup() : int {
            value : Value(2);
            result : E = value;
            return result;
        }
    )");
    REQUIRE(jit);
    auto lookup = jit->lookup_symbol<int(*)()>("lookup");
    REQUIRE(lookup);
    CHECK(lookup() == 1);
}

TEST_CASE("Typed enum — rollback preserves the constructor failure",
          "[gen][enum][typed][runtime][lifecycle][regression]") {
    auto jit = gen_jit(R"(
        module enum_runtime_rollback_throw;
        drops : int = 0;
        struct Value {
            id : int;
            Value(v : int) : id(v) { if (v == 2) throw Exception(924); }
            ~Value() { drops += 1; throw Exception(925); }
        }
        enum E : Value { FIRST(1); SECOND(2); }
        access() : int {
            try {
                value : const Value& = E::SECOND;
                return value.id;
            } catch (e : Throwable&) { return e.getCode(); }
        }
    )");
    REQUIRE(jit);
    auto access = jit->lookup_symbol<int(*)()>("access");
    auto drops = jit->lookup_symbol<int*>("drops");
    REQUIRE(access);
    REQUIRE(drops);
    CHECK(access() == 924);
    CHECK(*drops == 1);
    jit->finalize_runtime();
    CHECK(*drops == 1);
}

TEST_CASE("Typed enum — unsupported runtime table initializers are diagnosed",
          "[gen][enum][typed][runtime][regression]") {
    SECTION("mixed designated and constructor entries") {
        REQUIRE_THROWS(gen_jit_throws(R"(
            module k;
            struct Value { id : int; Value(v : int) : id(v) {} }
            enum E : Value { FIRST(1); SECOND{.id = 2}; }
        )"));
    }
    SECTION("nonliteral constructor argument") {
        REQUIRE_THROWS(gen_jit_throws(R"(
            module k;
            seed : int = 1;
            struct Value { Value(v : int) {} }
            enum E : Value { FIRST(seed); }
        )"));
    }
    SECTION("noncopyable inherited runtime entry") {
        REQUIRE_THROWS(gen_jit_throws(R"(
            module k;
            struct Value { Value(v : int) {} ~Value() {} }
            enum Base : Value { FIRST(1); }
            enum Derived : Base { SECOND(2); }
        )"));
    }
}

TEST_CASE("Typed enum — object to enum conversion requires equality", "[gen][enum][typed][expected]") {
    REQUIRE_THROWS(gen_jit_throws(R"(
        module gen_enum_50;
        struct S {
            a: int;
        }
        enum E : S {
            V1{.a = 1} default;
        }
        main() : int {
            s : S{.a = 1};
            e : E = s;
            return e;
        }
    )"));
}

// ════════════════════════════════════════════════════════════════════════════
//  Regression: enum member default-initialization must use the enum's underlying
//  integer width — NOT the raw `long long` (i128) variant value.
//
//  A struct member of enum type with no explicit initializer is default-
//  constructed by the constructor. The default value was built as a
//  value_expression holding a `long long` (see
//  type_reference_resolver::visit_constructor_invocation_expression), which
//  get_llvm_constant_from_value emitted as an i128 constant. Storing that i128
//  into the enum field (whose underlying type is typically i8) overran the field
//  and corrupted the surrounding stack, producing a SIGSEGV at runtime.
//
//  The fix coerces the constant to the enum's underlying integer width in
//  context::get_llvm_constant_from_value_expression. This test constructs such a
//  struct and checks every field keeps its correct default value (no corruption).
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Enum member default init keeps underlying width (no stack corruption)",
          "[gen][enum][default-init][regression]") {
    auto jit = gen_jit(R"(
        module gen_enum_51;
        enum Status { Idle; Running = 5; Done; }
        struct Task {
            id : unsigned int;
            status : Status;
            active : bool;
        public:
            Task() { id = 42u; }
            const getId() : unsigned int { return id; }
            const getStatus() : int { return (int) status; }
            const isActive() : bool { return active; }
        }
        // id set by the constructor
        task_id() : int {
            t : Task;
            return (int) t.getId();
        }
        // status defaults to the default entry (Idle = 0)
        task_status() : int {
            t : Task;
            return t.getStatus();
        }
        // active defaults to false (0)
        task_active() : int {
            t : Task;
            if (t.isActive()) return 1;
            return 0;
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("task_id")() == 42);
    CHECK(jit->lookup_symbol<int(*)()>("task_status")() == 0);
    CHECK(jit->lookup_symbol<int(*)()>("task_active")() == 0);
}

// Same enum member default-init issue but exercised through a template struct
// instantiated with the enum as an explicit template argument — the original
// symptom from the k::Expected<R, E> / libk pattern.
TEST_CASE("Enum template-argument member default init keeps underlying width",
          "[gen][enum][default-init][template][regression]") {
    auto jit = gen_jit(R"(
        module gen_enum_52;
        enum Err { OutOfData; Closed; }

        template<typename R, typename E>
        struct Result {
            _val : R;
            _err : E;
            _hasErr : bool;
        public:
            Result() { _hasErr = false; }
            const value() : R { return _val; }
            const hasError() : bool { return _hasErr; }

            public static ok(v : R&) : Result<R, E> {
                r : Result<R, E>;
                r._val = v;
                r._hasErr = false;
                return r;
            }
        }

        run() : int {
            r : Result<unsigned int, Err> = Result<unsigned int, Err>::ok(7u);
            if (r.hasError()) return -1;
            return (int) r.value();   // 7
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("run")() == 7);
}

// ============================================================
// Explicit underlying type (grammar.ebnf EnumDecl disambiguation, TODO.md)
//
// 'enum X : <primitive>' must use <primitive> as the underlying type verbatim,
// not the smallest primitive type that happens to fit the declared entry
// values. Before the fix, `resolve_enumeration()` always recomputed the
// smallest-fit type and silently discarded the explicit one, so two unrelated
// enums with the same (small) entry values but different declared underlying
// types ended up with identical LLVM representations — masking any layout or
// mangling collision between them.
// ============================================================

TEST_CASE("Enum explicit underlying type is honored, not the smallest-fit type",
          "[gen][enum][underlying][regression]") {
    auto comp = compile_model(R"(
        module gen_enum_53;
        enum ErrA : byte { A; B; }
        enum ErrB : long { A; B; }
    )");
    REQUIRE(comp != nullptr);

    auto err_a = find_enum(comp, "ErrA");
    auto err_b = find_enum(comp, "ErrB");
    REQUIRE(err_a != nullptr);
    REQUIRE(err_b != nullptr);

    // Both enums declare only entries 0 and 1 — a smallest-fit computation
    // would pick the same 1-byte type for both. The explicit underlying type
    // must be honored instead.
    REQUIRE(err_a->get_underlying_type() != nullptr);
    REQUIRE(err_b->get_underlying_type() != nullptr);
    CHECK(err_a->get_underlying_type()->type_size() == 8);   // byte  → 8 bits
    CHECK(err_b->get_underlying_type()->type_size() == 64);  // long  → 64 bits
}

TEST_CASE("Struct fields keep distinct enum underlying widths (no layout collision)",
          "[gen][enum][underlying][regression]") {
    // Exact repro from TODO.md: struct Holder { ea : ErrA; eb : ErrB; } used to
    // emit `%Holder = type { i8, i8 }` for both fields regardless of ErrB's
    // explicit 'long' underlying type.
    auto comp = compile_model(R"(
        module gen_enum_54;
        enum ErrA : byte { A; B; }
        enum ErrB : long { A; B; }
        struct Holder {
            ea : ErrA;
            eb : ErrB;
        }
    )");
    REQUIRE(comp != nullptr);

    auto holder = find_aggregate(comp, "Holder");
    REQUIRE(holder != nullptr);
    auto st = holder->get_struct_type();
    REQUIRE(st != nullptr);

    auto llvm_st = llvm::dyn_cast<llvm::StructType>(st->get_llvm_type());
    REQUIRE(llvm_st != nullptr);
    REQUIRE(llvm_st->getNumElements() == 2);
    CHECK(llvm_st->getElementType(0)->getIntegerBitWidth() == 8);
    CHECK(llvm_st->getElementType(1)->getIntegerBitWidth() == 64);
}

TEST_CASE("Enum explicit underlying type still applies when it matches the smallest fit",
          "[gen][enum][underlying][regression]") {
    // Sanity check: the explicit-type path must not regress the common case
    // where the declared type happens to be the smallest fit anyway.
    auto comp = compile_model(R"(
        module gen_enum_55;
        enum Flag : byte { On; Off; }
    )");
    REQUIRE(comp != nullptr);
    auto flag = find_enum(comp, "Flag");
    REQUIRE(flag != nullptr);
    REQUIRE(flag->get_underlying_type() != nullptr);
    CHECK(flag->get_underlying_type()->type_size() == 8);
    CHECK(flag->get_underlying_type()->is_unsigned() == false);
}

TEST_CASE("Enum explicit underlying type rejects out-of-range entry values",
          "[gen][enum][underlying][regression]") {
    REQUIRE_THROWS(gen_jit_throws(R"(
        module gen_enum_56;
        enum TooSmall : byte { A = 1000; }
    )"));
}

TEST_CASE("Enum entry values reject out-of-range integer literals",
          "[gen][enum][integer-literal][regression]") {
    try {
        gen_jit_throws(R"(
            module gen_enum_57;
            enum Big { A = 2147483647; B = 2147483648; }
        )");
        FAIL("Expected an out-of-range diagnostic");
    } catch (const k::log::compiler_error& error) {
        CHECK(error.get_diagnostic().code ==
              static_cast<unsigned int>(k::diag::model_diag::ERR_INTEGER_LITERAL_OUT_OF_RANGE));
    }
}

TEST_CASE("Enum entry values accept the maximum int literal",
          "[gen][enum][integer-literal][regression]") {
    auto comp = compile_model(R"(
        module gen_enum_58;
        enum Max { A = 2147483647; }
    )");
    REQUIRE(comp != nullptr);
    REQUIRE(find_enum(comp, "Max") != nullptr);
}
