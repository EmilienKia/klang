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

#include "model_visitor.hpp"

namespace k::model {

//
// Default element visitor
//

void default_model_visitor::visit_element(element &) {
}

void default_model_visitor::visit_unit(unit &unit) {
    visit_element(unit);
}

void default_model_visitor::visit_namespace(ns &ns) {
    visit_element(ns);
}

void default_model_visitor::visit_aggregate(aggregate &st) {
    visit_element(st);
}

void default_model_visitor::visit_structure(structure &st) {
    visit_aggregate(st);
}

void default_model_visitor::visit_klass(klass &kl) {
    visit_aggregate(kl);
}

void default_model_visitor::visit_interface(interface &iface) {
    visit_klass(iface);
}

void default_model_visitor::visit_annotation_type(annotation_type &ann) {
    visit_aggregate(ann);
}

void default_model_visitor::visit_enumeration(enumeration &en) {
    visit_element(en);
}

void default_model_visitor::visit_alias_definition(alias_definition &alias) {
    visit_element(alias);
}

void default_model_visitor::visit_union(union_type_def &un) {
    visit_element(un);
}

void default_model_visitor::visit_function(function &func) {
    visit_element(func);
}

void default_model_visitor::visit_constructor(constructor &ctor) {
    visit_function(ctor);
}

void default_model_visitor::visit_destructor(destructor &dtor) {
    visit_function(dtor);
}

void default_model_visitor::visit_static_constructor(static_constructor &sctor) {
    visit_function(sctor);
}

void default_model_visitor::visit_static_destructor(static_destructor &sdtor) {
    visit_function(sdtor);
}

void default_model_visitor::visit_global_tool_function(global_tool_function& func) {
    visit_function(func);
}

void default_model_visitor::visit_global_constructor_function(global_constructor_function& func) {
    visit_global_tool_function(func);
}

void default_model_visitor::visit_global_destructor_function(global_destructor_function& func) {
    visit_global_tool_function(func);
}

void default_model_visitor::visit_global_main_function(global_main_function& func) {
    visit_function(func);
}

void default_model_visitor::visit_parameter(parameter& param) {
    visit_element(param);
}

void default_model_visitor::visit_global_variable_definition(global_variable_definition &def) {
    visit_element(def);
}

void default_model_visitor::visit_member_variable_definition(member_variable_definition& def) {
    visit_element(def);
}

void default_model_visitor::visit_statement(statement &stmt) {
    visit_element(stmt);
}

void default_model_visitor::visit_block(block &stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_return_statement(return_statement &stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_break_statement(break_statement &stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_continue_statement(continue_statement &stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_throw_statement(throw_statement &stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_try_catch_statement(try_catch_statement &stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_catch_clause(catch_clause &stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_if_else_statement(if_else_statement &stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_while_statement(while_statement& stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_switch_statement(switch_statement& stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_case_statement(case_statement& stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_default_statement(default_statement& stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_for_statement(for_statement& stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_foreach_statement(foreach_statement& stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_expression_statement(expression_statement &stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_variable_statement(variable_statement &stmt) {
    visit_statement(stmt);
}

void default_model_visitor::visit_expression(expression &expr) {
    visit_element(expr);
}

void default_model_visitor::visit_value_expression(value_expression &expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_symbol_expression(symbol_expression &expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_constructor_invocation_expression(constructor_invocation_expression& expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_temporary_construction_expression(temporary_construction_expression& expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_new_expression(new_expression& expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_delete_expression(delete_expression& expr) {
    visit_unary_expression(expr);
}

void default_model_visitor::visit_callable_bind_expression(callable_bind_expression& expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_callable_invocation_expression(callable_invocation_expression& expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_lambda_expression(lambda_expression& expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_array_init_expression(array_init_expression& expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_designated_struct_init_expression(designated_struct_init_expression& expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_owner_move_expression(owner_move_expression& expr) {
    visit_unary_expression(expr);
}

void default_model_visitor::visit_unary_expression(unary_expression &expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_cast_expression(cast_expression &expr) {
    visit_unary_expression(expr);
}

void default_model_visitor::visit_conditional_expression(conditional_expression& expr) {
    visit_expression(expr);
}


void default_model_visitor::visit_binary_expression(binary_expression &expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_arithmetic_binary_expression(arithmetic_binary_expression &expr) {
    visit_binary_expression(expr);
}

void default_model_visitor::visit_addition_expression(addition_expression &expr) {
    visit_arithmetic_binary_expression(expr);
}

void default_model_visitor::visit_substraction_expression(substraction_expression &expr) {
    visit_arithmetic_binary_expression(expr);
}

void default_model_visitor::visit_multiplication_expression(multiplication_expression &expr) {
    visit_arithmetic_binary_expression(expr);
}

void default_model_visitor::visit_division_expression(division_expression &expr) {
    visit_arithmetic_binary_expression(expr);
}

void default_model_visitor::visit_modulo_expression(modulo_expression &expr) {
    visit_arithmetic_binary_expression(expr);
}

void default_model_visitor::visit_bitwise_and_expression(bitwise_and_expression &expr) {
    visit_arithmetic_binary_expression(expr);
}

void default_model_visitor::visit_bitwise_or_expression(bitwise_or_expression &expr) {
    visit_arithmetic_binary_expression(expr);
}

void default_model_visitor::visit_bitwise_xor_expression(bitwise_xor_expression &expr) {
    visit_arithmetic_binary_expression(expr);
}

void default_model_visitor::visit_left_shift_expression(left_shift_expression &expr) {
    visit_arithmetic_binary_expression(expr);
}

void default_model_visitor::visit_right_shift_expression(right_shift_expression &expr) {
    visit_arithmetic_binary_expression(expr);
}

void default_model_visitor::visit_assignation_expression(assignation_expression &expr) {
    visit_binary_expression(expr);
}

void default_model_visitor::visit_simple_assignation_expression(simple_assignation_expression &expr) {
    visit_assignation_expression(expr);
}

void default_model_visitor::visit_arithmetic_assignation_expression(arithmetic_assignation_expression& expr) {
    visit_assignation_expression(expr);
}

void default_model_visitor::visit_addition_assignation_expression(additition_assignation_expression &expr) {
    visit_arithmetic_assignation_expression(expr);
}

void default_model_visitor::visit_substraction_assignation_expression(substraction_assignation_expression &expr) {
    visit_arithmetic_assignation_expression(expr);
}

void default_model_visitor::visit_multiplication_assignation_expression(multiplication_assignation_expression &expr) {
    visit_arithmetic_assignation_expression(expr);
}

void default_model_visitor::visit_division_assignation_expression(division_assignation_expression &expr) {
    visit_arithmetic_assignation_expression(expr);
}

void default_model_visitor::visit_modulo_assignation_expression(modulo_assignation_expression &expr) {
    visit_arithmetic_assignation_expression(expr);
}

void default_model_visitor::visit_bitwise_and_assignation_expression(bitwise_and_assignation_expression &expr) {
    visit_arithmetic_assignation_expression(expr);
}

void default_model_visitor::visit_bitwise_or_assignation_expression(bitwise_or_assignation_expression &expr) {
    visit_arithmetic_assignation_expression(expr);
}

void default_model_visitor::visit_bitwise_xor_assignation_expression(bitwise_xor_assignation_expression &expr) {
    visit_arithmetic_assignation_expression(expr);
}

void default_model_visitor::visit_left_shift_assignation_expression(left_shift_assignation_expression &expr) {
    visit_arithmetic_assignation_expression(expr);
}

void default_model_visitor::visit_right_shift_assignation_expression(right_shift_assignation_expression &expr) {
    visit_arithmetic_assignation_expression(expr);
}

void default_model_visitor::visit_arithmetic_unary_expression(arithmetic_unary_expression &expr) {
    visit_unary_expression(expr);
}

void default_model_visitor::visit_unary_plus_expression(unary_plus_expression &expr) {
    visit_arithmetic_unary_expression(expr);
}

void default_model_visitor::visit_unary_minus_expression(unary_minus_expression &expr) {
    visit_arithmetic_unary_expression(expr);
}

void default_model_visitor::visit_bitwise_not_expression(bitwise_not_expression &expr) {
    visit_arithmetic_unary_expression(expr);
}

void default_model_visitor::visit_prefix_increment_expression(prefix_increment_expression &expr) {
    visit_arithmetic_unary_expression(expr);
}

void default_model_visitor::visit_prefix_decrement_expression(prefix_decrement_expression &expr) {
    visit_arithmetic_unary_expression(expr);
}

void default_model_visitor::visit_postfix_increment_expression(postfix_increment_expression &expr) {
    visit_arithmetic_unary_expression(expr);
}

void default_model_visitor::visit_postfix_decrement_expression(postfix_decrement_expression &expr) {
    visit_arithmetic_unary_expression(expr);
}

void default_model_visitor::visit_logical_binary_expression(logical_binary_expression &expr) {
    visit_binary_expression(expr);
}

void default_model_visitor::visit_logical_and_expression(logical_and_expression &expr) {
    visit_logical_binary_expression(expr);
}

void default_model_visitor::visit_logical_or_expression(logical_or_expression &expr) {
    visit_logical_binary_expression(expr);
}

void default_model_visitor::visit_logical_not_expression(logical_not_expression &expr) {
    visit_unary_expression(expr);
}

void default_model_visitor::visit_member_of_expression(member_of_expression& expr) {
    visit_unary_expression(expr);
    visit_symbol_expression(expr.symbol());
}

void default_model_visitor::visit_member_of_object_expression(member_of_object_expression& expr) {
    visit_member_of_expression(expr);
}

void default_model_visitor::visit_member_of_pointer_expression(member_of_pointer_expression& expr) {
    visit_member_of_expression(expr);
}

void default_model_visitor::visit_pm_expression(pm_expression& expr) {
    visit_binary_expression(expr);
}

void default_model_visitor::visit_load_value_expression(load_value_expression& expr) {
    visit_unary_expression(expr);
}

void default_model_visitor::visit_address_of_expression(address_of_expression &expr) {
    visit_unary_expression(expr);
}

void default_model_visitor::visit_drain_expression(drain_expression &expr) {
    visit_unary_expression(expr);
}

void default_model_visitor::visit_dereference_expression(dereference_expression &expr) {
    visit_unary_expression(expr);
}

void default_model_visitor::visit_comparison_expression(comparison_expression &expr) {
    visit_binary_expression(expr);
}

void default_model_visitor::visit_equal_expression(equal_expression &expr) {
    visit_comparison_expression(expr);
}

void default_model_visitor::visit_different_expression(different_expression &expr) {
    visit_comparison_expression(expr);
}

void default_model_visitor::visit_lesser_expression(lesser_expression &expr) {
    visit_comparison_expression(expr);
}

void default_model_visitor::visit_greater_expression(greater_expression &expr) {
    visit_comparison_expression(expr);
}

void default_model_visitor::visit_lesser_equal_expression(lesser_equal_expression &expr) {
    visit_comparison_expression(expr);
}

void default_model_visitor::visit_greater_equal_expression(greater_equal_expression &expr) {
    visit_comparison_expression(expr);
}

void default_model_visitor::visit_spaceship_expression(spaceship_expression &expr) {
    visit_binary_expression(expr);
}

void default_model_visitor::visit_subscript_expression(subscript_expression& expr) {
    visit_binary_expression(expr);
}

void default_model_visitor::visit_function_invocation_expression(function_invocation_expression &expr) {
    visit_expression(expr);
}

void default_model_visitor::visit_pack_expansion_expression(pack_expansion_expression &expr) {
    visit_expression(expr);
}



} // namespace k::model
