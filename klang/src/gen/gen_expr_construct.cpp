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
#include "resolvers.hpp"
#include "generators.hpp"
#include "gen_helpers.hpp"
#include "../model/expressions.hpp"
#include "../model/statements.hpp"
#include "../model/operators.hpp"
#include "../model/mangler.hpp"
#include "../model/imported.hpp"
#include "../model/template.hpp"
#include "../model/template_instantiator.hpp"
#include "../model/constant_evaluator.hpp"
#include "../parse/ast.hpp"
#include "../../../libkdi/src/kdi_aggregates.hpp"
#include "llvm/Support/raw_os_ostream.h"
#include <llvm/IR/Constants.h>
#include <llvm/IR/DataLayout.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/Intrinsics.h>
#include "../common/llvm_scope_exit.hpp"
#include <algorithm>
#include <exception>
#include <unordered_set>
#include "../errors.hpp"
namespace k::model::gen {
// constructor_invocation, temporary_construction

void type_reference_resolver::visit_constructor_invocation_expression(constructor_invocation_expression& expr) {
    // Accept arguments and apply any replacement expressions
    for(size_t i = 0; i < expr.arguments().size(); ++i) {
        _replacement_expr = nullptr;
        expr.arguments()[i]->accept(*this);
        if (_replacement_expr) {
            expr.assign_argument(i, _replacement_expr);
            _replacement_expr = nullptr;
        }
    }

    // This expression is always returning the reference to the constructed object
    // so type is set to the reference of the constructed symbol type.
    auto var_def = expr.constructed_symbol()->get_variable_def();
    if(!var_def) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F009), expr.first_lexeme(),
            "Internal error: constructor invocation expression does not refer to a variable definition; "
            "the constructed symbol must be a variable — this indicates a compiler bug");
    }
    expr.set_type(var_def->get_type()->get_reference());

    // Check if constructor is explicitly needed
    auto var_type = type::canonical(var_def->get_type());
    if (!var_type) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F00A), expr.first_lexeme(),
            "Internal error: constructor invocation refers to a variable '{}' with no type; "
            "the type must be resolved before constructor invocation can be typed",
            {var_def->get_fq_name()});
    }
    if (type::is_primitive(var_type)) {
        if (!expr.empty()) {
            auto cast = adapt_type(expr.argument(0), var_type);
            if (cast && cast != expr.argument(0)) {
                expr.assign_argument(0, cast);
            }
        }
    } else if (auto et = std::dynamic_pointer_cast<enum_type>(var_type)) {
        // Enum type construction:
        //   MonEnum(entree)   — enum entry by name (resolved relative to the enum)
        //   MonEnum(3)        — construction from numeric literal
        //   MonEnum           — default construction (uses default entry)
        auto en = et->get_enumeration();
        if (!en) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F017), expr.first_lexeme(),
                "Internal error: enum_type has no associated enumeration model object");
        }
        if (expr.empty()) {
            // Default construction: use the default entry value
            auto def_entry = en->get_default_entry();
            auto val = value_expression::from_value(static_cast<k::int128_t>(def_entry.value));
            val->set_type(et);
            expr.arguments({val});
        } else if (expr.size() == 1) {
            auto arg = expr.argument(0);
            // Check if the argument is an unresolved symbol (enum entry name)
            auto sym = std::dynamic_pointer_cast<symbol_expression>(arg);
            if (sym && !sym->is_resolved()) {
                // Try to resolve as an enum entry name.
                // The symbol may be a qualified name like Policy::RUNTIME — use only the
                // last component as the entry name.
                auto entry_name = sym->get_name().back();
                auto entry = en->get_entry_by_name(entry_name);
                if (entry.has_value()) {
                    auto val = value_expression::from_value(static_cast<k::int128_t>(entry->value));
                    val->set_type(et);
                    expr.assign_argument(0, val);
                } else {
                    throw_error(static_cast<unsigned int>(k::diag::operator_diag::ERR_OVERLOAD_ARG_TYPE_MISMATCH), expr.first_lexeme(),
                        "Enum '{}' has no entry named '{}'",
                        {en->get_short_name(), entry_name});
                }
            } else {
                // Argument is an already-resolved expression (e.g. numeric literal, variable, qualified enum entry)
                // Visit it to resolve types if needed
                arg->accept(*this);
                auto cast = adapt_type(expr.argument(0), et);
                if (cast && cast != expr.argument(0)) {
                    expr.assign_argument(0, cast);
                }
            }
        } else {
            throw_error(static_cast<unsigned int>(k::diag::operator_diag::ERR_OVERLOAD_RETURN_TYPE_MISMATCH), expr.first_lexeme(),
                "Enum constructor takes at most one argument, but {} were provided",
                {std::to_string(expr.size())});
        }
    } else if (type::is_owner(var_type)) {
        // Owner type member init: _buf(buf) — move the owner pointer.
        // Adapt the argument type if needed (e.g. ref<owner> → owner).
        if (!expr.empty()) {
            auto cast = adapt_type(expr.argument(0), var_type);
            if (cast && cast != expr.argument(0)) {
                expr.assign_argument(0, cast);
            }
        }
    } else if (type::is_drain(var_type)) {
        // Drain type init: adapt argument to drain type.
        if (!expr.empty()) {
            auto cast = adapt_type(expr.argument(0), var_type);
            if (cast && cast != expr.argument(0)) {
                expr.assign_argument(0, cast);
            }
        }
    } else if (type::is_reference(var_type) || type::is_link(var_type) || type::is_pointer(var_type) || type::is_view(var_type)) {
        // Indirection member init: e.g. _lock(lock)
        if (!expr.empty()) {
            if (!type::is_reference(var_type) || (expr.argument(0)->get_type() && type::is_reference(expr.argument(0)->get_type()))) {
                auto cast = adapt_type(expr.argument(0), var_type);
                if (cast && cast != expr.argument(0)) {
                    expr.assign_argument(0, cast);
                }
            }
        }
    } else if (auto ct = std::dynamic_pointer_cast<callable_type>(var_type)) {
        // Callable member init: e.g. _task(task)
        if (!expr.empty()) {
            auto cast = adapt_type(expr.argument(0), var_type);
            if (cast && cast != expr.argument(0)) {
                expr.assign_argument(0, cast);
            }
        }
    } else if (auto array = std::dynamic_pointer_cast<sized_array_type>(var_type)) {
        if (expr.empty() && array->get_size() != 0 && array->get_aggregate_leaf()) {
            auto default_init = array_init_expression::make_uniform_shared(var_def, {}, array->get_size());
            // Preserve the constructor's lexical context until the caller attaches the replacement.
            default_init->set_parent_expression(expr.shared_as<expression>());
            default_init->accept(*this);
            _replacement_expr = default_init;
        }
    } else if (auto st_type = std::dynamic_pointer_cast<struct_type>(var_type)) {
        auto st = st_type->get_struct();
        std::vector<std::shared_ptr<expression>> ctor_args = expr.arguments();

        // Union types: no constructors; default construction sets discriminant = 0.
        // The implementation_generator handles the actual code emission.
        if (!st) {
            if (ctor_args.size() > 1) {
                throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_NEW_CTOR_ARG_MISMATCH),
                    expr.first_lexeme(), "Union construction accepts at most one argument");
            }
            if (ctor_args.size() == 1) {
                auto source = ctor_args.front();
                auto source_type = unqualified_nominal_type(source->get_type());
                auto source_value_type = type::is_reference(source_type) || type::is_drain(source_type)
                    ? unqualified_nominal_type(source_type->get_subtype()) : source_type;
                if (same_union_declaration(source_value_type, st_type)) {
                    if (type::is_reference(source_type) && value_type_is_move_only(st_type)
                        && !std::dynamic_pointer_cast<temporary_construction_expression>(source)) {
                        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                            expr.first_lexeme(), "Union '{}' is not copyable: owned payloads require a drain",
                            {st_type->to_string()});
                    }
                } else {
                    auto definition = st_type->get_union();
                    std::shared_ptr<expression> adapted;
                    const union_alternative* chosen = nullptr;
                    cast_weight best_weight = CAST_IMPOSSIBLE;
                    const auto* exact_alternative = definition
                        ? find_union_alternative_for_argument(*definition, source_type) : nullptr;
                    if (definition) for (const auto* alternative : definition->all_alternatives_ptrs()) {
                        if (exact_alternative && alternative != exact_alternative) continue;
                        auto weight = compute_cast_weight(source, alternative->resolved_type);
                        if (weight == CAST_IMPOSSIBLE || weight >= best_weight) continue;
                        auto candidate = type::is_drain(source_type)
                            && type::is_sized_array(alternative->resolved_type)
                            && type::are_equal(source_value_type, alternative->resolved_type)
                            ? source : adapt_type(source, alternative->resolved_type);
                        if (candidate) { adapted = candidate; best_weight = weight; chosen = alternative; }
                    }
                    if (!adapted) {
                        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_NEW_CTOR_ARG_MISMATCH),
                            expr.first_lexeme(), "No union alternative in '{}' can be constructed from '{}'",
                            {st_type->to_string(), source_type ? source_type->to_string() : "?"});
                    }
                    // The adapted payload hides the reference source, so check the copy contract here.
                    if (auto load = std::dynamic_pointer_cast<load_value_expression>(adapted)) {
                        if (auto selected = load->get_value_constructor())
                            check_union_lifecycle_constructor_contract(*selected, expr.first_lexeme());
                    }
                    if (chosen && type::is_reference(source_type) && !type::is_drain(source_type)
                        && type::is_sized_array(type::canonical(type::remove_const(chosen->resolved_type)))
                        && type::are_equal(source_value_type, chosen->resolved_type)) {
                        check_union_payload_copy_contract(chosen->resolved_type,
                            type::is_const(source_type->get_subtype()), expr.first_lexeme());
                    }
                    ctor_args[0] = adapted;
                }
            }
            expr.set_constructor(nullptr);
            if (ctor_args.size() == 1 && ctor_args[0]
                && !std::dynamic_pointer_cast<temporary_construction_expression>(ctor_args[0])) {
                auto source = type::canonical(type::remove_const(ctor_args[0]->get_type()));
                const bool by_reference = type::is_reference(source) || type::is_drain(source);
                const bool moved = type::is_drain(source);
                const bool source_const = by_reference && type::is_const(source->get_subtype());
                if (by_reference) source = type::canonical(type::remove_const(source->get_subtype()));
                if (source && type::are_equal(source, st_type)) {
                    check_union_payload_copy_contract(st_type, source_const, expr.first_lexeme());
                    if (!moved && find_class_without_copy(st_type, _unit.get_root_namespace())) {
                        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                            expr.first_lexeme(),
                            "Type '{}' is not copyable: a copy requires a copy constructor{}",
                            {st_type->to_string(), class_copy_opt_in_advice(st_type, _unit.get_root_namespace())});
                    }
                }
            }
            if (ctor_args.size() == 1 && ctor_args[0] &&
                (type::is_reference(ctor_args[0]->get_type()) || type::is_drain(ctor_args[0]->get_type()))) {
                auto arg_type = type::canonical(type::remove_const(ctor_args[0]->get_type()->get_subtype()));
                if (type::is_drain(arg_type)) {
                    arg_type = type::canonical(type::remove_const(arg_type->get_subtype()));
                }
                auto arg_struct = std::dynamic_pointer_cast<struct_type>(arg_type);
                auto union_def = find_union_by_struct_type(_unit.get_root_namespace(), st_type);
                if (union_def && ((arg_struct && arg_struct->get_struct())
                                  || type::is_owner(arg_type) || type::is_sized_array(arg_type))) {
                    for (const auto* alt : union_def->all_alternatives_ptrs()) {
                        if (alt && alt->resolved_type &&
                            type::are_equal(type::canonical(type::remove_const(alt->resolved_type)), arg_type)) {
                            if (type::is_sized_array(arg_type)) {
                                const bool source_const = type::is_const(ctor_args[0]->get_type()->get_subtype());
                                check_union_payload_copy_contract(arg_type, source_const, expr.first_lexeme());
                                break;
                            }
                            ctor_args[0] = adapt_type(ctor_args[0], alt->resolved_type);
                            if (auto load = std::dynamic_pointer_cast<load_value_expression>(ctor_args[0])) {
                                if (auto selected = load->get_value_constructor())
                                    check_union_lifecycle_constructor_contract(*selected, expr.first_lexeme());
                            }
                            break;
                        }
                    }
                }
            }
            expr.arguments(ctor_args);
            return;
        }

        ctor_args = bind_inner_constructor_arguments(st, std::move(ctor_args), expr);
        expr.arguments(ctor_args);

        // ── Direct struct copy: if single arg has the same struct type (by value or by ref),
        //    allow direct aggregate copy without a constructor.
        if (ctor_args.size() == 1) {
            auto arg_type = ctor_args[0]->get_type();
            // Aliases are nominal only: a copy from an alias of the same struct
            // is still a direct struct copy.
            auto arg_type_nc = type::canonical(type::remove_const(arg_type));
            bool is_direct_copy = false;
            bool is_lvalue_copy = false; // source is a ref<struct> (lvalue)
            // Check bare struct type (rvalue from function return or temporary)
            if (type::are_equal(arg_type_nc, st_type)) {
                is_direct_copy = true;
            }
            // Check ref<struct> (lvalue variable)
            if (!is_direct_copy && type::is_reference(arg_type_nc)) {
                auto ref_sub = type::canonical(type::remove_const(std::dynamic_pointer_cast<reference_type>(arg_type_nc)->get_subtype()));
                if (type::are_equal(ref_sub, st_type)) {
                    is_direct_copy = true;
                    // Constructed prvalues are addressable ref<T> expressions,
                    // not lvalues requiring a copy constructor.
                    is_lvalue_copy = !std::dynamic_pointer_cast<temporary_construction_expression>(ctor_args[0]);
                }
            }
            if (is_direct_copy) {
                // For lvalue copies: reject non-trivial structs that have no copy constructor.
                if (is_lvalue_copy && st) {
                    auto copy_ctor = st->get_copy_constructor();
                    if (copy_constructors_require_binding_checks(*st)) {
                        auto [selected, adapted] = get_best_matching_constructor(
                            copy_constructors_of(*st), ctor_args, true, expr.first_lexeme());
                        check_constructor_visibility(*selected, expr);
                        check_call_contract(*selected, expr.first_lexeme(),
                                            dynamic_cast<const element*>(var_def.get()));
                        expr.set_constructor(selected);
                        expr.arguments(adapted);
                        return;
                    }
                    if (!std::dynamic_pointer_cast<temporary_construction_expression>(ctor_args[0])
                        && scalar_union_wrapper(st, _unit.get_root_namespace())) {
                        check_union_payload_copy_contract(st_type,
                            type::is_const(arg_type_nc->get_subtype()), expr.first_lexeme());
                    }
                    bool has_cc = copy_ctor != nullptr;
                    // A constructor-call initializer is a prvalue: it is moved into the variable.
                    const bool is_prvalue_init = std::dynamic_pointer_cast<temporary_construction_expression>(ctor_args[0]) != nullptr;
                    // Check for a resource-referencing field (owner/pointer/link/view,
                    // recursively through nested struct members) — such a field makes
                    // shallow copy unsafe even without a direct owner-typed field.
                    if (!has_cc && !is_prvalue_init
                        && (aggregate_type_has_resource_field(st_type)
                            || find_class_without_copy(st_type, _unit.get_root_namespace()))) {
                        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                            expr.first_lexeme(),
                            "Type '{}' is not copyable: variable initialisation from a lvalue requires a copy constructor{}",
                            {st_type->to_string(), class_copy_opt_in_advice(st_type, _unit.get_root_namespace())});
                    }
                }
                // Direct copy: null constructor signals aggregate store in impl_gen
                expr.set_constructor(nullptr);
                expr.arguments(ctor_args);
                return;
            }
        }

        auto [best_constructor, adapted_args] = get_best_matching_constructor(
            st->constructors(), ctor_args, false, expr.get_interest_lexeme(), true);
        if (!best_constructor) {
            throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_INVOKE_MEMBER_NO_MATCH), expr.get_interest_lexeme(),
                "No matching constructor found for member initialisation of type '{}': "
                "none of the available constructors can be called with the provided arguments",
                {st_type->to_string()});
        }
        // Cannot instantiate an abstract class directly.
        // Skip this check for synthetic base sub-object fields (e.g. __base_X__ / __vbase_X__)
        // which are compiler-generated during base class construction.
        if (st->is_abstract()) {
            auto var_name = var_def->get_short_name();
            bool is_subobject_init = (var_name.rfind("__base_", 0) == 0)
                                  || (var_name.rfind("__vbase_", 0) == 0);
            if (!is_subobject_init) {
                throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_MEMBER_FUNC_NO_MATCH), expr.get_interest_lexeme(),
                    "Cannot instantiate abstract class '{}'; abstract classes cannot be directly instantiated",
                    {st->get_short_name()});
            }
        }
        // Check constructor visibility
        check_constructor_visibility(*best_constructor, expr);
        // Check exception contract for throwing constructors
        check_call_contract(*best_constructor, expr.first_lexeme(),
                            dynamic_cast<const element*>(var_def.get()));
        expr.set_constructor(best_constructor);
        expr.arguments(adapted_args);
    }
}

//
// Temporary construction expression (type_reference_resolver)
//
void type_reference_resolver::visit_temporary_construction_expression(temporary_construction_expression& expr) {
    // Step 1: Resolve all argument expressions
    for (size_t i = 0; i < expr.arguments().size(); ++i) {
        _replacement_expr = nullptr;
        expr.arguments()[i]->accept(*this);
        if (_replacement_expr) {
            expr.assign_argument(i, _replacement_expr);
            _replacement_expr = nullptr;
        }
    }

    // Handle primitive type materialization (rvalue-to-reference binding via adapt_type).
    // When adapt_type creates a temporary_construction_expression for a primitive (e.g. int),
    // no constructor resolution is needed — just confirm the ref<T> result type.
    if (auto prim_type = std::dynamic_pointer_cast<primitive_type>(expr.constructed_type())) {
        // Result type is ref<primitive>: the alloca will be used as a reference.
        expr.set_type(prim_type->get_reference());
        if (!expr.empty() && expr.argument(0) && expr.argument(0)->is_constant()) {
            expr.set_constant_value(expr.argument(0)->get_constant_value());
        }
        return;
    }

    auto st_type = std::dynamic_pointer_cast<struct_type>(expr.constructed_type());
    if (!st_type) {
        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_NEW_EXPECT_STRUCT_OR_PRIM), expr.first_lexeme(),
            "Temporary construction expression requires a struct type, but '{}' was provided",
            {expr.constructed_type() ? expr.constructed_type()->to_string() : "?"});
    }

    // Union temporary construction (struct_type with no owning aggregate):
    // allow U() and U(x) where x matches one alternative.
    if (!st_type->get_struct()) {
        expr._union_alternative_index.reset();
        if (expr.empty()) {
            expr.set_type(st_type->get_reference());
            return;
        }
        if (expr.size() != 1) {
            throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_NEW_CTOR_ARG_MISMATCH), expr.first_lexeme(),
                "Union temporary construction of '{}' accepts at most one argument, but {} were provided",
                {st_type->to_string(), std::to_string(expr.size())});
        }

        auto union_def = find_union_by_struct_type(_unit.get_root_namespace(), st_type);
        if (!union_def) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F02C), expr.first_lexeme(),
                "Internal error: union temporary '{}' has no union definition metadata",
                {st_type->to_string()});
        }

        auto src = expr.argument(0);
        auto source_type = unqualified_nominal_type(src->get_type());
        auto source_value_type = type::is_reference(source_type) || type::is_drain(source_type)
            ? unqualified_nominal_type(source_type->get_subtype()) : source_type;
        if (same_union_declaration(source_value_type, st_type)) {
            if (!std::dynamic_pointer_cast<temporary_construction_expression>(src)) {
                if (type::is_reference(source_type) && value_type_is_move_only(st_type)) {
                    throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                        expr.first_lexeme(), "Union '{}' is not copyable: owned payloads require a drain",
                        {st_type->to_string()});
                }
                auto source = type::canonical(type::remove_const(src->get_type()));
                const bool source_const = (type::is_reference(source) || type::is_drain(source))
                    && type::is_const(source->get_subtype());
                check_union_payload_copy_contract(st_type, source_const, expr.first_lexeme());
                if (!type::is_drain(source) && find_class_without_copy(st_type, _unit.get_root_namespace())) {
                    throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                        expr.first_lexeme(),
                        "Type '{}' is not copyable: a copy requires a copy constructor{}",
                        {st_type->to_string(), class_copy_opt_in_advice(st_type, _unit.get_root_namespace())});
                }
            }
            expr.set_type(st_type->get_reference());
            return;
        }
        const union_alternative* matched_alt = nullptr;
        std::vector<std::pair<cast_weight, const union_alternative*>> alternatives;
        const auto* exact_alternative = find_union_alternative_for_argument(*union_def, source_type);
        for (const auto* alt : union_def->all_alternatives_ptrs()) {
            if (!alt || !alt->resolved_type) continue;
            if (exact_alternative && alt != exact_alternative) continue;
            auto w = compute_cast_weight(src, alt->resolved_type);
            if (w == CAST_IMPOSSIBLE) continue;
            alternatives.emplace_back(w, alt);
        }
        std::stable_sort(alternatives.begin(), alternatives.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
        std::shared_ptr<expression> best_expr;
        for (const auto& [weight, alt] : alternatives) {
            auto candidate = weight == CAST_NONE ? src : adapt_type(src, alt->resolved_type);
            if (candidate) {
                if (auto load = std::dynamic_pointer_cast<load_value_expression>(candidate)) {
                    if (auto selected = load->get_value_constructor())
                        check_union_lifecycle_constructor_contract(*selected, expr.first_lexeme());
                }
                best_expr = std::move(candidate);
                matched_alt = alt;
                break;
            }
        }
        if (!best_expr) {
            throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_NEW_CTOR_ARG_MISMATCH), expr.first_lexeme(),
                "No union alternative in '{}' can be constructed from argument type '{}'",
                {st_type->to_string(), src && src->get_type() ? src->get_type()->to_string() : "?"});
        }

        if (best_expr != src) {
            expr.assign_argument(0, best_expr);
        }
        if (type::is_sized_array(type::canonical(type::remove_const(matched_alt->resolved_type)))) {
            auto source = type::canonical(type::remove_const(src->get_type()));
            const bool source_const = (type::is_reference(source) || type::is_drain(source))
                && type::is_const(source->get_subtype());
            check_union_payload_copy_contract(matched_alt->resolved_type, source_const, expr.first_lexeme());
        }
        expr._union_alternative_index = matched_alt->index;
        expr.set_type(st_type->get_reference());
        if (matched_alt && best_expr->is_constant()) {
            auto res = constant_evaluator::eval_union_init(
                union_def, matched_alt->name, best_expr->get_constant_value());
            if (res) {
                expr.set_constant_value(*res);
            }
        }
        return;
    }

    auto st = st_type->get_struct();

    // Check not abstract
    if (st->is_abstract()) {
        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_MEMBER_FUNC_NO_MATCH), expr.first_lexeme(),
            "Cannot instantiate abstract class '{}' as a temporary; abstract classes cannot be directly instantiated",
            {st->get_short_name()});
    }

    // Step 2: Resolve constructor
    auto constructors = st->constructors();
    if (constructors.empty() && expr.empty()) {
        // No constructors and no arguments: zero-init (default construction)
        expr.set_type(st_type->get_reference());
        if (!st->is_class()) {
            auto res = constant_evaluator::eval_struct_init(st, {});
            if (res) expr.set_constant_value(*res);
        }
        return;
    }

    if (expr.size() == 1) {
        auto arg_type = expr.argument(0)->get_type();
        auto arg_type_nc = type::canonical(type::remove_const(arg_type));
        bool is_direct_copy = false;
        if (type::are_equal(arg_type_nc, st_type)) {
            is_direct_copy = true;
        } else if (type::is_reference(arg_type_nc)) {
            auto ref_sub = type::canonical(type::remove_const(std::dynamic_pointer_cast<reference_type>(arg_type_nc)->get_subtype()));
            if (type::are_equal(ref_sub, st_type)) {
                is_direct_copy = true;
            }
        }
        if (is_direct_copy) {
            if (type::is_reference(arg_type) &&
                !std::dynamic_pointer_cast<temporary_construction_expression>(expr.argument(0))) {
                if (find_class_without_copy(st_type, _unit.get_root_namespace())) {
                    throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                        expr.first_lexeme(),
                        "Type '{}' is not copyable: a copy requires a copy constructor{}",
                        {st_type->to_string(), class_copy_opt_in_advice(st_type, _unit.get_root_namespace())});
                }
                auto copy_ctor = st->get_copy_constructor();
                if (copy_constructors_require_binding_checks(*st)) {
                    auto [selected, adapted] = get_best_matching_constructor(
                        copy_constructors_of(*st), expr.arguments(), true, expr.first_lexeme());
                    check_constructor_visibility(*selected, expr);
                    check_call_contract(*selected, expr.first_lexeme(), &expr);
                    expr.set_constructor(selected);
                    expr.assign_arguments(adapted);
                    expr.set_type(st_type->get_reference());
                    return;
                }
                if (scalar_union_wrapper(st, _unit.get_root_namespace())) {
                    check_union_payload_copy_contract(st_type,
                        type::is_const(arg_type_nc->get_subtype()), expr.first_lexeme());
                }
            }
            expr.set_constructor(nullptr);
            expr.set_type(st_type->get_reference());
            if (!st->is_class() && expr.argument(0) && expr.argument(0)->is_constant()) {
                expr.set_constant_value(expr.argument(0)->get_constant_value());
            }
            return;
        }
    }

    if (constructors.empty()) {
        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_NEW_CTOR_ARG_MISMATCH), expr.first_lexeme(),
            "Struct '{}' has no constructors, but {} arguments were provided for temporary construction",
            {st->get_short_name(), std::to_string(expr.size())});
    }

    auto bound_arguments = bind_inner_constructor_arguments(st, expr.arguments(), expr);
    auto [best_constructor, adapted_args] = get_best_matching_constructor(
        constructors, bound_arguments, false, expr.first_lexeme(), true);
    if (!best_constructor) {
        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_NEW_CTOR_ARG_MISMATCH), expr.first_lexeme(),
            "No matching constructor found for temporary construction of '{}' with {} argument(s)",
            {st->get_short_name(), std::to_string(expr.size())});
    }

    check_constructor_visibility(*best_constructor, expr);
    // Check exception contract for throwing constructors
    check_call_contract(*best_constructor, expr.first_lexeme(), &expr);
    expr.set_constructor(best_constructor);
    expr.assign_arguments(adapted_args);
    // The temporary is an alloca → its type is a reference to the struct
    expr.set_type(st_type->get_reference());
}

/**
 * Generate LLVM IR for a constructor invocation expression.
 *
 * Steps:
 *   1. Evaluate all argument expressions.
 *   2. Determine the constructor's LLVM function.
 *   3. Allocate the target struct on the stack (or use provided destination).
 *   4. Call the constructor with 'this' pointer + adapted arguments.
 *   5. For inner classes: pass __parent__ pointer as first constructor arg.
 *   6. Handle copy-construction (direct aggregate copy if no constructor).
 */
void implementation_generator::visit_constructor_invocation_expression(constructor_invocation_expression& expr) {
    // Step 1: Evaluate all argument expressions
    auto var_def = expr.constructed_symbol()->get_variable_def();
    if (!var_def) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F02C), expr.first_lexeme(),
            "Internal error: constructor invocation expression does not refer to a variable definition; "
            "this indicates a compiler bug — the constructed symbol must be a variable");
    }
    const int uncaught = std::uncaught_exceptions();
    // The base-object constructor relies on the complete-object constructor having
    // built the shared virtual bases first.
    if (current_variant() == ctor_variant_mode::base_object
        && var_def->get_short_name().rfind("__vbase_", 0) == 0) {
        _value = nullptr;
        return;
    }
    auto mark_member_constructed = k::make_scope_exit([&]() {
        if (std::uncaught_exceptions() != uncaught) return;
        auto flag = _constructor_member_dtor_flags.find(var_def);
        if (flag == _constructor_member_dtor_flags.end()) return;
        _builder->CreateStore(_builder->getTrue(), flag->second);
        if (std::find(_constructor_initialized_members.begin(),
                      _constructor_initialized_members.end(), var_def)
            == _constructor_initialized_members.end()) {
            _constructor_initialized_members.push_back(var_def);
        }
    });

    // Aliases have no representation of their own: construct on the canonical type.
    auto var_type = type::canonical(var_def->get_type());

    llvm::Value* object_ref = nullptr;
    _value = nullptr;
    expr.constructed_symbol()->accept(*this);
    object_ref = _value;
    _value = nullptr;

    if(!object_ref) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F02D), expr.first_lexeme(),
            "Internal error: failed to obtain an LLVM reference for the object being constructed ('{}'); "
            "the variable must have been allocated before constructor code generation",
            {var_def->get_fq_name()});
    }

    if (auto prim_type = std::dynamic_pointer_cast<primitive_type>(var_type)) {
        llvm::Value* value = nullptr;
        if (!expr.empty()) {
            auto first_arg = expr.argument(0);
            if (auto value_expr = std::dynamic_pointer_cast<value_expression>(first_arg)) {
                if (!std::dynamic_pointer_cast<global_variable_definition>(value_expr)) {
                    llvm::Constant* constant = _context->get_llvm_constant_from_value_expression(*value_expr);
                    if (constant == nullptr) {
                        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F02E), expr.first_lexeme(),
                            "Internal error: failed to generate an LLVM constant from a literal value expression "
                            "during primitive constructor invocation for variable '{}'; "
                            "this indicates a compiler bug",
                            {var_def->get_fq_name()});
                    } else {
                        value = constant;
                    }
                }
            }
            if (value == nullptr) {
                _value = nullptr;
                first_arg->accept(*this);
                if (!_value) {
                    throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F02F), expr.first_lexeme(),
                        "Internal error: failed to generate an LLVM value for the initialisation argument "
                        "of variable '{}'; the argument expression produced no result",
                        {var_def->get_fq_name()});
                } else {
                    value = _value;
                }
            }
        }
        if (value != nullptr) {
            _builder->CreateStore(value, object_ref);
        }
    } else if (auto et = std::dynamic_pointer_cast<enum_type>(var_type)) {
        // Enum type: treat like a primitive — store the integer value.
        llvm::Value* value = nullptr;
        if (!expr.empty()) {
            auto first_arg = expr.argument(0);
            _value = nullptr;
            first_arg->accept(*this);
            if (!_value) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F054), expr.first_lexeme(),
                    "Internal error: failed to generate an LLVM value for enum initialisation "
                    "of variable '{}'; the argument expression produced no result",
                    {var_def->get_fq_name()});
            }
            value = _value;
        } else {
            // Default construction: use default value initializer
            value = et->generate_default_value_initializer();
        }
        if (value != nullptr) {
            _builder->CreateStore(value, object_ref);
        }
    } else if (auto st_type = std::dynamic_pointer_cast<struct_type>(var_type)) {
        auto st = st_type->get_struct();
        auto function = expr.get_constructor();

        // ── Union type (struct_type with no aggregate): zero-init ──
        if (!st) {
            // Union construction
            auto* llvm_struct_ty = _context->get_llvm_type(st_type);
            if (!llvm_struct_ty) {
                _value = object_ref;
                return;
            }

            if (expr.empty()) {
                // Default construction: zero-initialize the entire struct (discriminant=0, storage=0)
                auto* zero_val = llvm::ConstantAggregateZero::get(llvm_struct_ty);
                _builder->CreateStore(zero_val, object_ref);
            } else {
                bool is_union_copy = false;
                auto arg_type = expr.argument(0)->get_type();
                auto arg_type_nc = unqualified_nominal_type(arg_type);
                if (type::is_reference(arg_type_nc) || type::is_drain(arg_type_nc)) {
                    arg_type_nc = unqualified_nominal_type(arg_type_nc->get_subtype());
                }
                if (same_union_declaration(arg_type_nc, st_type)) {
                    is_union_copy = true;
                }

                if (is_union_copy) {
                    // Direct union copy / move: copy { discriminant, storage } from source union
                    _value = nullptr;
                    expr.argument(0)->accept(*this);
                    llvm::Value* src_val = _value;
                    if (src_val && src_val != object_ref) {
                        const bool source_const = type::is_reference(arg_type)
                            && type::is_const(arg_type->get_subtype());
                        const bool move = type::is_drain(arg_type) || !type::is_reference(arg_type)
                            || is_expression_temporary(src_val)
                            || is_struct_prvalue_expression(expr.argument(0));
                        if (move) {
                            // The whole header (tag and live word) moves with the payload.
                            if (src_val->getType()->isPointerTy()) {
                                _builder->CreateStore(_builder->CreateLoad(llvm_struct_ty, src_val), object_ref);
                                emit_transferred_value_reset(_builder.get(), src_val, st_type);
                                cancel_temporary_cleanup(src_val);
                            } else {
                                _builder->CreateStore(src_val, object_ref);
                            }
                        } else {
                            emit_value_copy_or_move(object_ref, src_val, st_type, false,
                                expr.first_lexeme(), "copy", false, true, nullptr, source_const);
                        }
                    }
                    _value = object_ref;
                    return;
                }

                // Typed construction: find matching alternative by type and store the value
                // First, zero-init the storage
                auto* zero_val = llvm::ConstantAggregateZero::get(llvm_struct_ty);
                _builder->CreateStore(zero_val, object_ref);

                // Evaluate the argument
                auto* saved_sret_destination = _sret_destination;
                _sret_destination = nullptr;
                _value = nullptr;
                expr.argument(0)->accept(*this);
                _sret_destination = saved_sret_destination;
                llvm::Value* init_val = _value;

                if (init_val) {
                    std::shared_ptr<union_type_def> union_def;
                    auto root_ns = _unit.get_root_namespace();
                    if (root_ns) {
                        union_def = find_union_by_struct_type(root_ns, st_type);
                    }

                    const auto* selected_alt = union_def
                        ? find_union_alternative_for_argument(*union_def, expr.argument(0)->get_type()) : nullptr;
                    if (!selected_alt) {
                        auto arg_type = expr.argument(0)->get_type();
                        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F02C), expr.first_lexeme(),
                            "Internal error: no union alternative of '{}' matches argument type '{}'",
                            {st_type->to_string(), arg_type ? arg_type->to_string() : "?"});
                    }
                    const auto disc_value = static_cast<uint32_t>(selected_alt->index);

                    // Store discriminant
                    auto* disc_ptr = _builder->CreateStructGEP(llvm_struct_ty, object_ref, 0, "union_disc");
                    _builder->CreateStore(_builder->getInt32(-1), disc_ptr);

                    // Store value in storage
                    auto* storage_ptr = _builder->CreateStructGEP(llvm_struct_ty, object_ref, 1, "union_storage");
                    const auto payload = type::remove_const(type::canonical(selected_alt->resolved_type));
                    const auto argument_type = expr.argument(0)->get_type();
                    const bool source_const = type::is_reference(argument_type)
                        && type::is_const(argument_type->get_subtype());
                    if (type::is_sized_array(payload)) {
                        auto* source = init_val;
                        if (!source->getType()->isPointerTy()) {
                            auto* fn = _builder->GetInsertBlock()->getParent();
                            llvm::IRBuilder<> entry(&fn->getEntryBlock(), fn->getEntryBlock().begin());
                            source = entry.CreateAlloca(_context->get_llvm_type(selected_alt->resolved_type),
                                                        nullptr, "union_array_source");
                            _builder->CreateStore(init_val, source);
                        }
                        bool activated = true;
                        if (type::is_drain(argument_type)) {
                            _builder->CreateStore(_builder->CreateLoad(
                                selected_alt->resolved_type->get_llvm_type(), source), storage_ptr);
                            emit_transferred_value_reset(_builder.get(), source, payload);
                        } else {
                            activated = emit_union_payload_copy(
                                storage_ptr, source, selected_alt->resolved_type, source_const);
                        }
                        if (activated) {
                            _builder->CreateStore(_builder->getInt32(disc_value), disc_ptr);
                            set_union_live_state(object_ref, *union_def, true);
                        }
                        _value = object_ref;
                        return;
                    }
                    bool stored_payload = false;
                    if (auto* val_type = selected_alt->resolved_type->get_llvm_type();
                        val_type && !type::is_reference(unqualified_nominal_type(selected_alt->resolved_type))
                        && (type::is_reference(argument_type) || type::is_drain(argument_type)
                            || (init_val->getType()->isPointerTy() && type::is_struct(payload)))) {
                        if (type::is_struct(payload)) {
                            // Copy constructors and moves of struct payloads run through the value helper.
                            if (type::is_reference(argument_type) || type::is_drain(argument_type)) {
                                emit_value_copy_or_move(storage_ptr, init_val, payload, false,
                                    expr.first_lexeme(), "union construction", false, true, nullptr, source_const);
                                stored_payload = true;
                            } else {
                                cancel_temporary_cleanup(init_val);
                                init_val = _builder->CreateLoad(val_type, init_val, "init_load");
                            }
                        } else {
                            init_val = _builder->CreateLoad(val_type, init_val, "init_load");
                        }
                    }
                    if (!stored_payload) _builder->CreateStore(init_val, storage_ptr);
                    _builder->CreateStore(_builder->getInt32(disc_value), disc_ptr);
                    set_union_live_state(object_ref, *union_def, true);
                }
            }
            _value = object_ref;
            return;
        }

        // ── Direct struct copy (no constructor): use emit_value_copy_or_move ──
        // Variable initialisation `x : T = expr;` where the resolver selected a direct
        // aggregate copy (no constructor). For rvalue temporaries, emit_value_copy_or_move
        // performs a move (memcpy + cancel cleanup). For lvalue references, it calls the
        // copy constructor (if any) or falls back to memcpy for trivially copyable types.
        if (!function && expr.size() == 1) {
            auto* saved_sret_destination = _sret_destination;
            _sret_destination = nullptr;
            _value = nullptr;
            expr.argument(0)->accept(*this);
            _sret_destination = saved_sret_destination;
            if (_value && _value != object_ref) {
                auto arg_type = expr.argument(0)->get_type();
                bool src_is_pointer = type::is_reference(arg_type) || _value->getType()->isPointerTy();
                if (src_is_pointer) {
                    // Source is addressable (alloca, reference): use emit_value_copy_or_move.
                    // This handles lvalue copy-ctor calls and prvalue move (cancel cleanup).
                    emit_value_copy_or_move(object_ref, _value, st_type, /*destroy_dest_first=*/false,
                        expr.first_lexeme(), "variable initialisation", false, true, nullptr,
                        type::is_reference(arg_type) && type::is_const(arg_type->get_subtype()),
                        is_struct_prvalue_expression(expr.argument(0)));
                } else {
                    // Source is an immediate aggregate value (e.g. template aggregate constant):
                    // store directly without going through memcpy.
                    _builder->CreateStore(_value, object_ref);
                }
            }
            // If _value == object_ref the inner expression (e.g. an sret call whose
            // destination was pre-wired to object_ref) already wrote into the slot,
            // so no further action is required.
            _value = object_ref;
            return;
        }

        // The outer _sret_destination (if any) is meant for the object being constructed
        // by THIS constructor invocation (already bound to object_ref above) — it must
        // not leak into evaluation of the constructor's OWN arguments. Otherwise a nested
        // sret-returning argument call (e.g. `g : OptionalConstRef<int> = get();` where
        // get() returns a *different* struct type OptionalRef<int>, requiring a converting
        // constructor OptionalConstRef(other: const OptionalRef<int>&)) would wrongly write
        // its result directly into object_ref, aliasing 'other' with 'this' at the call
        // site — the constructor then zero-initializes 'this' on entry before reading
        // 'other', wiping out the very value it was supposed to convert.
        std::vector<llvm::Value*> args;
        args.push_back(object_ref);
        llvm::Value* saved_sret_destination_for_ctor_args = _sret_destination;
        _sret_destination = nullptr;
        for(auto arg : expr.arguments()) {
            _value = nullptr;
            arg->accept(*this);
            if(!_value) {
                _sret_destination = saved_sret_destination_for_ctor_args;
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F030), expr.first_lexeme(),
                    "Internal error: a constructor argument for type '{}' produced no LLVM value; "
                    "this indicates a code-generation bug",
                    {st_type->to_string()});
            }
            args.push_back(_value);
        }
        _sret_destination = saved_sret_destination_for_ctor_args;
        auto it = _context->_functions.find(function);
        if(it==_context->_functions.end()) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031), expr.first_lexeme(),
                "Internal error: LLVM declaration not found for constructor of type '{}'; "
                "the declaration pass must be run before the implementation pass",
                {st_type->to_string()});
        }
        llvm::Function* llvm_func = it->second;
        if(!llvm_func) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F032), expr.first_lexeme(),
                "Internal error: LLVM constructor function object is null for type '{}'; "
                "this indicates a compiler bug in the declaration pass",
                {st_type->to_string()});
        }
        // Base and virtual-base subobjects are built by their base-object constructor.
        bool is_c2_call = false;
        llvm::Value* ctv_ptr = nullptr;
        if (st && needs_base_object_variants(*st)
            && (var_def->get_short_name().rfind("__base_", 0) == 0
                || var_def->get_short_name().rfind("__vbase_", 0) == 0)) {
            llvm_func = ensure_base_object_function(*_context, function->shared_as<k::model::function>());
            if (!llvm_func) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031), expr.first_lexeme(),
                    "The base-object constructor of '{}' is not available; "
                    "rebuild the library that provides it",
                    {st_type->to_string()});
            }
            is_c2_call = true;

            // Determine the containing (most-derived) class D from the current
            // function's owner (the constructor being generated belongs to D),
            // and look up the primary construction vtable for B-for-D.
            // For local classes only; imported classes pass null (CTV generated
            // locally by the importing module in a future phase).
            if (auto base_klass = std::dynamic_pointer_cast<k::model::klass>(st)) {
                auto containing_agg = function->get_owner();
                if (containing_agg) {
                    auto containing_klass = std::dynamic_pointer_cast<k::model::klass>(containing_agg);
                    if (containing_klass && containing_klass.get() != base_klass.get()) {
                        std::string containing_key =
                            mangler::mangle_vtable(containing_klass->get_name());
                        auto ctv_layout = base_klass->get_construction_vtable(containing_key);
                        if (ctv_layout && ctv_layout->llvm_global) {
                            ctv_ptr = ctv_layout->llvm_global;
                        }
                    }
                }
            }
        }
        // C2 constructors carry a trailing construction-vtable pointer parameter.
        // Pass the primary CTV for B-for-D when available, or null otherwise.
        if (is_c2_call) {
            if (ctv_ptr) {
                args.push_back(ctv_ptr);
            } else {
                args.push_back(llvm::ConstantPointerNull::get(
                    llvm::PointerType::get(**_context, 0)));
            }
        }
        _value = create_constructor_call(*function, llvm_func, args);

    } else if (type::is_owner(var_type)) {
        // Owner type member init: _buf(buf) — move the owner pointer.
        // Load the pointer from the source (parameter alloca), store into the member,
        // then null out the source so the exit-param cleanup doesn't free it.
        if (!expr.empty()) {
            _value = nullptr;
            expr.argument(0)->accept(*this);
            if (_value) {
                auto arg_type = expr.argument(0)->get_type();
                llvm::Value* ptr_val = _value;
                // If arg is ref<owner<T>>, load the owner pointer from the alloca
                if (arg_type && type::is_reference(arg_type)) {
                    auto inner = std::dynamic_pointer_cast<reference_type>(arg_type)->get_subtype();
                    inner = type::remove_const(inner);
                    if (type::is_owner(inner)) {
                        auto* ptr_ty = llvm::PointerType::get(_builder->getContext(), 0);
                        // _value is the alloca of the source owner variable
                        llvm::Value* src_alloca = _value;
                        ptr_val = _builder->CreateLoad(ptr_ty, src_alloca, "owner_move_load");
                        // Store into the destination member
                        _builder->CreateStore(ptr_val, object_ref);
                        // Null out the source to prevent double-free
                        _builder->CreateStore(
                            llvm::ConstantPointerNull::get(llvm::PointerType::get(_builder->getContext(), 0)),
                            src_alloca);
                    } else {
                        _builder->CreateStore(ptr_val, object_ref);
                    }
                } else {
                    // Direct owner value (e.g. from a move expression)
                    _builder->CreateStore(ptr_val, object_ref);
                }
            }
        }
        _value = object_ref;

    } else if (auto ptr_var_type = std::dynamic_pointer_cast<pointer_type>(type::canonical(var_type))) {
        // Pointer (*) variable: store the address of the pointed-to object.
        // For ref<indirection> source, load the indirection value; for ref<struct>, the alloca address IS the pointer.
        if (!expr.empty()) {
            _value = nullptr;
            expr.argument(0)->accept(*this);
            if (_value) {
                auto arg_type = type::canonical(expr.argument(0)->get_type());
                if (arg_type && type::is_reference(arg_type)) {
                    auto inner = type::canonical(std::dynamic_pointer_cast<reference_type>(arg_type)->get_subtype());
                    // Only load if inner is an indirection (ptr/link/pin); for a plain struct the alloca IS the pointer.
                    if (type::is_any_indirection(inner)) {
                        _value = _builder->CreateLoad(_context->get_llvm_type(inner), _value, "ptr_init_load");
                    }
                }
                _builder->CreateStore(_value, object_ref);
            }
        }
        _value = object_ref;

    } else if (type::is_link(type::canonical(var_type)) || type::is_view(type::canonical(var_type))) {
        // Link (+) or view (?) variable: store the address of the linked object.
        if (!expr.empty()) {
            _value = nullptr;
            expr.argument(0)->accept(*this);
            if (_value) {
                // If the argument type is ref<link/pin/ptr<T>>, load the stored indirection value.
                // If the argument type is ref<struct_T> (a direct object reference), the alloca
                // address IS the link value — no load needed.
                auto arg_type = type::canonical(expr.argument(0)->get_type());
                if (arg_type && type::is_reference(arg_type)) {
                    auto inner = type::canonical(std::dynamic_pointer_cast<reference_type>(arg_type)->get_subtype());
                    if (type::is_any_indirection(inner)) {
                        // ref<link/pin/ptr<T>>: load the stored pointer value
                        _value = _builder->CreateLoad(_context->get_llvm_type(inner), _value, "ind_init_load");
                    }
                    // else: ref<struct T> — _value is already the address of the object (= the link)
                }
                if (type::is_link(type::canonical(var_type))) {
                    // Non-null required: emit null-check if source is nullable.
                    // If the argument is a cast_expression (e.g. upcast Derived→Base), pierce through to
                    // the original source type to check its nullability.
                    auto effective_type = arg_type;
                    if (effective_type && type::is_reference(effective_type)) {
                        effective_type = type::canonical(std::dynamic_pointer_cast<reference_type>(effective_type)->get_subtype());
                    }
                    // Pierce cast_expression to find the real source nullability
                    if (auto cast_arg = std::dynamic_pointer_cast<cast_expression>(expr.argument(0))) {
                        auto inner_type = type::canonical(cast_arg->sub_expr()->get_type());
                        if (inner_type && type::is_reference(inner_type)) {
                            inner_type = type::canonical(std::dynamic_pointer_cast<reference_type>(inner_type)->get_subtype());
                        }
                        if (inner_type && type::is_nullable_indirection(inner_type)) {
                            effective_type = inner_type;
                        }
                    }
                    if (effective_type && type::is_nullable_indirection(effective_type)) {
                        set_debug_location(expr.first_lexeme());
                        auto* fatal = get_or_declare_fatal_null_function("__k_fatal_null_assignation");
                        emit_null_check(_value, fatal, "link_ctor");
                    }
                }
                _builder->CreateStore(_value, object_ref);
            }
        }
        _value = object_ref;

    } else if (auto mem_frt = std::dynamic_pointer_cast<member_function_reference_type>(var_type)) {
        if (!expr.empty()) {
            _value = nullptr;
            expr.argument(0)->accept(*this);
            if (_value) {
                _builder->CreateStore(_value, object_ref);
            }
        } else {
            auto* ptr_ty = llvm::PointerType::get(_builder->getContext(), 0);
            _builder->CreateStore(llvm::ConstantPointerNull::get(ptr_ty), object_ref);
        }
        _value = object_ref;

    } else if (auto ct = std::dynamic_pointer_cast<callable_type>(var_type)) {
        // Callable variable initialization: store the %__k.callable { ptr, ptr } value into object_ref
        if (!expr.empty()) {
            _value = nullptr;
            expr.argument(0)->accept(*this);
            if (_value) {
                auto* callable_llvm_type = _context->get_or_create_callable_llvm_type();
                if (_value->getType()->isPointerTy()) {
                    _value = _builder->CreateLoad(callable_llvm_type, _value, "callable_init_val");
                }
                _builder->CreateStore(_value, object_ref);
            }
        } else {
            // Default init: store { null, null }
            auto* callable_llvm_type = _context->get_or_create_callable_llvm_type();
            _builder->CreateStore(llvm::ConstantAggregateZero::get(callable_llvm_type), object_ref);
        }
        _value = object_ref;

    } else if (auto ref_type = std::dynamic_pointer_cast<reference_type>(var_type)) {
        // Reference variable — could be a plain ref (int&) or an array ref (int[N]&).
        // In both cases we need the raw alloca, not the loaded pointer.

        llvm::Value* alloca_ptr = nullptr;
        if (auto local_var = std::dynamic_pointer_cast<variable_statement>(var_def)) {
            auto it = _context->_variables.find(local_var);
            if (it != _context->_variables.end()) alloca_ptr = it->second;
        } else if (auto global_var = std::dynamic_pointer_cast<global_variable_definition>(var_def)) {
            auto it = _context->_global_vars.find(global_var);
            if (it != _context->_global_vars.end()) alloca_ptr = it->second;
        } else if (std::dynamic_pointer_cast<member_variable_definition>(var_def)) {
            // Member variable of a struct/annotation: storage is a GEP into 'this',
            // already computed as object_ref.
            alloca_ptr = object_ref;
        }

        if (!alloca_ptr) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F034), expr.first_lexeme(),
                "Internal error: could not obtain the storage location for reference variable '{}'; "
                "the variable must have been allocated before constructor code generation",
                {var_def->get_fq_name()});
        }

        if (!expr.empty()) {
            auto first_arg = expr.argument(0);
            _value = nullptr;
            first_arg->accept(*this);
            if (!_value) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F035), expr.first_lexeme(),
                    "Internal error: reference variable '{}' initialisation argument produced no LLVM value; "
                    "this indicates a code-generation bug",
                    {var_def->get_fq_name()});
            }

            auto ref_sub = ref_type->get_subtype();
            if (type::is_sized_array(ref_sub)) {
                // int[N]& : copy-initialise.
                // alloca_ptr is the alloca of the reference variable — it holds a POINTER (ptr),
                // not the struct itself.  We must:
                //   1. Allocate a fresh { i32, [N x T] } struct in the entry block.
                //   2. Copy elements from the source into that fresh struct.
                //   3. Store the address of the fresh struct into alloca_ptr.
                auto dest_arr = std::dynamic_pointer_cast<sized_array_type>(ref_sub);
                auto src_ptr  = _value; // ptr to source struct { i32, [M x T] }

                // Step 2: Determine the constructor's LLVM function
                auto* struct_llvm    = dest_arr->get_llvm_struct_type();
                auto* data_arr_llvm  = dest_arr->get_llvm_data_array_type();
                auto* elem_llvm      = _context->get_llvm_type(dest_arr->get_subtype());
                auto  dest_n         = static_cast<uint64_t>(dest_arr->get_size());

                // Step 3: Allocate the target struct on the stack (or use provided destination)
                // Allocate the destination struct in the entry block
                auto* fn = _builder->GetInsertBlock()->getParent();
                llvm::IRBuilder<> entry_build(&fn->getEntryBlock(), fn->getEntryBlock().begin());
                llvm::AllocaInst* dest_struct_alloca = entry_build.CreateAlloca(
                    struct_llvm, nullptr, var_def->get_short_name() + "_arr_storage");

                // Step 4: Call the constructor with 'this' pointer + adapted arguments
                // Zero-fill destination struct, then set its size field
                _builder->CreateStore(llvm::ConstantAggregateZero::get(struct_llvm), dest_struct_alloca);
                llvm::Value* dest_size_field = _builder->CreateStructGEP(struct_llvm, dest_struct_alloca,
                    sized_array_type::FIELD_SIZE, "dest_size_fld");
                _builder->CreateStore(
                    llvm::ConstantInt::get(llvm::Type::getInt32Ty(_builder->getContext()), dest_n, false),
                    dest_size_field);

                // Step 5: For inner classes: pass __parent__ pointer as first constructor arg
                // Determine the source struct type (may differ in array size from dest_arr)
                // We read the source capacity from field 0.
                // Use the source's struct type by reading src_n from field 0.
                // Since field 0 is always i32 at offset 0, we can use dest_arr's struct type for GEP.
                llvm::Value* src_size_field = _builder->CreateStructGEP(struct_llvm, src_ptr,
                    sized_array_type::FIELD_SIZE, "src_size_fld");
                llvm::Value* src_n = _builder->CreateLoad(
                    llvm::Type::getInt32Ty(_builder->getContext()), src_size_field, "src_n");

                // Data pointers
                llvm::Value* src_data_ptr  = _builder->CreateStructGEP(struct_llvm, src_ptr,
                    sized_array_type::FIELD_DATA, "src_data_ptr");
                llvm::Value* dest_data_ptr = _builder->CreateStructGEP(struct_llvm, dest_struct_alloca,
                    sized_array_type::FIELD_DATA, "dest_data_ptr");

                // copy_n = min(dest_n, src_n)
                auto* i32_t = llvm::Type::getInt32Ty(_builder->getContext());
                auto* dest_n_val = llvm::ConstantInt::get(i32_t, dest_n, false);
                llvm::Value* copy_n_val = _builder->CreateSelect(
                    _builder->CreateICmpULT(src_n, dest_n_val), src_n, dest_n_val, "copy_n");

                // Step 6: Handle copy-construction (direct aggregate copy if no constructor)
                // --- copy loop ---
                auto* copy_entry_bb = _builder->GetInsertBlock();
                auto* copy_loop_bb  = llvm::BasicBlock::Create(_builder->getContext(), "arr_ref_copy_loop", fn);
                auto* copy_done_bb  = llvm::BasicBlock::Create(_builder->getContext(), "arr_ref_copy_done", fn);
                auto* zero_loop_bb  = llvm::BasicBlock::Create(_builder->getContext(), "arr_ref_zero_loop", fn);
                auto* init_done_bb  = llvm::BasicBlock::Create(_builder->getContext(), "arr_ref_init_done", fn);

                _builder->CreateCondBr(
                    _builder->CreateICmpUGT(copy_n_val, llvm::ConstantInt::get(i32_t, 0, false)),
                    copy_loop_bb, copy_done_bb);

                _builder->SetInsertPoint(copy_loop_bb);
                auto* copy_idx = _builder->CreatePHI(i32_t, 2, "copy_idx");
                copy_idx->addIncoming(llvm::ConstantInt::get(i32_t, 0, false), copy_entry_bb);

                llvm::Value* s_elem = _builder->CreateGEP(data_arr_llvm, src_data_ptr,
                    {_builder->getInt32(0), copy_idx}, "s_elem");
                llvm::Value* d_elem = _builder->CreateGEP(data_arr_llvm, dest_data_ptr,
                    {_builder->getInt32(0), copy_idx}, "d_elem");
                _builder->CreateStore(_builder->CreateLoad(elem_llvm, s_elem, "ev"), d_elem);

                auto* copy_next = _builder->CreateAdd(copy_idx,
                    llvm::ConstantInt::get(i32_t, 1, false), "copy_next");
                copy_idx->addIncoming(copy_next, copy_loop_bb);
                _builder->CreateCondBr(
                    _builder->CreateICmpULT(copy_next, copy_n_val),
                    copy_loop_bb, copy_done_bb);

                _builder->SetInsertPoint(copy_done_bb);
                _builder->CreateCondBr(
                    _builder->CreateICmpULT(copy_n_val, dest_n_val),
                    zero_loop_bb, init_done_bb);

                _builder->SetInsertPoint(zero_loop_bb);
                auto* zero_idx = _builder->CreatePHI(i32_t, 2, "zero_idx");
                zero_idx->addIncoming(copy_n_val, copy_done_bb);

                llvm::Value* z_elem = _builder->CreateGEP(data_arr_llvm, dest_data_ptr,
                    {_builder->getInt32(0), zero_idx}, "z_elem");
                _builder->CreateStore(llvm::Constant::getNullValue(elem_llvm), z_elem);

                auto* zero_next = _builder->CreateAdd(zero_idx,
                    llvm::ConstantInt::get(i32_t, 1, false), "zero_next");
                zero_idx->addIncoming(zero_next, zero_loop_bb);
                _builder->CreateCondBr(
                    _builder->CreateICmpULT(zero_next, dest_n_val),
                    zero_loop_bb, init_done_bb);

                _builder->SetInsertPoint(init_done_bb);

                // Store the address of our local struct into the reference variable's alloca
                _builder->CreateStore(dest_struct_alloca, alloca_ptr);
                object_ref = alloca_ptr;
            } else {
                // Plain reference (int&, struct&, etc.) — store the address of the referent
                _builder->CreateStore(_value, alloca_ptr);
                object_ref = alloca_ptr;
            }
        } else {
            // No initialisation argument for a reference-type variable.
            // For member variables (e.g. in annotation default constructors), store null.
            if (std::dynamic_pointer_cast<member_variable_definition>(var_def)) {
                auto* null_ptr = llvm::ConstantPointerNull::get(
                    llvm::PointerType::get(_builder->getContext(), 0));
                _builder->CreateStore(null_ptr, alloca_ptr);
                object_ref = alloca_ptr;
            } else {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F036), expr.first_lexeme(),
                    "Internal error: reference variable '{}' has no initialisation argument; "
                    "the resolver should have rejected this earlier",
                    {var_def->get_fq_name()});
            }
        }

    } else if (type::is_drain(var_type)) {
        // Drain variable — store the drain address into the alloca.
        // Similar to reference init: get the raw alloca and store the address.
        llvm::Value* alloca_ptr = nullptr;
        if (auto local_var = std::dynamic_pointer_cast<variable_statement>(var_def)) {
            auto it = _context->_variables.find(local_var);
            if (it != _context->_variables.end()) alloca_ptr = it->second;
        } else if (auto global_var = std::dynamic_pointer_cast<global_variable_definition>(var_def)) {
            auto it = _context->_global_vars.find(global_var);
            if (it != _context->_global_vars.end()) alloca_ptr = it->second;
        }
        if (!alloca_ptr) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F034), expr.first_lexeme(),
                "Internal error: could not obtain the storage location for drain variable '{}'; "
                "the variable must have been allocated before constructor code generation",
                {var_def->get_fq_name()});
        }
        if (!expr.empty()) {
            _value = nullptr;
            expr.argument(0)->accept(*this);
            if (_value) {
                _builder->CreateStore(_value, alloca_ptr);
            }
        }
        object_ref = alloca_ptr;

    } else if (auto sized_arr_type = std::dynamic_pointer_cast<sized_array_type>(var_type)) {
        // Sized array value variable: int[N]
        // No explicit init — zero-initialise the entire struct, then set the count field.
        auto* struct_llvm = sized_arr_type->get_llvm_struct_type();
        if (!struct_llvm) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F037), expr.first_lexeme(),
                "Internal error: sized array variable '{}' has no LLVM struct type",
                {var_def->get_fq_name()});
        }
        // Zero-fill the entire struct { i32, [N x T] }
        _builder->CreateStore(llvm::ConstantAggregateZero::get(struct_llvm), object_ref);
        // Then write the element count N into field 0
        llvm::Value* size_field_ptr = _builder->CreateStructGEP(struct_llvm, object_ref,
            sized_array_type::FIELD_SIZE, "arr_size_ptr");
        _builder->CreateStore(
            llvm::ConstantInt::get(llvm::Type::getInt32Ty(_builder->getContext()),
                sized_arr_type->get_size(), false),
            size_field_ptr);
        emit_nested_sized_array_default_headers(_builder.get(), object_ref, sized_arr_type);
        // Field 1 (data) is now zeroed — primitives are ready.
        // TODO: call default constructors for struct element types.
    } else if (type::is_callable(type::remove_const(var_type))) {
        // Function-reference variable (*(T), ^(T), ~(T)): store the function pointer value.
        // The variable is an alloca of type ptr (opaque pointer).
        // After visiting the argument, _value is already the raw function pointer (ptr):
        // - if the arg is a symbol_expression resolving to a function, impl_gen sets _value=llvm_func directly.
        // - if the arg is a symbol_expression resolving to a callable_type variable,
        //   our modified visit_symbol_expression already loads the value from the alloca.
        if (!expr.empty()) {
            _value = nullptr;
            expr.argument(0)->accept(*this);
            if (_value) {
                emit_callable_nonnull_check(var_type, expr.argument(0)->get_type(),
                                            _value, expr.first_lexeme());
                _builder->CreateStore(_value, object_ref);
            }
        } else {
            // Default construction: zero-initialize the callable slot { null, null }
            _builder->CreateStore(
                llvm::ConstantAggregateZero::get(_context->get_or_create_callable_llvm_type()),
                object_ref);
        }
        _value = object_ref;

    } else {
        // TODO This is probably a non-primitive primary type, so direct construction will be done
    }

    // The result of a constructor invocation is the reference to the constructed object
    _value = object_ref;
}

//
// Temporary construction expression (implementation_generator)
//
void implementation_generator::visit_temporary_construction_expression(temporary_construction_expression& expr) {
    // ── Primitive type materialization: rvalue-to-reference binding ─────────────
    // When passed a primitive value as a reference parameter, adapt_type creates a
    // temporary_construction_expression<primitive_type>. Codegen: alloca + store.
    if (auto prim_type = std::dynamic_pointer_cast<primitive_type>(expr.constructed_type())) {
        llvm::Type* llvm_ty = _context->get_llvm_type(prim_type);
        llvm::Function* current_fn = _builder->GetInsertBlock()->getParent();
        llvm::IRBuilder<> entry_builder(&current_fn->getEntryBlock(),
                                        current_fn->getEntryBlock().begin());
        auto* temp_alloca = entry_builder.CreateAlloca(llvm_ty, nullptr, "tmp_prim_ref");
        if (expr.size() == 1) {
            _value = nullptr;
            expr.argument(0)->accept(*this);
            if (_value) {
                _builder->CreateStore(_value, temp_alloca);
            }
        }
        _value = temp_alloca;
        return;
    }

    auto st_type = std::dynamic_pointer_cast<struct_type>(
        type::remove_const(type::canonical(expr.constructed_type())));
    if (!st_type) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F02C), expr.first_lexeme(),
            "Internal error: temporary construction expression has no resolved struct type");
    }

    auto st = st_type->get_struct();
    llvm::Type* llvm_struct_ty = _context->get_llvm_type(st_type);

    // Check if an sret destination has been provided (e.g., by ternary operator or variable_statement).
    // If so, use it WITHOUT consuming it (so it remains available for other uses).
    // Otherwise create a new temporary alloca.
    llvm::Value* temp_alloca;
    if (_sret_destination) {
        temp_alloca = _sret_destination;
    } else {
        // Create a stack alloca in the entry block for the temporary
        llvm::Function* current_fn = _builder->GetInsertBlock()->getParent();
        llvm::IRBuilder<> entry_builder(&current_fn->getEntryBlock(),
                                         current_fn->getEntryBlock().begin());
        temp_alloca = entry_builder.CreateAlloca(llvm_struct_ty, nullptr, "tmp_ctor");
    }

    // Union temporary construction (struct_type with no owning aggregate).
    if (!st) {
        auto* union_llvm_ty = llvm::dyn_cast<llvm::StructType>(llvm_struct_ty);
        if (!union_llvm_ty) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F02C), expr.first_lexeme(),
                "Internal error: union temporary '{}' has no LLVM struct type",
                {st_type->to_string()});
        }
        auto union_def = find_union_by_struct_type(_unit.get_root_namespace(), st_type);
        if (!union_def) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F02C), expr.first_lexeme(),
                "Internal error: union temporary '{}' has no union definition metadata",
                {st_type->to_string()});
        }

        // Default union temporary: discriminant/storage zeroed.
        _builder->CreateStore(llvm::ConstantAggregateZero::get(union_llvm_ty), temp_alloca);
        auto register_cleanup = [&]() {
            if (value_type_needs_cleanup(st_type)
                && (!_sret_destination || temp_alloca != _sret_destination)) {
                if (auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(temp_alloca))
                    _expression_temporaries.push_back({alloca, nullptr, nullptr, union_def});
            }
        };

        if (expr.size() == 1) {
            auto* saved_sret = _sret_destination;
            _sret_destination = nullptr;
            _value = nullptr;
            expr.argument(0)->accept(*this);
            _sret_destination = saved_sret;
            llvm::Value* init_val = _value;
            if (!init_val) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F030), expr.first_lexeme(),
                    "Internal error: union temporary '{}' argument produced no LLVM value",
                    {st_type->to_string()});
            }

            auto arg_type = expr.argument(0)->get_type();
            bool arg_is_ref = type::is_reference(arg_type) || type::is_drain(arg_type);
            auto arg_nc = unqualified_nominal_type(arg_type);
            if (type::is_reference(arg_nc) || type::is_drain(arg_nc)) {
                arg_nc = unqualified_nominal_type(arg_nc->get_subtype());
            }
            if (same_union_declaration(arg_nc, st_type)) {
                const bool move = type::is_drain(arg_type) || !type::is_reference(arg_type)
                    || is_expression_temporary(init_val)
                    || is_struct_prvalue_expression(expr.argument(0));
                if (move) {
                    if (init_val->getType()->isPointerTy()) {
                        _builder->CreateStore(_builder->CreateLoad(union_llvm_ty, init_val), temp_alloca);
                        emit_transferred_value_reset(_builder.get(), init_val, st_type);
                        cancel_temporary_cleanup(init_val);
                    } else {
                        _builder->CreateStore(init_val, temp_alloca);
                    }
                } else {
                    const bool source_const = arg_is_ref && type::is_const(arg_type->get_subtype());
                    emit_value_copy_or_move(temp_alloca, init_val, st_type, false,
                        expr.first_lexeme(), "union temporary construction", false, true, nullptr, source_const);
                }
                register_cleanup();
                _value = temp_alloca;
                return;
            }

            const auto* selected_alt = expr._union_alternative_index
                ? union_def->get_alternative_by_global_index(*expr._union_alternative_index)
                : find_union_alternative_for_argument(*union_def, arg_type);
            if (!selected_alt || !selected_alt->resolved_type) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F02C), expr.first_lexeme(),
                    "Internal error: union '{}' has no resolved alternative for argument type '{}'",
                    {st_type->to_string(), arg_type ? arg_type->to_string() : "?"});
            }

            auto* disc_ptr = _builder->CreateStructGEP(union_llvm_ty, temp_alloca, 0, "union_disc");
            _builder->CreateStore(_builder->getInt32(-1), disc_ptr);

            auto* storage_ptr = _builder->CreateStructGEP(union_llvm_ty, temp_alloca, 1, "union_storage");
            llvm::Type* alt_llvm_type = _context->get_llvm_type(selected_alt->resolved_type);
            const auto payload = type::remove_const(type::canonical(selected_alt->resolved_type));
            const bool source_const = arg_is_ref && type::is_const(arg_type->get_subtype());
            if (type::is_sized_array(payload)) {
                auto* source = init_val;
                if (!source->getType()->isPointerTy()) {
                    auto* fn = _builder->GetInsertBlock()->getParent();
                    llvm::IRBuilder<> entry(&fn->getEntryBlock(), fn->getEntryBlock().begin());
                    source = entry.CreateAlloca(alt_llvm_type, nullptr, "union_array_source");
                    _builder->CreateStore(init_val, source);
                }
                bool activated = true;
                if (type::is_drain(arg_type)) {
                    _builder->CreateStore(_builder->CreateLoad(alt_llvm_type, source), storage_ptr);
                    emit_transferred_value_reset(_builder.get(), source, payload);
                } else {
                    activated = emit_union_payload_copy(storage_ptr, source, selected_alt->resolved_type, source_const);
                }
                if (activated) {
                    _builder->CreateStore(_builder->getInt32(selected_alt->index), disc_ptr);
                    set_union_live_state(temp_alloca, *union_def, true);
                }
            } else {
                bool stored_payload = false;
                if (!type::is_reference(unqualified_nominal_type(selected_alt->resolved_type))
                    && (arg_is_ref || (init_val->getType()->isPointerTy() && type::is_struct(payload)))) {
                    if (type::is_struct(payload)) {
                        if (arg_is_ref) {
                            emit_value_copy_or_move(storage_ptr, init_val, payload, false,
                                expr.first_lexeme(), "union temporary construction", false, true, nullptr,
                                source_const);
                            stored_payload = true;
                        } else {
                            cancel_temporary_cleanup(init_val);
                            init_val = _builder->CreateLoad(alt_llvm_type, init_val, "union_tmp_init_load");
                        }
                    } else {
                        init_val = _builder->CreateLoad(alt_llvm_type, init_val, "union_tmp_init_load");
                    }
                }
                if (!stored_payload) _builder->CreateStore(init_val, storage_ptr);
                _builder->CreateStore(_builder->getInt32(selected_alt->index), disc_ptr);
                set_union_live_state(temp_alloca, *union_def, true);
            }
        } else if (!expr.empty()) {
            throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_NEW_CTOR_ARG_MISMATCH), expr.first_lexeme(),
                "Union temporary construction of '{}' accepts at most one argument, but {} were provided",
                {st_type->to_string(), std::to_string(expr.size())});
        }

        register_cleanup();
        _value = temp_alloca;
        return;
    }

    auto ctor = expr.get_constructor();

    if (!ctor && expr.empty()) {
        // No constructor and no arguments: zero-init
        _builder->CreateStore(llvm::ConstantAggregateZero::get(llvm_struct_ty), temp_alloca);
    } else if (!ctor && expr.size() == 1) {
        // Direct struct copy/move from a single argument.
        _value = nullptr;
        expr.argument(0)->accept(*this);
        if (_value && _value != temp_alloca) {
            if (_value->getType()->isPointerTy()) {
                // Move the argument into the freshly materialised temporary when it
                // is a prvalue temporary (transfers ownership + cancels the source's
                // destruction), or copy it otherwise.  A plain load+store aggregate
                // copy would shallow-duplicate any owned buffer (e.g. Vector<T>) and,
                // since both temporaries are registered for destruction, cause a
                // double free.
                emit_value_copy_or_move(temp_alloca, _value, st_type,
                                        /*destroy_dest_first=*/false,
                                        expr.first_lexeme(), "temporary construction", false, true, nullptr,
                                        type::is_reference(expr.argument(0)->get_type())
                                            && type::is_const(expr.argument(0)->get_type()->get_subtype()),
                                        is_struct_prvalue_expression(expr.argument(0)));
            } else {
                // Already a loaded scalar/aggregate value: store directly.
                _builder->CreateStore(_value, temp_alloca);
            }
        }
    } else if (ctor) {
        // Constructor call: evaluate arguments and call the constructor.
        // `temp_alloca` may alias the outer `_sret_destination` (reused above without
        // consuming it) — it must not leak into evaluation of the constructor's OWN
        // arguments, or a nested sret-returning argument call of a *different* struct
        // type would wrongly write its result directly into temp_alloca, aliasing
        // 'other' with 'this' at the call site (see visit_constructor_invocation_expression
        // for the same fix and full rationale).
        std::vector<llvm::Value*> args;
        args.push_back(temp_alloca); // 'this' pointer
        llvm::Value* saved_sret_destination_for_ctor_args = _sret_destination;
        _sret_destination = nullptr;
        // By-value arguments with ownership are protected until the constructor takes them
        // over, exactly as for ordinary calls.
        bool needs_argument_cleanup = false;
        for (const auto& arg : expr.arguments()) {
            auto arg_type = arg->get_type() ? type::canonical(type::remove_const(arg->get_type())) : nullptr;
            if (value_type_needs_cleanup(arg_type) && !type::is_sized_array(arg_type)) needs_argument_cleanup = true;
            if (is_borrowed_owner_argument(arg)) needs_argument_cleanup = true;
        }
        call_argument_cleanup_scope argument_cleanup(*this, needs_argument_cleanup);
        for (auto& arg : expr.arguments()) {
            _value = nullptr;
            arg->accept(*this);
            if (!_value) {
                _sret_destination = saved_sret_destination_for_ctor_args;
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F030), expr.first_lexeme(),
                    "Internal error: a constructor argument for temporary '{}' produced no LLVM value",
                    {st_type->to_string()});
            }
            // A by-value struct prvalue (sret call result) is an alloca: pass it by value.
            if (arg->get_type() && type::is_struct(arg->get_type())) {
                if (auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(_value)) {
                    _value = _builder->CreateLoad(_context->get_llvm_type(type::remove_const(arg->get_type())),
                                                  alloca, "struct_arg_load");
                    cancel_temporary_cleanup(alloca);
                }
            }
            args.push_back(argument_cleanup.track(arg->get_type(), _value));
        }
        _sret_destination = saved_sret_destination_for_ctor_args;
        auto ctor_fn = ctor->shared_as<k::model::function>();
        auto it = _context->_functions.find(ctor_fn);
        if (it == _context->_functions.end()) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031), expr.first_lexeme(),
                "Internal error: LLVM declaration not found for constructor of type '{}'",
                {st_type->to_string()});
        }
        llvm::Function* llvm_ctor = it->second;
        if (!llvm_ctor) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F032), expr.first_lexeme(),
                "Internal error: LLVM constructor function object is null for type '{}'",
                {st_type->to_string()});
        }
        argument_cleanup.transfer();
        create_constructor_call(*ctor, llvm_ctor, args);
    }

    // Register the temporary for destructor cleanup at full-expression boundary,
    // but ONLY if this alloca is NOT from an external _sret_destination (those are managed by the caller).
    if (!_sret_destination || temp_alloca != _sret_destination) {
        auto dtor = st->get_destructor();
        if (dtor) {
            auto dtor_fn = dtor->shared_as<k::model::function>();
            auto dtor_it = _context->_functions.find(dtor_fn);
            if (dtor_it != _context->_functions.end()) {
                if (auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(temp_alloca)) {
                    _expression_temporaries.push_back({alloca, dtor_it->second, nullptr});
                }
            }
        }
    }

    // The result is the alloca pointer (like a reference to the temporary)
    _value = temp_alloca;
}

//
// Cast expression
//

/**
 * Resolve a cast expression: validate source-to-target type compatibility.
 *
 * Steps:
 *   1. Resolve the sub-expression and the target type.
 *   2. Check for casting operator overload on the source struct type.
 *   3. Validate primitive casts (widening, narrowing, int↔float).
 *   4. Validate pointer/link/view/owner casts (same indirection kind or cross-kind).
 *   5. Validate struct upcast (static) and downcast (dynamic, requires RTTI).
 *   6. Set the result type to the cast target type.
 */

} // namespace k::model::gen
