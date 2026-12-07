/*
 * K Language compiler
 *
 * Copyright 2023-2024 Emilien Kia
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


#ifndef KLANG_AST_DUMP_HPP
#define KLANG_AST_DUMP_HPP

#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "ast.hpp"


namespace k::parse::dump {

template<typename OSTM>
class ast_dump_visitor : public k::parse::ast_visitor {
        OSTM& _stm;
        size_t off = 0;
    public:

        static void dump(OSTM& stm, k::parse::ast::ast_node& node) {
            k::parse::dump::ast_dump_visitor visit(stm);
            visit.visit_unit(node);
        }

        ast_dump_visitor(OSTM& stm) : _stm(stm) {}

    protected:
        void inc() {
            off++;
        }

        void dec() {
            off--;
        }

        OSTM& prefix() {
            for(size_t n=0; n<off; ++n) {
                _stm << '\t';
            }
            return _stm;
        }

        class prefix_inc;

        friend class prefix_inc;

        class prefix_inc_holder {
            ast_dump_visitor* _visitor = nullptr;
        protected:
            prefix_inc_holder(ast_dump_visitor* visit) : _visitor(visit) { _visitor->inc(); }
            friend class ast_dump_visitor;
        public:
            prefix_inc_holder() = delete;
            prefix_inc_holder(const prefix_inc& other) = delete;
            prefix_inc_holder(prefix_inc&& other) : _visitor(other._visitor) { other._visitor = nullptr;}
            ~prefix_inc_holder() {
                if(_visitor!=nullptr) {
                    _visitor->dec();
                    _visitor = nullptr;
                }
            }
        };

        prefix_inc_holder prefix_inc() {
            return prefix_inc_holder(this);
        }

    public:
        void visit_unit(ast::unit &unit) override {
            // Module name:
            prefix();
            if(unit.module_name) {
                unit.module_name->visit(*this);
            } else {
                _stm << "<<no-module-name>>" << std::endl;
            }

            auto pf = prefix_inc();
            for(auto import : unit.imports) {
                visit_import(*import);
            }
            visit_declarations(unit.declarations);
        }

        void visit_declarations(std::vector<ast::decl_ptr>& decls) {
            for(auto& decl : decls) {
                decl->visit(*this);
            }
        }

        void visit_module_name(ast::module_name& name) override {
            if(name.qname) {
                _stm << "module ";
                name.qname->visit(*this);
            } else {
                _stm << "module <<unamed-module>>";
            }
            _stm << std::endl;
        }

        void visit_import(ast::import& anImport) override {
            prefix() << "import ";
            if(anImport.qname) {
                visit_qualified_identifier(*anImport.qname);
            } else {
                _stm << "<missing>";
            }
            _stm << std::endl;
        }

        void visit_qualified_identifier(ast::qualified_identifier& identifier) override {
            if(identifier.initial_doublecolon) {
                _stm << "::";
            }
            bool already = false;
            for(auto id : identifier.names) {
                if(already) {
                    _stm << "::";
                }
                _stm << id.content;
                already = true;
            }
        }

        void visit_keyword_type_specifier(ast::keyword_type_specifier &identifier) override  {
            _stm << "<<kwtype:";
            if (identifier.is_unsigned) {
                _stm << "unsigned ";
            }
            _stm << identifier.keyword.content;
            if (identifier.is_long_long) {
                _stm << " long";
            }
            _stm << ">>";
        }

        void visit_array_type_specifier(ast::array_type_specifier &arr) override {
            arr.subtype->visit(*this);

            if(arr.lex_int)
                _stm << "[" << arr.lex_int->content << "]";
            else
                _stm << "[<<undef>>]";
        }

        void visit_pointer_type_specifier(ast::pointer_type_specifier &ptr) override {
            ptr.subtype->visit(*this);
            _stm << ptr.pointer_type.content;
        }

        void visit_const_type_specifier(ast::const_type_specifier &ct) override {
            _stm << "const ";
            ct.subtype->visit(*this);
        }

        void visit_callable_type_specifier(ast::callable_type_specifier &frt) override {
            if (frt.owner.has_value()) {
                frt.owner->visit(*this);
                _stm << "::";
            }
            if (frt.addresser.has_value()) _stm << frt.addresser->content;
            _stm << "(";
            for (size_t i = 0; i < frt.param_types.size(); ++i) {
                if (i > 0) _stm << ", ";
                frt.param_types[i]->visit(*this);
            }
            _stm << ")";
            if (frt.return_type) {
                _stm << " : ";
                frt.return_type->visit(*this);
            }
            if (!frt.throws_spec.empty()) {
                _stm << " throws(";
                for (size_t i = 0; i < frt.throws_spec.size(); ++i) {
                    if (i > 0) _stm << ", ";
                    frt.throws_spec[i]->visit(*this);
                }
                _stm << ")";
            }
        }

        void visit_visibility_decl(ast::visibility_decl& decl) override {
            prefix() << "visibility " << decl.scope.content << std::endl;
        }

        void visit_namespace_decl(ast::namespace_decl& decl) override {
            prefix() << "namespace ";
            if (decl.name) {
                visit_qualified_identifier(*decl.name);
            }
            _stm << std::endl;
            auto pf = prefix_inc();
            for(auto d : decl.declarations) {
                d->visit(*this);
            }
        }

        void visit_using_decl(ast::using_decl& decl) override {
            prefix() << "using ";
            if (decl.element_filter) {
                _stm << std::string{decl.element_filter->content} << " ";
            }
            if (decl.alias_name) {
                _stm << std::string{decl.alias_name->content} << " = ";
            }
            if (decl.qname) {
                visit_qualified_identifier(*decl.qname);
            }
            _stm << std::endl;
        }

        void visit_alias_decl(ast::alias_decl& decl) override {
            prefix();
            if (decl.is_template()) {
                _stm << "template<";
                bool first = true;
                for (auto& tp : decl.template_params) {
                    if (!first) _stm << ", ";
                    first = false;
                    _stm << std::string{tp->name.content};
                }
                _stm << "> ";
            }
            _stm << (decl.is_strong ? "typedef " : "alias ")
                 << std::string{decl.name.content} << " : ";
            if (decl.qname) {
                visit_qualified_identifier(*decl.qname);
            } else if (decl.type) {
                decl.type->visit(*this);
            }
            _stm << std::endl;
        }

        void visit_friend_decl(ast::friend_decl& decl) override {
            prefix() << "friend ";
            if (decl.element_filter) {
                _stm << std::string{decl.element_filter->content} << " ";
            }
            if (decl.qname) {
                visit_qualified_identifier(*decl.qname);
            }
            _stm << std::endl;
        }

        void visit_aggregate_decl(ast::aggregate_decl& decl) override {
            for (auto& ann : decl.annotations) {
                ann->visit(*this);
            }
            prefix() << decl.kw_aggregate_type.content << " " << decl.name.content << std::endl;
            auto pf = prefix_inc();
            for(auto d : decl.declarations) {
                d->visit(*this);
            }
        }

        void visit_annotation_def(ast::annotation_def& ann) override {
            prefix() << "@";
            if (ann.name) {
                for (size_t i = 0; i < ann.name->names.size(); ++i) {
                    if (i > 0) _stm << "::";
                    _stm << ann.name->names[i].content;
                }
            }
            if (ann.brace_init) {
                ann.brace_init->visit(*this);
            } else if (ann.has_parens) {
                _stm << "(";
                for (size_t i = 0; i < ann.args.size(); ++i) {
                    if (i > 0) _stm << ", ";
                    if (ann.args[i]) ann.args[i]->visit(*this);
                }
                _stm << ")";
            }
            _stm << std::endl;
        }

        void visit_annotation_init_expr(ast::annotation_init_expr& expr) override {
            if (expr.annotation) {
                expr.annotation->visit(*this);
            }
        }

        void visit_pack_expansion_expr(ast::pack_expansion_expr& expr) override {
            prefix() << "pack_expansion" << std::endl;
            if (expr.inner) {
                inc();
                expr.inner->visit(*this);
                dec();
            }
        }

        void visit_template_parameter(ast::template_parameter& param) override {
            if (param.kind_kw.has_value()) {
                prefix() << "template_param(type" << (param.is_pack ? "..." : "") << ") " << param.name.content << std::endl;
            } else {
                prefix() << "template_param(value) " << param.name.content << std::endl;
            }
        }

        void visit_template_arg(ast::template_arg& arg) override {
            if (arg.is_type()) {
                prefix() << "template_arg(type)" << std::endl;
            } else {
                prefix() << "template_arg(value)" << std::endl;
            }
        }

        void visit_enum_decl(ast::enum_decl& decl) override {
            prefix() << "enum " << decl.name.content;
            if (decl.base_name.has_value()) {
                _stm << " : " << *decl.base_name;
            }
            _stm << std::endl;
            auto pf = prefix_inc();
            for(auto& entry : decl.entries) {
                prefix() << entry->name.content;
                if (entry->literal_value.has_value()) {
                    _stm << " = <literal>";
                } else if (entry->ref_value.has_value()) {
                    _stm << " = " << entry->ref_value->content;
                }
                if (entry->is_default) {
                    _stm << " default";
                }
                _stm << ";" << std::endl;
            }
        }

        void visit_identified_type_specifier(ast::identified_type_specifier& type) override {
            type.name.visit(*this);
        }

        void visit_parameter_specifier(ast::parameter_spec& param) override {
            for (auto& ann : param.annotations) {
                if (ann) {
                    _stm << "@";
                    ann->visit(*this);
                    _stm << " ";
                }
            }
            visit_specifiers(param.specifiers);
            if(param.name) {
                _stm << param.name.value().content;
                if(param.is_varargs) _stm << "...";
                _stm << " : ";
            }
            param.type->visit(*this);
            if(param.default_expr) {
                _stm << " = ";
                param.default_expr->visit(*this);
            }
        }

        void visit_specifiers(const std::vector<lex::keyword>& specifiers) {
            bool already = false;
            for(auto spec : specifiers) {
                if(already)
                    _stm << ",";
                _stm << spec.content;
                already = true;
            }
            if(!specifiers.empty()) {
                _stm << " ";
            }
        }

        void visit_variable_decl(ast::variable_decl& var) override {
            for (auto& ann : var.annotations) {
                if (ann) {
                    prefix();
                    ann->visit(*this);
                    _stm << std::endl;
                }
            }
            prefix() << "variable ";
            visit_specifiers(var.specifiers);
            _stm << var.name.content << " : ";
            var.type->visit(*this);

            if (var.is_uniform_array_init) {
                _stm << "(";
                for (size_t i = 0; i < var.uniform_ctor_args.size(); ++i) {
                    if (i > 0) _stm << ", ";
                    if (var.uniform_ctor_args[i]) var.uniform_ctor_args[i]->visit(*this);
                }
                _stm << ")[";
                if (var.uniform_array_size) var.uniform_array_size->visit(*this);
                _stm << "]";
            } else if(var.init) {
                _stm << " = ";
                var.init->visit(*this);
            }

            _stm << ";" << std::endl;
        }

        void visit_function_decl(ast::function_decl& function) override {
            prefix() << "function ";
            visit_specifiers(function.specifiers);
            _stm << function.name.content << "(";

            if(!function.params.empty()) {
                visit_parameter_specifier(*function.params[0]);
                for(size_t n=1; n<function.params.size(); ++n) {
                    _stm << ", ";
                    visit_parameter_specifier(*function.params[n]);
                }
            }
            _stm << ")";

            if(function.has_named_return && function.return_var_name) {
                _stm << " " << function.return_var_name->content;
            }

            if(function.type) {
                _stm << " : ";
                function.type->visit(*this);
            }

            if(!function.member_inits.empty()) {
                _stm << " : ";
                bool first = true;
                for(auto& mi : function.member_inits) {
                    if(!first) _stm << ", ";
                    first = false;
                    _stm << mi.name.content << "(";
                    bool first_arg = true;
                    for(auto& arg : mi.args) {
                        if(!first_arg) _stm << ", ";
                        first_arg = false;
                        arg->visit(*this);
                    }
                    _stm << ")";
                }
            }

            if(function.content) {
                _stm << std::endl;
                function.content->visit(*this);
            } else {
                _stm << ";" << std::endl;
            }
        }

        virtual void visit_block_statement(ast::block_statement& block) override {
            prefix() << "{" << std::endl;
            {
                prefix_inc_holder inc = prefix_inc();
                for(auto& statement : block.statements) {
                    statement->visit(*this);
                }
            }
            prefix() << "}" << std::endl;
        }

        virtual void visit_return_statement(ast::return_statement& ret) override {
            prefix() << "return ";
            if(ret.expr) {
                ret.expr->visit(*this);
            }
            _stm << ";" << std::endl;
        }

        virtual void visit_break_statement(ast::break_statement& stmt) override {
            prefix() << "break;" << std::endl;
        }

        virtual void visit_continue_statement(ast::continue_statement& stmt) override {
            prefix() << "continue;" << std::endl;
        }

        virtual void visit_throw_statement(ast::throw_statement& stmt) override {
            prefix() << "throw ";
            if(stmt.expr) stmt.expr->visit(*this);
            _stm << ";" << std::endl;
        }

        virtual void visit_catch_clause(ast::catch_clause& clause) override {
            prefix() << "catch (";
            if(clause.is_const) _stm << "const ";
            _stm << std::string(clause.var_name.content) << " : ";
            if(clause.var_type) clause.var_type->visit(*this);
            _stm << ") " << std::endl;
            if(clause.body) {
                auto h = prefix_inc();
                clause.body->visit(*this);
            }
        }

        virtual void visit_try_catch_statement(ast::try_catch_statement& stmt) override {
            prefix() << "try " << std::endl;
            if(stmt.try_body) {
                auto h = prefix_inc();
                stmt.try_body->visit(*this);
            }
            for(auto& clause : stmt.catch_clauses) {
                clause->visit(*this);
            }
            if(stmt.finally_body) {
                prefix() << "finally " << std::endl;
                auto h = prefix_inc();
                stmt.finally_body->visit(*this);
            }
        }

        virtual void visit_if_else_statement(ast::if_else_statement& stmt) override {
            if(stmt.has_cond_var()) {
                prefix() << "if ( ";
                for(size_t i = 0; i < stmt.cond_var_decls.size(); ++i) {
                    if(i > 0) _stm << " ; ";
                    _stm << "var ";
                    stmt.cond_var_decls[i]->visit(*this);
                }
                if(stmt.test_expr) {
                    _stm << " ; ";
                    stmt.test_expr->visit(*this);
                }
                _stm << " ) " << std::endl;
            } else {
                prefix() << "if ( ";
                stmt.test_expr->visit(*this);
                _stm << " ) " << std::endl;
            }
            {
                auto pf = prefix_inc();
                stmt.then_stmt->visit(*this);
            }
            if(stmt.else_stmt) {
                prefix() << "else" << std::endl;
                auto pf = prefix_inc();
                stmt.else_stmt->visit(*this);
            } else {
                prefix() << "<<no-else>>" << std::endl;
            }
        }

        virtual void visit_while_statement(ast::while_statement& stmt) override {
            prefix() << "while ( ";
            stmt.test_expr->visit(*this);
            _stm << " ) " << std::endl;
            auto pf = prefix_inc();
            stmt.nested_stmt->visit(*this);
        }

        virtual void visit_switch_statement(ast::switch_statement& stmt) override {
            prefix() << "switch ( ";
            for(size_t i = 0; i < stmt.cond_var_decls.size(); ++i) {
                if(i > 0) _stm << " ; ";
                _stm << "var ";
                stmt.cond_var_decls[i]->visit(*this);
            }
            if(stmt.selector_expr) {
                if(stmt.has_cond_var()) _stm << " ; ";
                stmt.selector_expr->visit(*this);
            }
            _stm << " ) " << std::endl;
            auto pf = prefix_inc();
            stmt.body_stmt->visit(*this);
        }

        virtual void visit_case_statement(ast::case_statement& stmt) override {
            prefix() << "case ";
            if(stmt.binding_name) {
                _stm << std::string{stmt.binding_name->content} << " : ";
            }
            if(stmt.value_expr) {
                stmt.value_expr->visit(*this);
            } else if(stmt.type_spec) {
                stmt.type_spec->visit(*this);
            }
            _stm << " :" << std::endl;
            auto pf = prefix_inc();
            stmt.nested_stmt->visit(*this);
        }

        virtual void visit_default_statement(ast::default_statement& stmt) override {
            prefix() << "default :" << std::endl;
            auto pf = prefix_inc();
            stmt.nested_stmt->visit(*this);
        }

        virtual void visit_for_statement(ast::for_statement& stmt) override {
            prefix() << "for ( ";
            stmt.decl_expr->visit(*this);
            _stm << " , ";
            stmt.test_expr->visit(*this);
            _stm << " , ";
            stmt.step_expr->visit(*this);
            _stm << " ) " << std::endl;
            auto pf = prefix_inc();
            stmt.nested_stmt->visit(*this);
        }

        virtual void visit_foreach_statement(ast::foreach_statement& stmt) override {
            prefix() << "for ( ";
            stmt.decl_expr->visit(*this);
            _stm << " ) " << std::endl;
            auto pf = prefix_inc();
            stmt.nested_stmt->visit(*this);
        }

        virtual void visit_expression_statement(ast::expression_statement& stmt) override {
            prefix();
            if(stmt.expr) {
                stmt.expr->visit(*this);
            }
            _stm << ";" << std::endl;
        }

        virtual void visit_comma_expr(ast::expr_list_expr& list) override {
            if(list.size()==0) {
                _stm << "<<list-expr:empty>>";
            } else {
                if(list.expr(0)) {
                    list.expr(0)->visit(*this);
                } else {
                    _stm << "<<null>>";
                }
                for(size_t n=1; n<list.size(); ++n) {
                    _stm << ", ";
                    if(list.expr(n)) {
                        list.expr(n)->visit(*this);
                    } else {
                        _stm << "<<null>>";
                    }
                }
            }
        }

        virtual void visit_literal_expr(ast::literal_expr& lit) override {
            _stm << "<<literal:" << lit.literal->content << ">>";
        }

        void visit_binary_operator_expr(ast::binary_operator_expr& expr) override {
            if(expr.lexpr()) {
                expr.lexpr()->visit(*this);
            } else {
                _stm << "<<null>>";
            }
            _stm << " " << expr.op.content << " ";
            if(expr.rexpr()) {
                expr.rexpr()->visit(*this);
            } else {
                _stm << "<<null>>";
            }
        }

        void visit_conditional_expr(ast::conditional_expr& expr) override {
            // TODO
        }

        void visit_keyword_expr(ast::keyword_expr& expr) override {
            _stm << "<<keyword:" <<expr.keyword.content << ">>";
        }

        void visit_this_expr(ast::keyword_expr &) override {
            _stm << "<<kw:this>>";
        }

        void visit_expr_list_expr(ast::expr_list_expr& expr) override {
            if(expr.size()==0) {
                _stm << "<<list-expr:empty>>";
            } else {
                if(expr.expr(0)) {
                    expr.expr(0)->visit(*this);
                } else {
                    _stm << "<<null>>";
                }
                for(size_t n=1; n<expr.size(); ++n) {
                    _stm << ", ";
                    if(expr.expr(n)) {
                        expr.expr(n)->visit(*this);
                    } else {
                        _stm << "<<null>>";
                    }
                }
            }
        }

        void visit_cast_expr(ast::cast_expr& expr) override {
            _stm << "(cast:";
            if(expr.type) {
                expr.type->visit(*this);
            } else {
                _stm << "<<notype>>";
            }
            _stm << ":";
            if(expr.expr()) {
                expr.expr()->visit(*this);
            } else {
                _stm << "<<noexpr>>";
            }
            _stm << ")";
        }

        void visit_unary_prefix_expr(ast::unary_prefix_expr& expr) override {
            _stm << expr.op.content << " ";
            if(expr.expr()) {
                expr.expr()->visit(*this);
            }
        }

        void visit_unary_postfix_expr(ast::unary_postfix_expr& expr) override {

        }

        void visit_bracket_postifx_expr(ast::bracket_postifx_expr& expr) override {
            expr.lexpr()->visit(*this);
            _stm << "[";
            if(expr.rexpr()) {
                expr.rexpr()->visit(*this);
            }
            _stm << "]";
        }

        void visit_parenthesis_postifx_expr(ast::parenthesis_postifx_expr& expr) override {
            expr.lexpr()->visit(*this);
            _stm << "(";
            if(expr.rexpr()) {
                expr.rexpr()->visit(*this);
            }
            _stm << ")";
        }

        void visit_member_access_postfix_expr(ast::member_access_postfix_expr& expr) override {
            expr.expr()->visit(*this);
            _stm << expr.op.content;
            expr.ident_expr->visit(*this);
        }

        void visit_brace_postfix_expr(ast::brace_postfix_expr& expr) override {
            if (expr.callee) expr.callee->visit(*this);
            if (expr.is_array_type_form) _stm << "[]";
            _stm << "{";
            if (expr.brace_init) expr.brace_init->visit(*this);
            _stm << "}";
        }

        void visit_identifier_expr(ast::identifier_expr& expr) override {
            _stm << "<<identifier:";
            visit_qualified_identifier(expr.qident);
            _stm << ">>";
        }

        void visit_owner_type_specifier(ast::owner_type_specifier& spec) override {
            if (spec.subtype) spec.subtype->visit(*this);
            _stm << "!";
        }

        void visit_new_expr(ast::new_expr& expr) override {
            _stm << "new ";
            if (expr.type) expr.type->visit(*this);
            if (expr.is_uniform_array) {
                _stm << "(";
                for (size_t i = 0; i < expr.uniform_ctor_args.size(); ++i) {
                    if (i > 0) _stm << ", ";
                    if (expr.uniform_ctor_args[i]) expr.uniform_ctor_args[i]->visit(*this);
                }
                _stm << ")[";
                if (expr.array_size_expr) expr.array_size_expr->visit(*this);
                _stm << "]";
            } else if (expr.is_array) {
                _stm << "[";
                if (expr.array_size_expr) expr.array_size_expr->visit(*this);
                _stm << "]";
                if (expr.brace_init) expr.brace_init->visit(*this);
            } else {
                _stm << "(";
                for (size_t i = 0; i < expr.args.size(); ++i) {
                    if (i > 0) _stm << ", ";
                    if (expr.args[i]) expr.args[i]->visit(*this);
                }
                _stm << ")";
            }
        }

        void visit_delete_expr(ast::delete_expr& expr) override {
            _stm << "delete ";
            if (expr.expr()) expr.expr()->visit(*this);
        }

        void visit_brace_init_list(ast::brace_init_list& init) override {
            _stm << "{";
            for (size_t i = 0; i < init.elements.size(); ++i) {
                if (i > 0) _stm << ", ";
                if (init.elements[i]) init.elements[i]->visit(*this);
                // else: empty slot (default init) — nothing printed
            }
            _stm << "}";
        }

        void visit_designated_init_element(ast::designated_init_element& elem) override {
            _stm << ".";
            for (auto& q : elem.qualifier) {
                _stm << q.content << "::";
            }
            _stm << elem.member_name.content;
            if (elem.is_call_form) {
                _stm << "(";
                for (size_t i = 0; i < elem.args.size(); ++i) {
                    if (i > 0) _stm << ", ";
                    if (elem.args[i]) elem.args[i]->visit(*this);
                }
                _stm << ")";
            } else {
                _stm << " = ";
                if (elem.value) elem.value->visit(*this);
            }
        }

        void visit_lambda_capture(ast::lambda_capture& cap) override {
            if (cap.is_const) _stm << "const ";
            if (cap.is_reference) _stm << '&';
            if (cap.is_this) {
                _stm << "this";
            } else if (cap.name.has_value()) {
                _stm << cap.name->content;
            } else {
                _stm << "<<capture?>>";
            }
            if (cap.init_expr) {
                _stm << " = ";
                cap.init_expr->visit(*this);
            }
        }

        void visit_lambda_expression(ast::lambda_expression& lambda) override {
            if (lambda.is_const) _stm << "const ";
            if (lambda.has_capture_list) {
                _stm << '[';
                for (size_t i = 0; i < lambda.captures.size(); ++i) {
                    if (i > 0) _stm << ", ";
                    lambda.captures[i].visit(*this);
                }
                _stm << ']';
            }
            _stm << '(';
            for (size_t i = 0; i < lambda.params.size(); ++i) {
                if (i > 0) _stm << ", ";
                lambda.params[i]->visit(*this);
            }
            _stm << ')';
            if (lambda.return_type) {
                _stm << " : ";
                lambda.return_type->visit(*this);
            }
            if (lambda.body) {
                lambda.body->visit(*this);
            }
        }
};


} // k::parse::dump


#endif //KLANG_AST_HPP
