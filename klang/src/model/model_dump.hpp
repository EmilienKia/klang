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

#ifndef KLANG_UNIT_DUMP_HPP
#define KLANG_UNIT_DUMP_HPP

#include "model.hpp"
#include "expressions.hpp"
#include "model_visitor.hpp"
#include "type.hpp"

#include <typeinfo>
#include <variant>

namespace k::model::dump {


template<typename OSTM>
class unit_dump  : public default_model_visitor {
    OSTM& _stm;
    size_t off = 0;
public:

    unit_dump(OSTM& stm) : _stm(stm) {}

protected:
    void inc() { off++; }
    void dec() { off--; }

    OSTM& prefix() {
        for(size_t n=0; n<off; ++n) {
            _stm << '\t';
        }
        return _stm;
    }

    class prefix_inc;
    friend class prefix_inc_holder;

    class prefix_inc_holder {
        unit_dump* _dumper = nullptr;
    protected:
        prefix_inc_holder(unit_dump* visit) : _dumper(visit) { _dumper->inc(); }
        friend class unit_dump;
    public:
        prefix_inc_holder() = delete;
        prefix_inc_holder(const prefix_inc& other) = delete;
        prefix_inc_holder(prefix_inc&& other) : _dumper(other._visitor) { other._visitor = nullptr;}
        ~prefix_inc_holder() {
            if(_dumper != nullptr) {
                _dumper->dec();
                _dumper = nullptr;
            }
        }
    };

    prefix_inc_holder prefix_inc() {
        return prefix_inc_holder(this);
    }

public:
    void dump(unit& unit) {
        visit_unit(unit);
    }

    void visit_unit(unit& unit) override {
        prefix() << "model: " << unit.get_unit_name().to_string() << std::endl;
        for (const auto& imp : unit.get_imports()) {
            prefix() << "import " << imp.module_name.to_string();
            if (!imp.resolved_kdi_path.empty()) {
                _stm << " [" << imp.resolved_kdi_path << "]";
            }
            if (imp.used) _stm << " (used)";
            _stm << std::endl;
        }
        unit.get_root_namespace()->accept(*this);
    }

    void visit_namespace(ns& ns) override {
        prefix() << "namespace '" << ns.get_short_name() << "' ("
                 << ns.get_fq_name() << " / " << ns.get_mangled_name()
                 << ") {" << std::endl;
        {
            auto pf = prefix_inc();
            for(auto& child : ns.get_children()) {
                child->accept(*this);
            }
        }
        prefix() << "} // " << ns.get_short_name() << std::endl;
    }

    void visit_aggregate(aggregate& st) override {
        prefix() << "struct '" << st.get_short_name() << "' ("
                 << st.get_fq_name() << " / " << st.get_mangled_name()
                 << ") {" << std::endl;
        {
            auto pf = prefix_inc();
            for(auto& child : st.get_children()) {
                child->accept(*this);
            }
            // Dump constructors
            for(auto& ctor : st.constructors()) {
                ctor->accept(*this);
            }
            // Dump destructor if present
            if(auto dtor = st.get_destructor()) {
                dtor->accept(*this);
            }
        }
        prefix() << "} // " << st.get_short_name() << std::endl;
    }

    void visit_alias_definition(alias_definition& alias) override {
        prefix() << (alias.is_strong() ? "typedef '" : "alias '")
                 << alias.get_short_name() << "' (" << alias.get_fq_name() << ") : ";
        if (auto t = alias.get_target_type()) {
            _stm << t->to_string();
        } else if (auto e = alias.get_target_element()) {
            if (auto ne = std::dynamic_pointer_cast<named_element>(e)) {
                _stm << ne->get_fq_name();
            } else {
                _stm << alias.get_target_name().to_string();
            }
        } else {
            _stm << alias.get_target_name().to_string() << " (unresolved)";
        }
        _stm << ";" << std::endl;
    }

    void visit_enumeration(enumeration& en) override {
        prefix() << "enum '" << en.get_short_name() << "' ("
                 << en.get_fq_name() << " / " << en.get_mangled_name()
                 << ")";
        if (en.has_base()) {
            _stm << " : " << en.get_base()->get_short_name();
        }
        if (en.get_underlying_type()) {
            _stm << " [" << en.get_underlying_type()->to_string() << "]";
        }
        _stm << " {" << std::endl;
        {
            auto pf = prefix_inc();
            for (auto& entry : en.entries()) {
                prefix() << entry.name << " = " << entry.value;
                if (entry.is_default) _stm << " default";
                _stm << ";" << std::endl;
            }
        }
        prefix() << "} // " << en.get_short_name() << std::endl;
    }

    // -------------------------------------------------------------------------
    // Helper: print function signature prefix flags
    // -------------------------------------------------------------------------
    void dump_function_flags(function& func) {
        if(func.is_static())            _stm << "static ";
        if(func.is_member())            _stm << "member ";
        if(func.is_compiler_generated()) _stm << "[compiler-generated] ";
        if(func.is_redirected())         _stm << "[redirect -> " << func.get_redirect_target_name().to_string() << "] ";
    }

    // -------------------------------------------------------------------------
    // Helper: print the parameter list  "(name : type, ...)"
    // -------------------------------------------------------------------------
    void dump_parameter_list(function& func) {
        _stm << "(";
        // Include 'this' parameter if present
        if(auto this_p = func.get_this_parameter()) {
            _stm << "this : ";
            if(this_p->get_type()) {
                dump_type(*this_p->get_type());
            } else {
                _stm << "<untyped>";
            }
            if(!func.parameters().empty()) _stm << ", ";
        }
        for(size_t idx = 0; idx < func.parameters().size(); idx++) {
            if(idx != 0) _stm << ", ";
            auto param = func.parameters()[idx];
            _stm << param->get_short_name();
            if(param->is_varargs()) _stm << "...";
            _stm << " : ";
            if(param->get_type()) {
                dump_type(*param->get_type());
            } else {
                _stm << "<untyped>";
            }
        }
        _stm << ")";
    }

    void visit_function(function& func) override {
        prefix();
        dump_function_flags(func);
        _stm << "function '" << func.get_short_name() << "' ";
        dump_parameter_list(func);
        _stm << " : ";
        if(func.get_return_type()) {
            dump_type(*func.get_return_type());
        } else {
            _stm << "void";
        }
        _stm << " (" << func.get_fq_name() << " / " << func.get_mangled_name() << ")" << std::endl;
        if(func.get_block()) {
            func.get_block()->accept(*this);
        }
    }

    void visit_constructor(constructor& ctor) override {
        prefix();
        if(ctor.is_compiler_generated()) _stm << "[compiler-generated] ";
        _stm << "constructor ";
        dump_parameter_list(ctor);
        _stm << " (" << ctor.get_fq_name() << " / " << ctor.get_mangled_name() << ")" << std::endl;
        if(ctor.get_block()) {
            ctor.get_block()->accept(*this);
        }
    }

    void visit_destructor(destructor& dtor) override {
        prefix();
        if(dtor.is_compiler_generated()) _stm << "[compiler-generated] ";
        _stm << "destructor"
             << " (" << dtor.get_fq_name() << " / " << dtor.get_mangled_name() << ")" << std::endl;
        if(dtor.get_block()) {
            dtor.get_block()->accept(*this);
        }
    }

    void visit_parameter(parameter& param) override {
        visit_variable_definition(param, true);
        if (auto init_expr = param.get_default_expr()) {
            _stm << " = ";
            init_expr->accept(*this);
        }
        _stm << ", ";
    }

    void visit_member_variable_definition(member_variable_definition& var) override {
        visit_variable_definition(var);
        _stm << std::endl;
    }

    void visit_global_variable_definition(global_variable_definition& var) override {
        visit_variable_definition(var, true);
        _stm << std::endl;
    }

    void visit_variable_definition(k::model::variable_definition& var, bool full_name = false, bool inline_decl = false) {
        if(!inline_decl) {
            prefix();
        }
        _stm << "variable '" << var.get_short_name() << "' ";
        if(full_name) {
            _stm << "( " << var.get_fq_name() << " / " << var.get_mangled_name() << " )";
        }
        _stm << " : ";
        if(var.get_type()) {
            dump_type(*var.get_type());
        } else {
            _stm << "<untyped>";
        }
        if(auto init = var.get_init_expr()) {
            _stm << " = ";
            init->accept(*this);
        }
    }

    // =========================================================================
    // Type dump
    // =========================================================================

    void dump_type(k::model::type& type) {
        if(auto t = dynamic_cast<primitive_type*>(&type)) {
            dump_primitive_type(*t);
        } else if(auto t = dynamic_cast<unresolved_type*>(&type)) {
            dump_unresolved_type(*t);
        } else if(auto t = dynamic_cast<enum_type*>(&type)) {
            dump_enum_type(*t);
        } else if(auto t = dynamic_cast<struct_type*>(&type)) {
            dump_struct_type(*t);
        } else if(auto t = dynamic_cast<sized_array_type*>(&type)) {
            dump_sized_array_type(*t);
        } else if(auto t = dynamic_cast<array_type*>(&type)) {
            dump_array_type(*t);
        } else if(auto t = dynamic_cast<pointer_type*>(&type)) {
            dump_pointer_type(*t);
        } else if(auto t = dynamic_cast<reference_type*>(&type)) {
            dump_reference_type(*t);
        } else {
            _stm << "<<unknown-type:" << typeid(type).name() << ">>";
        }
    }

    /** Convenience: handles nullptr. */
    void dump_type_opt(const std::shared_ptr<k::model::type>& type) {
        if(type) {
            dump_type(*type);
        } else {
            _stm << "<untyped>";
        }
    }

    void dump_primitive_type(primitive_type& type) {
        _stm << type.to_string();
    }

    void dump_unresolved_type(unresolved_type& type) {
        _stm << "<<unresolved:" << type.type_id().to_string() << ">>";
    }

    void dump_struct_type(struct_type& type) {
        _stm << "struct:";
        if(auto st = type.get_struct()) {
            _stm << st->get_fq_name();
        } else {
            _stm << type.to_string();
        }
    }

    void dump_enum_type(enum_type& type) {
        _stm << "enum:";
        if(auto en = type.get_enumeration()) {
            _stm << en->get_fq_name();
        } else {
            _stm << type.to_string();
        }
    }

    void dump_pointer_type(pointer_type& type) {
        dump_type(*type.get_subtype());
        _stm << "*";
    }

    void dump_reference_type(reference_type& type) {
        dump_type(*type.get_subtype());
        _stm << "&";
    }

    void dump_array_type(array_type& type) {
        dump_type(*type.get_subtype());
        _stm << "[]";
    }

    void dump_sized_array_type(sized_array_type& type) {
        dump_type(*type.get_subtype());
        _stm << "[" << type.get_size() << "]";
    }

    // =========================================================================
    // Statements
    // =========================================================================

    void visit_statement(statement& stmt) override {
        prefix() << "<<unknown-stmt:" << typeid(stmt).name() << ">>" << std::endl;
    }

    void visit_variable_statement(variable_statement& stmt) override {
        visit_variable_definition(stmt);
        _stm << std::endl;
    }

    void visit_return_statement(return_statement& stmt) override {
        prefix() << "return ";
        if(auto expr = stmt.get_expression()) {
            expr->accept(*this);
        }
        _stm << ";" << std::endl;
    }

    void visit_break_statement(break_statement& stmt) override {
        prefix() << "break;" << std::endl;
    }

    void visit_continue_statement(continue_statement& stmt) override {
        prefix() << "continue;" << std::endl;
    }

    void visit_if_else_statement(if_else_statement& stmt) override {
        if(stmt.has_cond_var()) {
            prefix() << "if ( ";
            auto& vars = stmt.get_cond_vars();
            for(size_t i = 0; i < vars.size(); ++i) {
                if(i > 0) _stm << " ; ";
                _stm << "var ";
                vars[i]->accept(*this);
            }
            if(stmt.has_cond_var_with_test()) {
                _stm << " ; ";
                stmt.get_test_expr()->accept(*this);
            }
            _stm << " ) " << std::endl;
        } else {
            prefix() << "if ( ";
            if(auto test_expr = stmt.get_test_expr()) {
                test_expr->accept(*this);
            }
            _stm << " ) " << std::endl;
        }
        {
            auto pf = prefix_inc();
            stmt.get_then_stmt()->accept(*this);
        }
        if(auto else_stmt = stmt.get_else_stmt()) {
            prefix() << "else" << std::endl;
            auto pf = prefix_inc();
            else_stmt->accept(*this);
        }
    }

    void visit_while_statement(while_statement& stmt) override {
        prefix() << "while ( ";
        if(auto test_expr = stmt.get_test_expr()) {
            test_expr->accept(*this);
        }
        _stm << " ) " << std::endl;
        auto pf = prefix_inc();
        stmt.get_nested_stmt()->accept(*this);
    }

    void visit_switch_statement(switch_statement& stmt) override {
        prefix() << "switch ( ";
        auto& vars = stmt.get_cond_vars();
        for(size_t i = 0; i < vars.size(); ++i) {
            if(i > 0) _stm << " ; ";
            _stm << "var ";
            vars[i]->accept(*this);
        }
        if(auto sel = stmt.get_source_selector_expr()) {
            if(!vars.empty()) _stm << " ; ";
            sel->accept(*this);
        }
        _stm << " ) " << std::endl;
        auto pf = prefix_inc();
        stmt.get_body_stmt()->accept(*this);
    }

    void visit_case_statement(case_statement& stmt) override {
        prefix() << "case ";
        if(stmt.has_binding()) _stm << stmt.get_binding_name() << " : ";
        if(auto val = stmt.get_value_expr()) {
            val->accept(*this);
        } else if(auto label_type = stmt.get_label_type()) {
            _stm << label_type->to_string();
        }
        _stm << " :" << std::endl;
        auto pf = prefix_inc();
        stmt.get_nested_stmt()->accept(*this);
    }

    void visit_default_statement(default_statement& stmt) override {
        prefix() << "default :" << std::endl;
        auto pf = prefix_inc();
        stmt.get_nested_stmt()->accept(*this);
    }

    void visit_for_statement(for_statement& stmt) override {
        prefix() << "for ( ";
        if(auto& var = stmt.get_decl_stmt()) {
            visit_variable_definition(*var, true);
        }
        _stm << " ; ";
        if(auto test = stmt.get_test_expr()) {
            test->accept(*this);
        }
        _stm << " ; ";
        if(auto step = stmt.get_step_expr()) {
            step->accept(*this);
        }
        _stm << " ) " << std::endl;
        auto pf = prefix_inc();
        stmt.get_nested_stmt()->accept(*this);
    }

    void visit_foreach_statement(foreach_statement& stmt) override {
        prefix() << "for ( ";
        if(auto& var = stmt.get_loop_var()) {
            visit_variable_definition(*var, true);
        }
        _stm << " = ";
        if(auto& source = stmt.get_source_expr()) {
            source->accept(*this);
        }
        _stm << " ) " << std::endl;
        auto pf = prefix_inc();
        stmt.get_nested_stmt()->accept(*this);
    }

    void visit_block(block& blk) override {
        prefix() << "{" << std::endl;
        {
            auto pf = prefix_inc();
            for(auto& child : blk.get_statements()) {
                child->accept(*this);
            }
        }
        prefix() << "}" << std::endl;
    }

    void visit_expression_statement(expression_statement& stmt) override {
        prefix();
        if(auto expr = stmt.get_expression()) {
            expr->accept(*this);
        }
        _stm << ";" << std::endl;
    }

    // =========================================================================
    // Expressions — helpers
    // =========================================================================

    /** Append the resolved type of an expression as a suffix annotation. */
    void dump_expr_type(expression& expr) {
        _stm << " /*: ";
        dump_type_opt(expr.get_type());
        _stm << "*/";
    }

    // =========================================================================
    // Expressions
    // =========================================================================

    void visit_expression(expression& expr) override {
        _stm << "<<unknown-expr:" << typeid(expr).name() << ">>";
    }

    void visit_symbol_expression(symbol_expression& expr) override {
        if(expr.is_variable_def()) {
            auto var = expr.get_variable_def();
            _stm << "var:" << var->get_fq_name();
        } else if(expr.is_function()) {
            auto func = expr.get_function();
            _stm << "func:" << func->get_fq_name()
                 << "/" << func->get_mangled_name();
        } else if(expr.is_enum_entry()) {
            auto& target = expr.get_enum_entry();
            _stm << "enum:" << target.enum_def->get_fq_name()
                 << "::" << target.enum_def->entries()[target.entry_index].name;
        } else if(expr.is_annotation_type_rtti()) {
            auto& target = expr.get_annotation_type_rtti();
            _stm << "annotation_rtti:" << target.ann_type->get_fq_name();
        } else {
            // Not yet resolved: show the raw name
            _stm << "<<unresolved-symbol:" << expr.get_name().to_string() << ">>";
        }
        dump_expr_type(expr);
    }

    void visit_value_expression(value_expression& expr) override {
        if(expr.is_literal()) {
            _stm << expr.get_literal().content;
        } else {
            // Scalar value: render it via the variant
            std::visit([&](const auto& v) {
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, std::monostate>) {
                    _stm << "<<no-value>>";
                } else if constexpr (std::is_same_v<T, std::string>) {
                    _stm << "\"" << v << "\"";
                } else if constexpr (std::is_same_v<T, k::int128_t> || std::is_same_v<T, k::uint128_t>) {
                    _stm << k::int128_to_string(v);
                } else {
                    _stm << v;
                }
            }, expr.get_value());
        }
        dump_expr_type(expr);
    }

    void visit_constructor_invocation_expression(constructor_invocation_expression& expr) override {
        // Constructed symbol
        _stm << "ctor:";
        if(auto sym = expr.constructed_symbol()) {
            if(sym->is_variable_def()) {
                _stm << sym->get_variable_def()->get_fq_name();
            } else {
                _stm << sym->get_name().to_string();
            }
        } else {
            _stm << "<<no-target>>";
        }
        // Selected constructor
        if(auto ctor = expr.get_constructor()) {
            _stm << " [" << ctor->get_mangled_name() << "]";
        } else {
            _stm << " [<<unresolved-ctor>>]";
        }
        // Arguments
        _stm << "(";
        for(size_t i = 0; i < expr.arguments().size(); ++i) {
            if(i > 0) _stm << ", ";
            expr.arguments()[i]->accept(*this);
        }
        _stm << ")";
        dump_expr_type(expr);
    }

    void visit_temporary_construction_expression(temporary_construction_expression& expr) override {
        _stm << "tmp_ctor:";
        if(auto t = expr.constructed_type()) {
            _stm << t->to_string();
        } else {
            _stm << "<<no-type>>";
        }
        if(auto ctor = expr.get_constructor()) {
            _stm << " [" << ctor->get_mangled_name() << "]";
        }
        _stm << "(";
        for(size_t i = 0; i < expr.arguments().size(); ++i) {
            if(i > 0) _stm << ", ";
            expr.arguments()[i]->accept(*this);
        }
        _stm << ")";
        dump_expr_type(expr);
    }

    void visit_function_invocation_expression(function_invocation_expression& expr) override {
        // Callee
        if(auto callee = expr.callee_expr()) {
            // If callee is a resolved symbol_expression, show FQ + mangled
            if(auto sym = std::dynamic_pointer_cast<symbol_expression>(callee)) {
                if(sym->is_function()) {
                    auto func = sym->get_function();
                    _stm << "call:" << func->get_fq_name()
                         << "/" << func->get_mangled_name();
                } else {
                    callee->accept(*this);
                }
            } else {
                callee->accept(*this);
            }
        } else {
            _stm << "<<no-callee>>";
        }
        // Arguments
        _stm << "(";
        for(size_t i = 0; i < expr.arguments().size(); ++i) {
            if(i > 0) _stm << ", ";
            expr.arguments()[i]->accept(*this);
        }
        _stm << ")";
        dump_expr_type(expr);
    }

    void visit_cast_expression(cast_expression& expr) override {
        _stm << "(cast:";
        dump_type_opt(expr.get_cast_type());
        _stm << " : ";
        expr.sub_expr()->accept(*this);
        _stm << ")";
        dump_expr_type(expr);
    }

    void visit_load_value_expression(load_value_expression& expr) override {
        _stm << "[load:";
        expr.sub_expr()->accept(*this);
        _stm << "]";
        dump_expr_type(expr);
    }

    void visit_address_of_expression(address_of_expression& expr) override {
        _stm << "&(";
        expr.sub_expr()->accept(*this);
        _stm << ")";
        dump_expr_type(expr);
    }

    void visit_drain_expression(drain_expression& expr) override {
        _stm << "#(";
        expr.sub_expr()->accept(*this);
        _stm << ")";
        dump_expr_type(expr);
    }

    void visit_dereference_expression(dereference_expression& expr) override {
        _stm << "*(";
        expr.sub_expr()->accept(*this);
        _stm << ")";
        dump_expr_type(expr);
    }

    void visit_member_of_object_expression(member_of_object_expression& expr) override {
        expr.sub_expr()->accept(*this);
        _stm << ".";
        expr.symbol().accept(*this);
        dump_expr_type(expr);
    }

    void visit_member_of_pointer_expression(member_of_pointer_expression& expr) override {
        expr.sub_expr()->accept(*this);
        _stm << "->";
        expr.symbol().accept(*this);
        dump_expr_type(expr);
    }

    void visit_pm_expression(pm_expression& expr) override {
        expr.left()->accept(*this);
        _stm << (expr.is_arrow() ? "->*" : ".*");
        expr.right()->accept(*this);
        dump_expr_type(expr);
    }

    // --- Arithmetic binary ---------------------------------------------------

    void visit_addition_expression(addition_expression& expr) override {
        expr.left()->accept(*this);  _stm << " + ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_substraction_expression(substraction_expression& expr) override {
        expr.left()->accept(*this);  _stm << " - ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_multiplication_expression(multiplication_expression& expr) override {
        expr.left()->accept(*this);  _stm << " * ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_division_expression(division_expression& expr) override {
        expr.left()->accept(*this);  _stm << " / ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_modulo_expression(modulo_expression& expr) override {
        expr.left()->accept(*this);  _stm << " % ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_bitwise_and_expression(bitwise_and_expression& expr) override {
        expr.left()->accept(*this);  _stm << " & ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_bitwise_or_expression(bitwise_or_expression& expr) override {
        expr.left()->accept(*this);  _stm << " | ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_bitwise_xor_expression(bitwise_xor_expression& expr) override {
        expr.left()->accept(*this);  _stm << " ^ ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_left_shift_expression(left_shift_expression& expr) override {
        expr.left()->accept(*this);  _stm << " << "; expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_right_shift_expression(right_shift_expression& expr) override {
        expr.left()->accept(*this);  _stm << " >> "; expr.right()->accept(*this);
        dump_expr_type(expr);
    }

    // --- Assignation ---------------------------------------------------------

    void visit_simple_assignation_expression(simple_assignation_expression& expr) override {
        expr.left()->accept(*this);  _stm << " = ";   expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_addition_assignation_expression(additition_assignation_expression& expr) override {
        expr.left()->accept(*this);  _stm << " += ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_substraction_assignation_expression(substraction_assignation_expression& expr) override {
        expr.left()->accept(*this);  _stm << " -= ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_multiplication_assignation_expression(multiplication_assignation_expression& expr) override {
        expr.left()->accept(*this);  _stm << " *= ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_division_assignation_expression(division_assignation_expression& expr) override {
        expr.left()->accept(*this);  _stm << " /= ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_modulo_assignation_expression(modulo_assignation_expression& expr) override {
        expr.left()->accept(*this);  _stm << " %= ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_bitwise_and_assignation_expression(bitwise_and_assignation_expression& expr) override {
        expr.left()->accept(*this);  _stm << " &= ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_bitwise_or_assignation_expression(bitwise_or_assignation_expression& expr) override {
        expr.left()->accept(*this);  _stm << " |= ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_bitwise_xor_assignation_expression(bitwise_xor_assignation_expression& expr) override {
        expr.left()->accept(*this);  _stm << " ^= ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_left_shift_assignation_expression(left_shift_assignation_expression& expr) override {
        expr.left()->accept(*this);  _stm << " <<= "; expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_right_shift_assignation_expression(right_shift_assignation_expression& expr) override {
        expr.left()->accept(*this);  _stm << " >>= "; expr.right()->accept(*this);
        dump_expr_type(expr);
    }

    // --- Unary arithmetic ----------------------------------------------------

    void visit_unary_plus_expression(unary_plus_expression& expr) override {
        _stm << "+(";  expr.sub_expr()->accept(*this);  _stm << ")";
        dump_expr_type(expr);
    }
    void visit_unary_minus_expression(unary_minus_expression& expr) override {
        _stm << "-(";  expr.sub_expr()->accept(*this);  _stm << ")";
        dump_expr_type(expr);
    }
    void visit_bitwise_not_expression(bitwise_not_expression& expr) override {
        _stm << "~(";  expr.sub_expr()->accept(*this);  _stm << ")";
        dump_expr_type(expr);
    }
    void visit_prefix_increment_expression(prefix_increment_expression& expr) override {
        _stm << "++(";  expr.sub_expr()->accept(*this);  _stm << ")";
        dump_expr_type(expr);
    }
    void visit_prefix_decrement_expression(prefix_decrement_expression& expr) override {
        _stm << "--(";  expr.sub_expr()->accept(*this);  _stm << ")";
        dump_expr_type(expr);
    }
    void visit_postfix_increment_expression(postfix_increment_expression& expr) override {
        _stm << "(";  expr.sub_expr()->accept(*this);  _stm << ")++";
        dump_expr_type(expr);
    }
    void visit_postfix_decrement_expression(postfix_decrement_expression& expr) override {
        _stm << "(";  expr.sub_expr()->accept(*this);  _stm << ")--";
        dump_expr_type(expr);
    }

    // --- Logical -------------------------------------------------------------

    void visit_logical_and_expression(logical_and_expression& expr) override {
        expr.left()->accept(*this);  _stm << " && "; expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_logical_or_expression(logical_or_expression& expr) override {
        expr.left()->accept(*this);  _stm << " || "; expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_logical_not_expression(logical_not_expression& expr) override {
        _stm << "!(";  expr.sub_expr()->accept(*this);  _stm << ")";
        dump_expr_type(expr);
    }

    // --- Comparison ----------------------------------------------------------

    void visit_equal_expression(equal_expression& expr) override {
        expr.left()->accept(*this);  _stm << " == "; expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_different_expression(different_expression& expr) override {
        expr.left()->accept(*this);  _stm << " != "; expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_lesser_expression(lesser_expression& expr) override {
        expr.left()->accept(*this);  _stm << " < ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_greater_expression(greater_expression& expr) override {
        expr.left()->accept(*this);  _stm << " > ";  expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_lesser_equal_expression(lesser_equal_expression& expr) override {
        expr.left()->accept(*this);  _stm << " <= "; expr.right()->accept(*this);
        dump_expr_type(expr);
    }
    void visit_greater_equal_expression(greater_equal_expression& expr) override {
        expr.left()->accept(*this);  _stm << " >= "; expr.right()->accept(*this);
        dump_expr_type(expr);
    }

    // --- Spaceship -------------------------------------------------------------

    void visit_spaceship_expression(spaceship_expression& expr) override {
        expr.left()->accept(*this);  _stm << " <=> "; expr.right()->accept(*this);
        dump_expr_type(expr);
    }

    // --- Subscript -----------------------------------------------------------

    void visit_subscript_expression(subscript_expression& expr) override {
        expr.left()->accept(*this);
        _stm << "[";
        expr.right()->accept(*this);
        _stm << "]";
        dump_expr_type(expr);
    }
};

class readable_type_dump {
public:
    readable_type_dump() = delete;

    static std::string type_list_from_exprs(const std::vector<std::shared_ptr<expression>>& args) {
        std::string result;
        for(size_t i = 0; i < args.size(); ++i) {
            if(i > 0) result += ", ";
            if(args[i]->get_type()) {
                result += args[i]->get_type()->to_string();
            } else {
                result += "<untyped>";
            }
        }
        return result;
    }

    static std::string type_list_from_types(const std::vector<std::shared_ptr<type>>& types) {
        std::string result;
        for(size_t i = 0; i < types.size(); ++i) {
            if(i > 0) result += ", ";
            if(types[i]) {
                result += types[i]->to_string();
            } else {
                result += "<untyped>";
            }
        }
        return result;
    }

    static std::string type_list_from_params(const std::vector<std::shared_ptr<parameter>>& params) {
        std::string result;
        for(size_t i = 0; i < params.size(); ++i) {
            if(i > 0) result += ", ";
            if(params[i]->get_type()) {
                result += params[i]->get_type()->to_string();
            } else {
                result += "<untyped>";
            }
        }
        return result;
    }
};


} // namespace k::model::dump
#endif //KLANG_UNIT_DUMP_HPP
