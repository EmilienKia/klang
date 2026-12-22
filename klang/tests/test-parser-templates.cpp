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
#include "../src/lex/lexer.hpp"
#include "../src/parse/parser.hpp"

#include "helpers.hpp"

using namespace k::parse;
using namespace k::log;

// ═══════════════════════════════════════════════════════════════════════════
// Template declaration parsing
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("Parse template struct with typename parameter", "[parser][template]") {
    test_logger log;
    k::source src{"template<typename T> struct Foo {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_struct());
    CHECK(std::string{agg->name.content} == "Foo");
    REQUIRE(agg->is_template());
    REQUIRE(agg->template_params.size() == 1);

    auto& param = agg->template_params[0];
    CHECK(param->is_type_param());
    CHECK(param->kind_kw->type == k::lex::keyword::TYPENAME);
    CHECK(std::string{param->name.content} == "T");
    CHECK(param->constraint_type == nullptr);
    CHECK(param->default_expr == nullptr);
}

TEST_CASE("Parse template function with typename parameter", "[parser][template]") {
    test_logger log;
    k::source src{"template<typename T> swap(a: T+, b: T+) {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto func = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(func);
    CHECK(std::string{func->name.content} == "swap");
    REQUIRE(func->is_template());
    REQUIRE(func->template_params.size() == 1);

    auto& param = func->template_params[0];
    CHECK(param->is_type_param());
    CHECK(param->kind_kw->type == k::lex::keyword::TYPENAME);
    CHECK(std::string{param->name.content} == "T");
}

TEST_CASE("Classic template source spans retain their original buffer",
          "[parser][template][source-span]") {
    test_logger log;
    k::source src{R"K(
        module template_source_spans;
        @Tag{.value = 42} /* aggregate annotation */
        template<typename T> struct Host {
            template<typename U = T> static struct Inner { value : U; }
        }
        @Tag(7) /* function annotation */
        template<typename T> apply(value : T) : T { return value; }
        template<typename T> alias Alias : Host<T>;
    )K"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();
    REQUIRE(unit);
    REQUIRE(unit->declarations.size() == 3);

    auto host = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    auto function = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[1]);
    auto alias = std::dynamic_pointer_cast<ast::alias_decl>(unit->declarations[2]);
    REQUIRE(host);
    REQUIRE(function);
    REQUIRE(alias);
    REQUIRE(host->declarations.size() == 1);
    auto inner = std::dynamic_pointer_cast<ast::aggregate_decl>(host->declarations[0]);
    REQUIRE(inner);

    auto check_span = [&](std::string_view span, const std::string& text, std::string_view start) {
        REQUIRE_FALSE(span.empty());
        CHECK(span == std::string_view(text));
        const auto offset = src.content.find(start);
        REQUIRE(offset != std::string::npos);
        CHECK(span.data() == src.content.data() + offset);
    };
    check_span(host->template_source_span, host->template_source_text, "template<typename T> struct Host");
    check_span(inner->template_source_span, inner->template_source_text, "template<typename U = T>");
    check_span(function->template_source_span, function->template_source_text, "template<typename T> apply");
    check_span(alias->template_source_span, alias->template_source_text, "template<typename T> alias");
    CHECK(host->template_annotation_prefix_span.starts_with("@Tag{.value = 42} /* aggregate annotation */"));
    CHECK(host->template_annotation_prefix_span.data() == src.content.data() + src.content.find("@Tag{"));
    CHECK(function->template_annotation_prefix_span.starts_with("@Tag(7) /* function annotation */"));
    CHECK(function->template_annotation_prefix_span.data() == src.content.data() + src.content.find("@Tag(7)"));
    CHECK(inner->template_annotation_prefix_span.empty());
}

TEST_CASE("Parse generic struct with typename parameter", "[parser][template][generic]") {
    test_logger log;
    k::source src{"generic<typename T> struct Box { public value : T&; }"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    CHECK(agg->is_generic);
    REQUIRE(agg->template_params.size() == 1);
    CHECK(std::string{agg->template_params[0]->name.content} == "T");
}

TEST_CASE("Parse generic struct with class parameter", "[parser][template][generic]") {
    test_logger log;
    k::source src{"generic<class T> struct Box { public value : T&; }"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    CHECK(agg->is_generic);
    REQUIRE(agg->template_params.size() == 1);
    CHECK(agg->template_params[0]->is_type_param());
    CHECK(agg->template_params[0]->kind_kw->type == k::lex::keyword::CLASS);
    CHECK(std::string{agg->template_params[0]->name.content} == "T");
}

TEST_CASE("Parse generic public class with nested aggregate", "[parser][template][generic]") {
    test_logger log;
    k::source src{R"K(generic<class TYPE>
        public class LinkedList {
            private struct Node {
                public val: TYPE&;
            }
        }
    )K"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    CHECK(agg->is_generic);
    REQUIRE(agg->template_params.size() == 1);
    CHECK(agg->template_params[0]->kind_kw->type == k::lex::keyword::CLASS);
    CHECK(std::string{agg->template_params[0]->name.content} == "TYPE");
}

TEST_CASE("Parse generic function with typename parameter", "[parser][template][generic]") {
    test_logger log;
    k::source src{"generic<typename T> wrap(value: T&) : int { return 0; }"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto func = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(func);
    REQUIRE(func->is_template());
    CHECK(func->is_generic);
    REQUIRE(func->template_params.size() == 1);
    CHECK(std::string{func->template_params[0]->name.content} == "T");
}

TEST_CASE("Parse generic function declaration without body keeps generic flag", "[parser][template][generic]") {
    test_logger log;
    k::source src{"generic<typename T> declare(value: T&) : int;"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto func = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(func);
    REQUIRE(func->is_template());
    CHECK(func->is_generic);
    CHECK(func->content == nullptr);
}

TEST_CASE("Parse generic function redirect keeps generic flag", "[parser][template][generic]") {
    test_logger log;
    k::source src{"generic<typename T> call(value: T&) : int -> target;"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto func = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(func);
    REQUIRE(func->is_template());
    CHECK(func->is_generic);
    CHECK(func->aliasing_spec == ast::function_decl::aliasing_spec_t::REDIRECT);
}

TEST_CASE("Parse generic declaration rejects value parameter", "[parser][template][generic][error]") {
    test_logger log;
    k::source src{"generic<typename T, unsigned int N> struct Arr {}"};
    k::parse::parser parser(log, src);

    try {
        (void)parser.parse_unit();
        FAIL("Expected parsing_error");
    } catch (const k::parse::parsing_error& err) {
        REQUIRE(err.get_diagnostic().code
                == static_cast<unsigned int>(k::diag::parser_diag::ERR_GENERIC_VALUE_PARAM_NOT_ALLOWED));
    }
}

TEST_CASE("Parse template struct with multiple parameters", "[parser][template]") {
    test_logger log;
    k::source src{"template<typename T, typename U> struct Pair {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    REQUIRE(agg->template_params.size() == 2);

    CHECK(std::string{agg->template_params[0]->name.content} == "T");
    CHECK(std::string{agg->template_params[1]->name.content} == "U");
}

TEST_CASE("Parse template with value parameter", "[parser][template]") {
    test_logger log;
    k::source src{"template<typename T, unsigned int N> struct Arr {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    REQUIRE(agg->template_params.size() == 2);

    // First param: typename T
    CHECK(agg->template_params[0]->is_type_param());
    CHECK(std::string{agg->template_params[0]->name.content} == "T");

    // Second param: unsigned int N (value parameter)
    CHECK(agg->template_params[1]->is_value_param());
    CHECK(std::string{agg->template_params[1]->name.content} == "N");
    CHECK(agg->template_params[1]->value_type != nullptr);
}

TEST_CASE("Parse template with value parameter and default", "[parser][template]") {
    test_logger log;
    k::source src{"template<typename T, unsigned int N = 10> struct Arr {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    REQUIRE(agg->template_params.size() == 2);

    auto& val_param = agg->template_params[1];
    CHECK(val_param->is_value_param());
    CHECK(std::string{val_param->name.content} == "N");
    CHECK(val_param->default_expr != nullptr);
}

TEST_CASE("Parse template with class constraint", "[parser][template]") {
    test_logger log;
    k::source src{"template<class T : Base> doSomething(t: T&) : int {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto func = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(func);
    REQUIRE(func->is_template());
    REQUIRE(func->template_params.size() == 1);

    auto& param = func->template_params[0];
    CHECK(param->is_type_param());
    CHECK(param->kind_kw->type == k::lex::keyword::CLASS);
    CHECK(std::string{param->name.content} == "T");
    CHECK(param->constraint_type != nullptr);
}

TEST_CASE("Parse Pair<int> as type specifier", "[parser][template]") {
    test_logger log;
    k::source src{"x : Pair<int>"};
    k::parse::parser parser(log, src);
    // Parse as a variable declaration (identifier ':' type ';' is needed, but we can at least verify
    // the type is parsed with template args)
    // Use parse_type_spec directly after consuming 'x' ':'
    auto lx = parser.parse_identifier_expr(); // consume 'x'
    // Actually, let's parse a full variable decl
    // Re-create parser to properly test
    test_logger log2;
    k::source src2{"v : Pair<int>;"};
    k::parse::parser parser2(log2, src2);
    auto unit = parser2.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto var = std::dynamic_pointer_cast<ast::variable_decl>(unit->declarations[0]);
    REQUIRE(var);
    CHECK(std::string{var->name.content} == "v");

    auto id_type = std::dynamic_pointer_cast<ast::identified_type_specifier>(var->type);
    REQUIRE(id_type);
    CHECK(id_type->name.names.size() == 1);
    CHECK(std::string{id_type->name.names[0].content} == "Pair");
    REQUIRE(id_type->template_args.size() == 1);
    CHECK(id_type->template_args[0]->is_type());
}

TEST_CASE("Parse '>>' in a template value argument as a right shift", "[parser][template][regression]") {
    test_logger log;
    k::source src{"get<8ul >> 3ul>()"};
    k::parse::parser parser(log, src);
    auto call = std::dynamic_pointer_cast<ast::parenthesis_postifx_expr>(parser.parse_expression());
    REQUIRE(call);
    auto callee = std::dynamic_pointer_cast<ast::identifier_expr>(call->lexpr());
    REQUIRE(callee);
    REQUIRE(callee->template_args.size() == 1);
    auto shift = std::dynamic_pointer_cast<ast::binary_operator_expr>(callee->template_args[0]->value_arg);
    REQUIRE(shift);
    CHECK(shift->op.type == k::lex::operator_::DOUBLE_CHEVRON_CLOSE);
}

TEST_CASE("Tentative template arguments do not split a '>>' shift", "[parser][template][regression]") {
    test_logger log;
    k::source src{"x < y >> 1"};
    k::parse::parser parser(log, src);
    auto less = std::dynamic_pointer_cast<ast::binary_operator_expr>(parser.parse_expression());
    REQUIRE(less);
    CHECK(less->op.type == k::lex::operator_::CHEVRON_OPEN);
    auto shift = std::dynamic_pointer_cast<ast::binary_operator_expr>(less->rexpr());
    REQUIRE(shift);
    CHECK(shift->op.type == k::lex::operator_::DOUBLE_CHEVRON_CLOSE);
}

TEST_CASE("Parse nested template args: Pair<Pair<int>>", "[parser][template]") {
    test_logger log;
    k::source src{"v : Pair<Pair<int>>;"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto var = std::dynamic_pointer_cast<ast::variable_decl>(unit->declarations[0]);
    REQUIRE(var);

    auto id_type = std::dynamic_pointer_cast<ast::identified_type_specifier>(var->type);
    REQUIRE(id_type);
    CHECK(std::string{id_type->name.names[0].content} == "Pair");
    REQUIRE(id_type->template_args.size() == 1);
    CHECK(id_type->template_args[0]->is_type());

    // The inner type should also be a Pair<int>
    auto inner = std::dynamic_pointer_cast<ast::identified_type_specifier>(id_type->template_args[0]->type_arg);
    REQUIRE(inner);
    CHECK(std::string{inner->name.names[0].content} == "Pair");
    REQUIRE(inner->template_args.size() == 1);
}

TEST_CASE("Non-template struct still parses correctly", "[parser][template]") {
    test_logger log;
    k::source src{"struct Plain {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    CHECK(!agg->is_template());
    CHECK(agg->template_params.empty());
}

TEST_CASE("Non-template function still parses correctly", "[parser][template]") {
    test_logger log;
    k::source src{"foo() : int {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto func = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(func);
    CHECK(!func->is_template());
    CHECK(func->template_params.empty());
}

TEST_CASE("Parse template with struct kind constraint", "[parser][template]") {
    test_logger log;
    k::source src{"template<struct S> process(s: S&) {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto func = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(func);
    REQUIRE(func->is_template());
    REQUIRE(func->template_params.size() == 1);

    auto& param = func->template_params[0];
    CHECK(param->is_type_param());
    CHECK(param->kind_kw->type == k::lex::keyword::STRUCT);
    CHECK(std::string{param->name.content} == "S");
}

// ═══════════════════════════════════════════════════════════════════════════
// M7: Default template parameters — parser level
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("Parse template struct with default type parameter", "[parser][template][defaults]") {
    test_logger log;
    k::source src{"template<typename T = int> struct Box {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    REQUIRE(agg->template_params.size() == 1);

    auto& param = agg->template_params[0];
    CHECK(param->is_type_param());
    CHECK(param->kind_kw->type == k::lex::keyword::TYPENAME);
    CHECK(std::string{param->name.content} == "T");
    CHECK(param->default_type_spec != nullptr);
}

TEST_CASE("Parse template struct with multiple params and partial defaults", "[parser][template][defaults]") {
    test_logger log;
    k::source src{"template<typename K, typename V = int> struct Pair {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    REQUIRE(agg->template_params.size() == 2);

    auto& p0 = agg->template_params[0];
    CHECK(p0->is_type_param());
    CHECK(std::string{p0->name.content} == "K");
    CHECK(p0->default_type_spec == nullptr);

    auto& p1 = agg->template_params[1];
    CHECK(p1->is_type_param());
    CHECK(std::string{p1->name.content} == "V");
    CHECK(p1->default_type_spec != nullptr);
}

TEST_CASE("Parse type reference with empty template arg list <>", "[parser][template][defaults]") {
    test_logger log;
    k::source src{"foo(b: Box<>) {}"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto func = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(func);
    REQUIRE(func->params.size() == 1);

    auto& param_type = func->params[0]->type;
    auto ident_ts = std::dynamic_pointer_cast<ast::identified_type_specifier>(param_type);
    REQUIRE(ident_ts != nullptr);
    CHECK(ident_ts->has_explicit_template_args == true);
    CHECK(ident_ts->template_args.empty());
}

TEST_CASE("Parse qualified template type call Type<T>::foo(args)", "[parser][template][qualified-call]") {
    test_logger log;
    k::source src{R"SRC(
        call() : int {
            return Box<int>::make(42);
        }
    )SRC"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto fn = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(fn != nullptr);
    REQUIRE(fn->content != nullptr);
    REQUIRE(fn->content->statements.size() == 1);

    auto ret = std::dynamic_pointer_cast<ast::return_statement>(fn->content->statements[0]);
    REQUIRE(ret != nullptr);
    auto call = std::dynamic_pointer_cast<ast::parenthesis_postifx_expr>(ret->expr);
    REQUIRE(call != nullptr);

    auto callee = std::dynamic_pointer_cast<ast::identifier_expr>(call->lexpr());
    REQUIRE(callee != nullptr);
    REQUIRE(callee->qident.names.size() == 2);
    CHECK(std::string{callee->qident.names[0].content} == "Box");
    CHECK(std::string{callee->qident.names[1].content} == "make");
    CHECK(callee->has_qualifier_template_args());
    REQUIRE(callee->template_args.size() == 1);
    CHECK(callee->template_args[0]->is_type());
}

TEST_CASE("Relational expression still parses with '<' operator", "[parser][template][qualified-call]") {
    test_logger log;
    k::source src{R"SRC(
        less(a: int, b: int) : int {
            if (a < b) {
                return 1;
            }
            return 0;
        }
    )SRC"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();
    REQUIRE(unit != nullptr);
    REQUIRE(unit->declarations.size() == 1);
}

TEST_CASE("Parse namespace-qualified template type call ns::Type<T>::foo(args)", "[parser][template][qualified-call]") {
    test_logger log;
    k::source src{R"SRC(
        call() : int {
            return math::Box<int>::make(42);
        }
    )SRC"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto fn = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(fn != nullptr);
    auto ret = std::dynamic_pointer_cast<ast::return_statement>(fn->content->statements[0]);
    REQUIRE(ret != nullptr);
    auto call = std::dynamic_pointer_cast<ast::parenthesis_postifx_expr>(ret->expr);
    REQUIRE(call != nullptr);

    auto callee = std::dynamic_pointer_cast<ast::identifier_expr>(call->lexpr());
    REQUIRE(callee != nullptr);
    REQUIRE(callee->qident.names.size() == 3);
    CHECK(std::string{callee->qident.names[0].content} == "math");
    CHECK(std::string{callee->qident.names[1].content} == "Box");
    CHECK(std::string{callee->qident.names[2].content} == "make");
    CHECK(callee->has_qualifier_template_args());
    REQUIRE(callee->template_args.size() == 1);
}

TEST_CASE("Parse absolute namespace-qualified template type call ::k::Type<T>::foo(args)", "[parser][template][qualified-call]") {
    test_logger log;
    k::source src{R"SRC(
        call() : int {
            return ::k::Expected<int, int>::expected(42);
        }
    )SRC"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto fn = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(fn != nullptr);
    auto ret = std::dynamic_pointer_cast<ast::return_statement>(fn->content->statements[0]);
    REQUIRE(ret != nullptr);
    auto call = std::dynamic_pointer_cast<ast::parenthesis_postifx_expr>(ret->expr);
    REQUIRE(call != nullptr);

    auto callee = std::dynamic_pointer_cast<ast::identifier_expr>(call->lexpr());
    REQUIRE(callee != nullptr);
    CHECK(callee->qident.has_root_prefix());
    REQUIRE(callee->qident.names.size() == 3);
    CHECK(std::string{callee->qident.names[0].content} == "k");
    CHECK(std::string{callee->qident.names[1].content} == "Expected");
    CHECK(std::string{callee->qident.names[2].content} == "expected");
    CHECK(callee->has_qualifier_template_args());
    REQUIRE(callee->template_args.size() == 2);
}

TEST_CASE("Relational expression still parses with namespaced identifiers", "[parser][template][qualified-call]") {
    test_logger log;
    k::source src{R"SRC(
        less() : int {
            if (ns::a < ns::b) {
                return 1;
            }
            return 0;
        }
    )SRC"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();
    REQUIRE(unit != nullptr);
    REQUIRE(unit->declarations.size() == 1);
}



