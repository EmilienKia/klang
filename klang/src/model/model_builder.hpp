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


#ifndef KLANG_MODEL_BUILDER_HPP
#define KLANG_MODEL_BUILDER_HPP

#include "../parse/ast.hpp"
#include "model.hpp"
#include "context.hpp"
#include "expressions.hpp"
#include "statements.hpp"
#include "../common/logger.hpp"
#include "../lex/lexer.hpp"
#include <vector>

namespace k::model {

class model_builder : public k::parse::default_ast_visitor, protected k::log::logger_relay {

protected:

    typedef k::parse::default_ast_visitor super;

    k::model::unit& _unit;

    struct context {
        virtual ~context() = default;

        std::shared_ptr<element> content;

        context() = default;
        context(std::shared_ptr<element> content): content(content) {}

        template<typename Ty>
        inline std::shared_ptr<Ty> content_as() const {
            return std::dynamic_pointer_cast<Ty>(content);
        }        
    };

    struct visibility_context : public context {
        model::visibility visibility = model::DEFAULT;

        visibility_context() = default;
        visibility_context(std::shared_ptr<element> elem, model::visibility visibility = model::DEFAULT): context(elem), visibility(visibility) {}
    };

    typedef visibility_context ns_context;
    typedef visibility_context struct_context;
    typedef context func_context;
    typedef context block_context;
    typedef context return_context;
    typedef context if_else_context;
    typedef context while_context;
    typedef context switch_context;
    typedef context for_context;
    typedef context foreach_context;
    typedef context break_context;
    typedef context continue_context;
    typedef context expr_stmt_context;

    template<typename T>
    class stack {
    private:
        std::shared_ptr<T> _ctx;
        std::vector<std::shared_ptr<context>>& _contexts;
    public:
        template<class... Args>
        stack(std::vector<std::shared_ptr<context>>& contexts, Args&&... args) :
        _ctx(std::make_shared<T>(std::forward<Args>(args)...)),
        _contexts(contexts)
        { _contexts.push_back(_ctx); }

        ~stack() {_contexts.pop_back();}
    };

    template<typename Ty = context>
    inline std::shared_ptr<Ty> current_context() const {
        if(_contexts.empty()) {
            return {};
        } else {
            return std::dynamic_pointer_cast<Ty>(_contexts.back());
        }
    }

    template<typename Ty>
    inline std::shared_ptr<Ty> current_context_content() const {
        if(_contexts.empty()) {
            return {};
        } else {
            return _contexts.back()->content_as<Ty>();
        }
    }

    std::shared_ptr<k::model::context> _context;
    bool _building_imported_declarations = false;
    std::shared_ptr<ns> _imported_definition_namespace;
    bool _constraint_source_provenance_unknown = false;
    std::shared_ptr<type> from_type_specifier(const parse::ast::type_specifier& spec);

    /** Stack of contexts. */
    std::vector<std::shared_ptr<context>> _contexts;

    /** Last generated expression. */
    std::shared_ptr<model::expression> _expr;
    /** Last generated statement. */
    std::shared_ptr<model::statement> _stmt;

    /** Current AST declaration being visited (shared_ptr kept alive for diamond-inheritance types). */
    std::shared_ptr<k::parse::ast::declaration> _current_ast_decl;

    model_builder(k::log::logger& logger, std::shared_ptr<k::model::context> context, k::model::unit& unit) :
        k::log::logger_relay(logger),
        _context(context),
        _unit(unit) {}


    void visit_unit(parse::ast::unit &) override;
    void visit_module_name(parse::ast::module_name &) override;
    void visit_import(parse::ast::import &) override;

    void visit_identified_type_specifier(parse::ast::identified_type_specifier &) override;
    void visit_keyword_type_specifier(parse::ast::keyword_type_specifier &) override;
    void visit_const_type_specifier(parse::ast::const_type_specifier &) override;
    void visit_callable_type_specifier(parse::ast::callable_type_specifier &) override;

    void visit_parameter_specifier(parse::ast::parameter_spec &) override;

    void visit_qualified_identifier(parse::ast::qualified_identifier &) override;

    void visit_visibility_decl(parse::ast::visibility_decl &) override;
    void visit_namespace_decl(parse::ast::namespace_decl &) override;
    void visit_using_decl(parse::ast::using_decl &) override;
    void visit_alias_decl(parse::ast::alias_decl &) override;
    void visit_friend_decl(parse::ast::friend_decl &) override;
    void visit_aggregate_decl(parse::ast::aggregate_decl &) override;
    void build_union_from_ast(parse::ast::aggregate_decl &);
    void visit_enum_decl(parse::ast::enum_decl &) override;
    void visit_variable_decl(parse::ast::variable_decl &) override;
    void visit_function_decl(parse::ast::function_decl &) override;

    void visit_block_statement(parse::ast::block_statement &) override;
    void visit_return_statement(parse::ast::return_statement &) override;
    void visit_break_statement(parse::ast::break_statement &) override;
    void visit_continue_statement(parse::ast::continue_statement &) override;
    void visit_throw_statement(parse::ast::throw_statement &) override;
    void visit_try_catch_statement(parse::ast::try_catch_statement &) override;
    void visit_catch_clause(parse::ast::catch_clause &) override;
    void visit_if_else_statement(parse::ast::if_else_statement &) override;
    void visit_while_statement(parse::ast::while_statement &) override;
    void visit_switch_statement(parse::ast::switch_statement &) override;
    void visit_case_statement(parse::ast::case_statement &) override;
    void visit_default_statement(parse::ast::default_statement &) override;
    void visit_for_statement(parse::ast::for_statement &) override;
    void visit_foreach_statement(parse::ast::foreach_statement &) override;
    void visit_expression_statement(parse::ast::expression_statement &) override;

    void visit_literal_expr(parse::ast::literal_expr &) override;
    void visit_keyword_expr(parse::ast::keyword_expr &) override;
    void visit_this_expr(parse::ast::keyword_expr &) override;
    void visit_expr_list_expr(parse::ast::expr_list_expr &) override;
    void visit_conditional_expr(parse::ast::conditional_expr &) override;
    void visit_binary_operator_expr(parse::ast::binary_operator_expr &) override;

    void visit_cast_expr(parse::ast::cast_expr &) override;
    void visit_unary_prefix_expr(parse::ast::unary_prefix_expr &) override;
    void visit_unary_postfix_expr(parse::ast::unary_postfix_expr &) override;
    void visit_bracket_postifx_expr(parse::ast::bracket_postifx_expr &) override;
    void visit_parenthesis_postifx_expr(parse::ast::parenthesis_postifx_expr &) override;
    void visit_member_access_postfix_expr(parse::ast::member_access_postfix_expr &) override;
    void visit_brace_postfix_expr(parse::ast::brace_postfix_expr &) override;
    void visit_identifier_expr(parse::ast::identifier_expr &) override;
    void visit_pack_expansion_expr(parse::ast::pack_expansion_expr &) override;
    void visit_lambda_expression(parse::ast::lambda_expression &) override;

    void visit_new_expr(parse::ast::new_expr &) override;
    void visit_delete_expr(parse::ast::delete_expr &) override;

    void visit_brace_init_list(parse::ast::brace_init_list &) override;

    void visit_comma_expr(parse::ast::expr_list_expr &) override;

    [[noreturn]] void throw_error(unsigned int code, const lex::lexeme& lexeme, const std::string& message, const std::vector<std::string>& args = {}) {
        auto diag = k::log::diagnostic::make_error(code, message, args);
        logger_relay::report(diag);
        throw parse::parsing_error(std::move(diag));
    }

    [[noreturn]] void throw_error(unsigned int code, const lex::opt_ref_any_lexeme& lexeme, const std::string& message, const std::vector<std::string>& args = {}) {
        k::lex::opt_any_lexeme opt = lexeme ? k::lex::opt_any_lexeme{lexeme->get()} : std::nullopt;
        auto diag = k::log::diagnostic::make_error(code, message, args);
        if (opt) diag.at(*opt);
        logger_relay::report(diag);
        throw parse::parsing_error(std::move(diag));
    }

public:
    static std::shared_ptr<expression> build_imported_expression(k::log::logger& logger,
        std::shared_ptr<k::model::context> context, k::parse::ast::expression& src,
        k::model::unit& unit, const std::shared_ptr<parameter>& parameter,
        const std::shared_ptr<ns>& declaration_scope);

    static void visit(k::log::logger& logger, std::shared_ptr<k::model::context> context, k::parse::ast::unit& src, k::model::unit& unit);
    static void visit_imported_declarations(k::log::logger& logger,
        std::shared_ptr<k::model::context> context, k::parse::ast::unit& src,
        k::model::unit& unit, const std::shared_ptr<ns>& declaration_scope);
    static void visit_member(k::log::logger& logger, std::shared_ptr<k::model::context> context,
                             k::parse::ast::function_decl& src, k::model::unit& unit,
                             std::shared_ptr<aggregate> host, visibility vis,
                             const std::shared_ptr<ns>& definition_namespace = {});
    /** Rebuilds a detached nested aggregate (template) recipe inside its imported host. */
    static void visit_member(k::log::logger& logger, std::shared_ptr<k::model::context> context,
                             k::parse::ast::aggregate_decl& src, k::model::unit& unit,
                             std::shared_ptr<aggregate> host, visibility vis,
                             const std::shared_ptr<ns>& definition_namespace);


};


} // k::parse

#endif //KLANG_MODEL_BUILDER_HPP
