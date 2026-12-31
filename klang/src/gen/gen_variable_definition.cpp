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

//
// Extracted helpers for type_reference_resolver::visit_variable_definition.
// Contains:
//   - var_init_context methods
//   - resolve_variable_type          (phase 1: type resolution)
//   - validate_*_variable helpers    (phase 2: per-type-category init validation)
//   - extract_indirection_subtype / check_and_insert_inheritance_cast utilities
//

#include "resolvers.hpp"
#include "gen_helpers.hpp"

#include "../model/imported.hpp"
#include "../model/statements.hpp"
#include "../model/expressions.hpp"
#include "../parse/ast.hpp"
#include "../errors.hpp"

#include <unordered_set>

namespace k::model::gen {


// ── var_init_context methods ──────────────────────────────────────────────────

std::shared_ptr<expression>
type_reference_resolver::var_init_context::get_single_init_arg() const {
    if (init_expr && !init_expr->empty()) return init_expr->argument(0);
    if (!init_expr && init_expr_base) return init_expr_base;
    return nullptr;
}

bool type_reference_resolver::var_init_context::has_single_init_arg() const {
    return get_single_init_arg() != nullptr;
}

void type_reference_resolver::var_init_context::assign_single_init_arg(std::shared_ptr<expression> new_arg) {
    if (init_expr && !init_expr->empty()) {
        init_expr->assign_argument(0, new_arg);
    } else {
        // direct-stored: update in-place
        var.set_init_expr(new_arg);
    }
}


// ── Shared utility helpers ────────────────────────────────────────────────────

/**
 * Extract the inner (pointed/linked/viewed/owned) type from any indirection wrapper,
 * stripping an outer reference and binding const, but retaining referent const.
 *
 * Returns nullptr if the type is not an indirection (pointer, link, view, owner, or reference).
 */
std::shared_ptr<type>
type_reference_resolver::extract_indirection_subtype(const std::shared_ptr<type>& arg_type) {
    auto effective = type::remove_const(arg_type);
    if (auto ref_t = std::dynamic_pointer_cast<reference_type>(effective)) {
        effective = ref_t->get_subtype();
    }
    effective = type::remove_const(effective);
    if (auto lnk_t = std::dynamic_pointer_cast<link_type>(effective)) {
        return lnk_t->get_linked_type();
    } else if (auto ptr_t = std::dynamic_pointer_cast<pointer_type>(effective)) {
        return ptr_t->get_pointed_type();
    } else if (auto view_t = std::dynamic_pointer_cast<view_type>(effective)) {
        return view_t->get_viewed_type();
    } else if (auto own_t = std::dynamic_pointer_cast<owner_type>(effective)) {
        return own_t->get_owned_type();
    } else if (auto ref_t2 = std::dynamic_pointer_cast<reference_type>(effective)) {
        return ref_t2->get_subtype();
    }
    return nullptr;
}

/**
 * Check whether two (const-stripped) subtypes are compatible through an inheritance relationship,
 * and if so, insert the appropriate cast expression into the AST via the assign_arg callback.
 *
 * Preconditions:
 *   - src_sub_nc and tgt_sub_nc are non-null, const-stripped types (the inner type of an indirection).
 *   - arg is the original initialiser expression.
 *   - assign_arg is a callback that replaces arg in the parent AST node with the cast expression.
 *
 * Postconditions:
 *   - Returns true if the types are equal, or if a cast (upcast or downcast) was inserted.
 *   - Returns false if the types are incompatible (no inheritance relationship).
 *
 * Steps:
 *   1. If types are already equal, return true immediately (no cast needed).
 *   2. If source derives from target (upcast): insert a static cast_expression.
 *   3. If target derives from source and has RTTI (downcast): insert a dynamic cast_expression
 *      with the given null_is_fatal policy.
 *   4. Otherwise return false (incompatible types).
 */
bool type_reference_resolver::check_and_insert_inheritance_cast(
    const std::shared_ptr<type>& src_sub_nc,
    const std::shared_ptr<type>& tgt_sub_nc,
    const std::shared_ptr<expression>& arg,
    const std::shared_ptr<type>& target_type,
    std::function<void(std::shared_ptr<expression>)> assign_arg,
    bool null_is_fatal)
{
    // Step 1: If types are already equal, return true immediately (no cast needed)
    if (type::are_equal(src_sub_nc, tgt_sub_nc)) return true;

    auto source = arg;
    if (type::is_reference(arg->get_type())) {
        auto binding = type::remove_const(arg->get_type()->get_subtype());
        if (type::is_pointer(binding) || type::is_link(binding) || type::is_view(binding)) {
            // Cast the stored address, not its readonly slot. Ordinary value
            // loading retains pointee const and the checked inheritance path.
            source = adapt_reference_load_value(arg);
            if (!source) return false;
        }
    }
    auto src_st = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
    auto tgt_st = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);

    // Step 2: If source derives from target (upcast): insert a static cast_expression
    // Static upcast: Derived -> Base
    if (src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct() &&
        src_st->get_struct()->is_derived_from(tgt_st->get_struct())) {
        auto upcast = cast_expression::make_shared(source, target_type);
        upcast->set_type(target_type);
        assign_arg(upcast);
        return true;
    }

    // Step 3: If target derives from source and has RTTI (downcast)
    // Dynamic downcast: Base -> Derived (requires RTTI)
    if (src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct() &&
        tgt_st->get_struct()->is_derived_from(src_st->get_struct()) &&
        tgt_st->get_struct()->has_rtti()) {
        auto dc = cast_expression::make_shared(source, target_type, null_is_fatal);
        dc->set_type(target_type);
        assign_arg(dc);
        return true;
    }

    // Step 3b: Generic erasure — struct_type ↔ erased generic parameter (opaque ptr for generic T)
    {
        auto is_generic_opaque_ptr = [](const std::shared_ptr<type>& t) -> bool {
            return type::is_erased_param(t);
        };
        bool erasure = false;
        if (src_st && is_generic_opaque_ptr(tgt_sub_nc)) erasure = true;
        if (tgt_st && is_generic_opaque_ptr(src_sub_nc)) erasure = true;
        if (erasure) {
            auto cast = cast_expression::make_shared(source, target_type);
            cast->set_type(target_type);
            assign_arg(cast);
            return true;
        }
    }

    // Step 3c: Sized→unsized array widening: T[N] → T[] (same element type).
    // At the LLVM IR level both are opaque pointers, so this is a no-op cast —
    // applies uniformly to pointer/link/view (and reference) indirections.
    {
        auto src_arr = std::dynamic_pointer_cast<sized_array_type>(src_sub_nc);
        auto tgt_arr = std::dynamic_pointer_cast<array_type>(tgt_sub_nc);
        if (src_arr && tgt_arr && !tgt_arr->is_sized()
                && type::are_equal(type::remove_const(src_arr->get_subtype()), type::remove_const(tgt_arr->get_subtype()))) {
            auto cast = cast_expression::make_shared(source, target_type);
            cast->set_type(target_type);
            assign_arg(cast);
            return true;
        }
    }

    // Step 4: Otherwise return false (incompatible types)
    return false;  // incompatible
}


// ── resolve_variable_type (phase 1) ──────────────────────────────────────────

/**
 * Resolve the type of a variable from its unresolved form to a concrete resolved type.
 *
 * Preconditions:
 *   - var has a non-null type that may be unresolved (unresolved_type, unresolved_callable_type,
 *     or a wrapper like pointer/link/view/owner/reference around an unresolved inner type).
 *   - var_lexeme is the source location for error reporting.
 *
 * Postconditions:
 *   - On success, var.get_type() returns a fully resolved type.
 *   - On failure, a diagnostic error is thrown and var's type is unchanged.
 *
 * Steps:
 *   1. If the type is already resolved, return immediately (no-op).
 *   2. Handle unresolved_callable_type: delegate to resolve_callable_type.
 *   3. Handle owner<Unresolved>: resolve the inner type, strip ref-array wrapping, rebuild owner.
 *   4. Handle wrapper types (pointer/link/view/reference/drain) around an unresolved inner type:
 *      resolve the inner type then rewrap with the corresponding indirection.
 *   5. Handle plain unresolved_type via a 4-step fallback chain:
 *      a. Qualified name resolution from root namespace (resolve_type_by_name).
 *      b. Primitive type lookup via context->from_string.
 *      c. Imported aggregate lookup (get_or_create_imported_aggregate).
 *      d. Imported enum lookup (get_or_create_imported_enum).
 *   6. If all resolution attempts fail, throw a diagnostic error.
 */
void type_reference_resolver::resolve_variable_type(
    variable_definition& var, const lex::opt_any_lexeme& var_lexeme)
{
    if (const auto* scope = dynamic_cast<const element*>(&var)) {
        ensure_template_type_ready(var.get_type(), *scope);
    }
    // Step 1: If the type is already resolved, return immediately (no-op)
    if (type::is_resolved(var.get_type())) return;

    // Step 2: Handle unresolved_callable_type: delegate to resolve_callable_type
    // Handle unresolved_callable_type (function pointer/pin/link type)
    if (auto ufrt = std::dynamic_pointer_cast<unresolved_callable_type>(var.get_type())) {
        const element* var_elem = dynamic_cast<const element*>(&var);
        std::shared_ptr<type> resolved;
        if (var_elem) {
            resolved = resolve_callable_type(ufrt, *var_elem);
        } else {
            // Fallback: no scope context, resolve without name lookup (free functions only)
            resolved = resolve_callable_type(ufrt, _unit);
        }
        if (resolved && type::is_resolved(resolved)) {
            var.set_type(resolved);
        } else {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F004), var_lexeme,
                "Internal error: cannot resolve function reference type for variable '{}'",
                {var.get_fq_name()});
        }
        return;
    }

    // Step 3: Handle owner<Unresolved>: resolve the inner type, strip ref-array wrapping, rebuild owner
    // owner<UnresolvedType> — resolve the inner type then rebuild the owner wrapper
    if (auto own_type = std::dynamic_pointer_cast<owner_type>(var.get_type())) {
        auto inner = own_type->get_subtype();
        if (!type::is_resolved(inner)) {
            const element* var_elem = dynamic_cast<const element*>(&var);
            auto resolved_inner = resolve_inner_type(inner, var_elem);
            if (!resolved_inner || !type::is_resolved(resolved_inner)) {
                // If inner is an unresolved template, resolve from init expression (e.g. p : Pair! = new Pair(1, 2);)
                if (auto unres_inner = std::dynamic_pointer_cast<unresolved_type>(inner)) {
                    if (var_elem) {
                        if (auto tpl_agg = find_template_aggregate(unres_inner->type_id(), *var_elem)) {
                            if (auto init_expr = var.get_init_expr()) {
                                _replacement_expr = nullptr;
                                init_expr->accept(*this);
                                if (_replacement_expr) {
                                    var.set_init_expr(_replacement_expr);
                                    init_expr = _replacement_expr;
                                    _replacement_expr = nullptr;
                                }
                                if (init_expr->get_type()) {
                                    auto init_type = type::canonical(type::remove_const(init_expr->get_type()));
                                    if (type::is_owner(init_type)) {
                                        auto inner_tgt = std::dynamic_pointer_cast<owner_type>(init_type)->get_owned_type();
                                        inner_tgt = type::canonical(type::remove_const(inner_tgt));
                                        if (auto st = std::dynamic_pointer_cast<struct_type>(inner_tgt)) {
                                            if (st->get_struct() && st->get_struct()->has_tpl_args() &&
                                                st->get_struct()->get_tpl_base_name() == tpl_agg->get_short_name()) {
                                                resolved_inner = st;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (resolved_inner && type::is_resolved(resolved_inner)) {
                // Unsized arrays are canonicalised to ref<array<T>> by resolve_type,
                // but inside an owner we want owner(array(T)), not owner(ref<array<T>>).
                resolved_inner = strip_ref_array(resolved_inner);
                auto res_owner = _context->collapse_callable_addresser(type::make_pinned_owner(resolved_inner));
                var.set_type(res_owner);
            } else {
                throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_VAR_TYPE_UNRESOLVED), var_lexeme,
                    "Unknown inner type for owner variable '{}': cannot resolve '{}'",
                    {var.get_fq_name(), inner ? inner->to_string() : "?"});
            }
        } else {
            var.set_type(_context->collapse_callable_addresser(var.get_type()));
        }
        return;
    }

    // Step 4: Handle wrapper types (pointer/link/view/reference/drain) around an unresolved inner type
    auto unres_type = std::dynamic_pointer_cast<unresolved_type>(var.get_type());
    if (!unres_type) {
        // The type is not resolved but is not a plain unresolved_type either.
        // It may be a pointer/link/pin/reference wrapping an unresolved inner type
        // (e.g. Point*, Point~, Point^).
        const element* var_elem = dynamic_cast<const element*>(&var);

        std::shared_ptr<type> resolved;
        if (type::is_pointer(var.get_type())) {
            auto inner = resolve_inner_type(var.get_type()->get_subtype(), var_elem);
            if (inner && type::is_resolved(inner)) resolved = type::make_pinned_pointer(strip_ref_array(inner));
        } else if (type::is_link(var.get_type())) {
            auto inner = resolve_inner_type(var.get_type()->get_subtype(), var_elem);
            if (inner && type::is_resolved(inner)) resolved = type::make_pinned_link(strip_ref_array(inner));
        } else if (type::is_view(var.get_type())) {
            auto inner = resolve_inner_type(var.get_type()->get_subtype(), var_elem);
            if (inner && type::is_resolved(inner)) resolved = type::make_pinned_view(strip_ref_array(inner));
        } else if (type::is_reference(var.get_type())) {
            auto inner = resolve_inner_type(var.get_type()->get_subtype(), var_elem);
            if (inner && type::is_resolved(inner)) resolved = type::make_pinned_reference(inner);
        } else if (type::is_drain(var.get_type())) {
            auto inner = resolve_inner_type(var.get_type()->get_subtype(), var_elem);
            if (inner && type::is_resolved(inner)) resolved = type::make_pinned_drain(inner);
        } else if (auto sarr = std::dynamic_pointer_cast<sized_array_type>(var.get_type())) {
            auto inner = resolve_inner_type(sarr->get_subtype(), var_elem);
            if (!inner || !type::is_resolved(inner)) {
                if (auto unres_inner = std::dynamic_pointer_cast<unresolved_type>(sarr->get_subtype())) {
                    if (var_elem) {
                        if (auto tpl_agg = find_template_aggregate(unres_inner->type_id(), *var_elem)) {
                            if (auto arr_init = std::dynamic_pointer_cast<array_init_expression>(var.get_init_expr())) {
                                if (arr_init->is_uniform()) {
                                    for (size_t i = 0; i < arr_init->uniform_ctor_args().size(); ++i) {
                                        _replacement_expr = nullptr;
                                        arr_init->uniform_ctor_args()[i]->accept(*this);
                                        if (_replacement_expr) {
                                            arr_init->assign_uniform_ctor_arg(i, _replacement_expr);
                                            _replacement_expr = nullptr;
                                        }
                                    }
                                    auto ctad = resolve_ctad(tpl_agg, arr_init->uniform_ctor_args(), *var_elem, var_lexeme);
                                    if (ctad.success && ctad.concrete_struct_type) {
                                        inner = ctad.concrete_struct_type;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (inner && type::is_resolved(inner)) resolved = rewrap_like(sarr, inner);
        } else {
            resolved = resolve_type_chain(var.get_type(), var_elem);
        }

        // An addresser applied to a name denoting a callable re-addresses the
        // callable instead of wrapping it (`F&` == `&(int):bool`).
        resolved = _context->collapse_callable_addresser(resolved);

        if (resolved && type::is_resolved(resolved)) {
            var.set_type(resolved);
        } else {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F003), var_lexeme,
                "Internal error: variable '{}' has an unresolvable type that is not an unresolved_type instance; "
                "this indicates a compiler bug",
                {var.get_fq_name()});
        }
        return;
    }

    // Step 5: Handle plain unresolved_type via a 4-step fallback chain:

    // ── Template instantiation path ──────────────────────────────────
    // If the unresolved type carries AST template arguments (e.g. Box<int>),
    // try to instantiate the template before the regular resolution fallback.
    if (unres_type->has_template_args()) {
        const element* var_elem = dynamic_cast<const element*>(&var);
        if (var_elem) {
            auto tpl_resolved = try_instantiate_template_type(unres_type, *var_elem);
            if (tpl_resolved && (type::is_resolved(tpl_resolved)
                || std::dynamic_pointer_cast<struct_type>(tpl_resolved))) {
                var.set_type(tpl_resolved);
                return;
            }
        }
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_VAR_TYPE_UNRESOLVED), var_lexeme,
            "Unknown type '{}' for variable '{}': cannot resolve its template arguments",
            {unres_type->type_id().to_string(), var.get_fq_name()});
    }

    // Step 5a: Qualified name resolution from root namespace (resolve_type_by_name)
    // Plain unresolved_type: qualified name resolution
    std::shared_ptr<type> resolved;
    if (unres_type->type_id().has_root_prefix()) {
        resolved = resolve_type_from_root(unres_type->type_id().without_root_prefix());
    } else {
        // Walk up from the variable's scope (preferred) or root namespace for global variables
        const element* var_elem = dynamic_cast<const element*>(&var);
        if (var_elem) {
            resolved = resolve_type_by_name(unres_type->type_id(), *var_elem);
            // A nested clone can be found before its LLVM layout has been
            // materialized, especially when its enclosing specialization was
            // created by the declaration resolver.
            if (auto nested_type = std::dynamic_pointer_cast<struct_type>(resolved);
                nested_type && !nested_type->is_resolved()) {
                auto nested = nested_type->get_struct();
                if (nested && nested->is_instantiation() && nested->is_nested()
                    && !nested->is_imported()) {
                    std::unordered_set<struct_type*> in_progress;
                    _context->resolve_struct_type(nested_type, in_progress);
                }
            }
        }
        if ((!resolved || !type::is_resolved(resolved)) && !unres_type->get_definition_namespace()) {
            auto root_ns = _unit.get_root_namespace();
            if (root_ns) {
                resolved = resolve_type_by_name(unres_type->type_id(), *root_ns);
            }
        }
    }
    if ((!resolved || !type::is_resolved(resolved)) && !unres_type->get_definition_namespace()) {
        // Step 5b: Primitive type lookup via context->from_string
        // Fall back to context->from_string (handles primitive types by string)
        resolved = _context->from_string(unres_type->type_id());
    }
    if ((!resolved || !type::is_resolved(resolved)) && !unres_type->get_definition_namespace()) {
        // Fall back to imported aggregates
        // Step 5c: Imported aggregate lookup (get_or_create_imported_aggregate)
        auto imported_agg = _unit.get_or_create_imported_aggregate(
            unres_type->type_id(), _context);
        if (imported_agg && imported_agg->get_struct_type()) {
            resolved = imported_agg->get_struct_type();
        }
    }
    if ((!resolved || !type::is_resolved(resolved)) && !unres_type->get_definition_namespace()) {
        // Fall back to imported enums
        // Step 5d: Imported enum lookup (get_or_create_imported_enum)
        auto imported_en = _unit.get_or_create_imported_enum(
            unres_type->type_id(), _context);
        if (imported_en && imported_en->get_enum_type()) {
            resolved = imported_en->get_enum_type();
        }
    }
    if ((!resolved || !type::is_resolved(resolved)) && !unres_type->get_definition_namespace()) {
        // Step 5e: Union type lookup (search all namespaces for a union with this name)
        auto type_name = unres_type->type_id();
        std::vector<std::string> parts;
        for (size_t i = 0; i < type_name.size(); ++i) {
            parts.push_back(type_name[i]);
        }
        // Navigate to the correct namespace and find the union
        auto ns = _unit.get_root_namespace();
        for (size_t i = 0; ns && i + 1 < parts.size(); ++i) {
            ns = ns->get_child_namespace(parts[i]);
        }
        if (ns && !parts.empty()) {
            for (auto& [uname, udef] : ns->unions()) {
                if (uname == parts.back()) {
                    resolved = udef->get_struct_type();
                    break;
                }
            }
        }
    }
    if (!resolved || !type::is_resolved(resolved)) {
        // Step 5f: Class Template Argument Deduction (CTAD) for variable definition
        const element* var_elem = dynamic_cast<const element*>(&var);
        if (var_elem) {
            if (auto tpl_agg = find_template_aggregate(unres_type->type_id(), *var_elem)) {
                if (auto ctor_inv = std::dynamic_pointer_cast<constructor_invocation_expression>(var.get_init_expr())) {
                    for (size_t i = 0; i < ctor_inv->arguments().size(); ++i) {
                        _replacement_expr = nullptr;
                        ctor_inv->arguments()[i]->accept(*this);
                        if (_replacement_expr) {
                            ctor_inv->assign_argument(i, _replacement_expr);
                            _replacement_expr = nullptr;
                        }
                    }
                    auto ctad = resolve_ctad(tpl_agg, ctor_inv->arguments(), *var_elem, var_lexeme);
                    if (ctad.success && ctad.concrete_struct_type) {
                        resolved = ctad.concrete_struct_type;
                    } else if (!ctad.failure_reason.empty()) {
                        throw_error(static_cast<unsigned int>(k::diag::template_diag::ERR_CTAD_NO_MATCH), var_lexeme,
                            "Class template argument deduction failed for variable '{}': {}",
                            {var.get_fq_name(), ctad.failure_reason});
                    }
                } else if (auto init_expr = var.get_init_expr()) {
                    _replacement_expr = nullptr;
                    init_expr->accept(*this);
                    if (_replacement_expr) {
                        var.set_init_expr(_replacement_expr);
                        init_expr = _replacement_expr;
                        _replacement_expr = nullptr;
                    }
                    if (init_expr->get_type()) {
                        auto init_type = type::canonical(type::remove_const(init_expr->get_type()));
                        if (type::is_reference(init_type)) {
                            init_type = type::canonical(type::remove_const(std::dynamic_pointer_cast<reference_type>(init_type)->get_subtype()));
                        }
                        if (auto st = std::dynamic_pointer_cast<struct_type>(init_type)) {
                            if (st->get_struct() && st->get_struct()->has_tpl_args() &&
                                st->get_struct()->get_tpl_base_name() == tpl_agg->get_short_name()) {
                                resolved = st;
                            }
                        }
                    }
                }
            }
        }
    }
    if (!resolved || !type::is_resolved(resolved)) {
        // Step 6: If all resolution attempts fail, throw a diagnostic error
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_VAR_TYPE_UNRESOLVED), var_lexeme,
            "Unknown type '{}' for variable '{}': no type with this name could be found in scope",
            {unres_type->type_id().to_string(), var.get_fq_name()});
    } else {
        var.set_type(resolved);
    }
}


// ── Per-type-category validation helpers ──────────────────────────────────────

/**
 * Validate the initialisation of a variable with a primitive type (int, float, bool, etc.).
 *
 * Preconditions:
 *   - ctx.var has a resolved primitive type.
 *   - ctx.init_expr may be null (no explicit init) or contain one or more arguments.
 *
 * Postconditions:
 *   - If no init expression: accepted (zero-filled by default).
 *   - If a single init expression is provided, it is adapted (cast-inserted if needed) to match
 *     the variable's type; the init_expr argument is updated in place.
 *   - If multiple init expressions are provided, a diagnostic error is thrown.
 *
 * Steps:
 *   1. No init → accept (zero-init).
 *   2. Multiple init args → error.
 *   3. Single init arg → call adapt_type to insert implicit cast if needed.
 */
void type_reference_resolver::validate_primitive_variable(var_init_context& ctx) {
    // Step 1: No init → accept (zero-init)
    if (!ctx.init_expr || ctx.init_expr->empty()) {
        // If no explicit initialization, let's have 0-filled initialization:
    } else if (ctx.init_expr->size() > 1) {
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_VAR_INIT_TYPE_MISMATCH), ctx.var_lexeme,
            "Variable '{}' of primitive type '{}' can only be initialised with a single expression, "
            "but {} were provided",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
             std::to_string(ctx.init_expr->size())});
    } else if (auto expr = ctx.init_expr->argument(0)) {
        // Align init expr type to variable type
        auto cast = adapt_type(expr, ctx.var_type);
        if (!cast) {
            // The initialiser cannot be implicitly converted to the variable's
            // primitive/enum type. Report a type mismatch instead of silently
            // accepting an incompatible initialisation (which would reinterpret
            // memory and produce garbage values or crashes at run time).
            throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_VAR_INIT_TYPE_MISMATCH), ctx.var_lexeme,
                "Incompatible types in initialisation of variable '{}': "
                "the initialiser of type '{}' cannot be implicitly converted to the target type '{}'; "
                "use an explicit cast if a narrowing conversion is intended",
                {ctx.var.get_fq_name(),
                 expr->get_type() ? expr->get_type()->to_string() : "?",
                 ctx.var_type ? ctx.var_type->to_string() : "?"});
        } else if (cast != expr) {
            // Casted, assign casted expression as return expr.
            // Step 3: Single init arg → call adapt_type to insert implicit cast if needed
            ctx.init_expr->assign_argument(0, cast);
        } else {
            // Compatible type, no need to cast.
        }
    } else {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F004), ctx.var_lexeme,
            "Variable '{}' of primitive type '{}' has an empty initialisation expression list; "
            "this is an internal inconsistency",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?"});
    }
}


/**
 * Validate the initialisation of a variable with a struct (class/struct) type, resolving
 * constructor calls, direct copies and designated initialisers.
 *
 * Preconditions:
 *   - ctx.var has a resolved struct_type.
 *   - ctx.init_expr_base / ctx.init_expr hold the raw initialisation expressions from the AST.
 *
 * Postconditions:
 *   - On success, ctx.var.get_var_constructor() is set (or null for a direct aggregate copy),
 *     and init_expr arguments are adapted to match the selected constructor signature.
 *   - On failure, a diagnostic error is thrown.
 *
 * Steps:
 *   1. Check for designated struct init (delegated to visit_designated_struct_init_expression).
 *   2. For inner (non-static nested) structs: auto-prepend 'this' as __parent__ argument
 *      when the variable is declared inside a method of the enclosing struct.
 *   3. Detect direct struct copy (single arg of same struct type, by value or by ref):
 *      set null constructor to signal aggregate store in impl_gen.
 *   4. Otherwise, find the best matching constructor via overload resolution
 *      (get_best_matching_constructor), check visibility, and set it on the variable.
 */
void type_reference_resolver::validate_struct_variable(var_init_context& ctx) {
    auto st_type = std::dynamic_pointer_cast<struct_type>(ctx.var_type);

    // Step 1: Check for designated struct init (delegated to visit_designated_struct_init_expression)
    // Check for designated struct init first
    auto desig_init = std::dynamic_pointer_cast<designated_struct_init_expression>(ctx.init_expr_base);
    if (desig_init) {
        // Designated struct init — resolve handled in visit_designated_struct_init_expression
        desig_init->accept(*this);
        return;
    }

    // Structure, try to find the right constructor
    auto struct_model = st_type->get_struct();

    // Union types have no aggregate/constructor — skip constructor resolution.
    if (!struct_model) {
        // Compile-time check: all union alternatives must be copyable when
        // initializing from an lvalue (not a prvalue/temporary).
        // For `T var = expr;`, the init is a constructor invocation with expr as argument.
        // Check the argument's type to determine if it's an lvalue copy.
        std::shared_ptr<expression> init_arg = nullptr;
        if (ctx.init_expr && ctx.init_expr->arguments().size() == 1) {
            init_arg = ctx.init_expr->argument(0);
        } else if (ctx.init_expr_base && !std::dynamic_pointer_cast<constructor_invocation_expression>(ctx.init_expr_base)) {
            init_arg = ctx.init_expr_base;
        }
        if (init_arg && !std::dynamic_pointer_cast<temporary_construction_expression>(init_arg)) {
            auto init_type = init_arg->get_type();
            // TODO: Drain expressions (#source) are currently adapted to reference
            // types during resolution. See TODO.md for details.
            bool is_lvalue = type::is_reference(init_type);
            if (is_lvalue) {
                if (auto issue = check_union_copyable(st_type, _unit.get_root_namespace());
                    issue.has_value()) {
                    throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                        ctx.var_lexeme,
                        "Cannot copy union '{}': {} Add a copy constructor to the alternative type or avoid copying the union.",
                        {st_type->to_string(), *issue});
                }
            }
        }
        // Null constructor signals that codegen should handle default init (zero-init + discriminant=0).
        ctx.var.set_var_constructor(nullptr);
        if (ctx.init_expr) {
            // The initializer visitor already resolved and adapted the payload.
            // Revisiting representation casts erases their nominal expression types.
            ctx.init_expr->set_constructor(nullptr);
        }
        return;
    }

    std::vector<std::shared_ptr<expression>> ctor_args =
        ctx.init_expr ? ctx.init_expr->arguments() : std::vector<std::shared_ptr<expression>>{};

    if (auto scope = dynamic_cast<const element*>(&ctx.var)) {
        ctor_args = bind_inner_constructor_arguments(struct_model, std::move(ctor_args), *scope);
        if (ctx.init_expr) ctx.init_expr->arguments(ctor_args);
    }

    // Step 3: Detect direct struct copy (single arg of same struct type, by value or by ref)
    // Direct struct copy: if single arg has the same struct type (by value or by ref),
    // allow direct aggregate copy without a constructor.
    bool handled_as_direct_copy = false;
    if (ctor_args.size() == 1) {
        auto arg_type = ctor_args[0]->get_type();
        // Aliases are nominal only: a copy from an alias of the same struct is
        // still a direct struct copy.
        auto arg_type_nc = type::canonical(type::remove_const(arg_type));
        bool is_direct_copy = false;
        bool is_lvalue_copy = false;
        // Check bare struct type (rvalue from function return)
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
            if (is_lvalue_copy && struct_model) {
                auto copy_ctor = struct_model->get_copy_constructor();
                if (copy_constructors_require_binding_checks(*struct_model)) {
                    auto [selected, adapted] = get_best_matching_constructor(
                        copy_constructors_of(*struct_model), ctor_args, true, ctx.var_lexeme);
                    if (auto var_elem = dynamic_cast<const element*>(&ctx.var))
                        check_constructor_visibility(*selected, *var_elem);
                    check_call_contract(*selected, ctx.var_lexeme,
                                        dynamic_cast<const element*>(&ctx.var));
                    ctx.var.set_var_constructor(selected);
                    if (ctx.init_expr) {
                        ctx.init_expr->set_constructor(selected);
                        ctx.init_expr->arguments(adapted);
                    }
                    return;
                }
                if (!std::dynamic_pointer_cast<temporary_construction_expression>(ctor_args[0])
                    && scalar_union_wrapper(struct_model, _unit.get_root_namespace())) {
                    check_union_payload_copy_contract(st_type,
                        type::is_const(arg_type_nc->get_subtype()), ctx.var_lexeme);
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
                        ctx.var_lexeme,
                        "Type '{}' is not copyable: variable initialisation from a lvalue requires a copy constructor{}",
                        {st_type->to_string(), class_copy_opt_in_advice(st_type, _unit.get_root_namespace())});
                }
            }
            // Direct copy: null constructor signals value copy in impl_gen (emit_value_copy_or_move)
            ctx.var.set_var_constructor(nullptr);
            if (ctx.init_expr) {
                ctx.init_expr->set_constructor(nullptr);
                ctx.init_expr->arguments(ctor_args);
            }
            handled_as_direct_copy = true;
        }
    }

    // Step 4: Otherwise, find the best matching constructor via overload resolution (get_best_matching_construc...
    if (!handled_as_direct_copy) {
        auto [best_constructor, adapted_args] = get_best_matching_constructor(struct_model->constructors(), ctor_args);
        if (!best_constructor) {
            throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_VAR_INIT_ARG_MISMATCH), ctx.var_lexeme,
                "No matching constructor found for variable '{}' of type '{}': "
                "none of the available constructors can be called with the provided arguments",
                {ctx.var.get_fq_name(), st_type->to_string()});
        } else {
            // Check constructor visibility from the variable's declaration site
            if (auto var_elem = dynamic_cast<const element*>(&ctx.var)) {
                check_constructor_visibility(*best_constructor, *var_elem);
            }
            check_call_contract(*best_constructor, ctx.var_lexeme,
                                dynamic_cast<const element*>(&ctx.var));
            ctx.var.set_var_constructor(best_constructor);
            if (ctx.init_expr) {
                ctx.init_expr->set_constructor(best_constructor);
                ctx.init_expr->arguments(adapted_args);
            }
        }
    }
}


/**
 * Validate the initialisation of a reference variable (T&), including the special case of
 * references to sized arrays (T[N]&).
 *
 * Preconditions:
 *   - ctx.var has a resolved reference_type.
 *   - ctx.init_expr holds the raw initialisation expression(s).
 *
 * Postconditions:
 *   - On success, the initialisation expression is verified to be a compatible lvalue reference.
 *     If the referenced types are related by inheritance, a cast expression is inserted.
 *   - On failure, a diagnostic error is thrown.
 *
 * Steps:
 *   Case A — ref to sized array (T[N]&):
 *     1. Require exactly one initialiser.
 *     2. The initialiser must be a reference to a sized array.
 *     3. Element types must match exactly.
 *   Case B — plain reference (T&):
 *     1. Initialisation is mandatory (references cannot be left unbound).
 *     2. Only one initialiser expression is allowed.
 *     3. The initialiser must be a reference (lvalue), not a bare value.
 *     4. Type compatibility check: exact match or inheritance cast (upcast/downcast).
 */
void type_reference_resolver::validate_reference_variable(var_init_context& ctx) {
    auto ref_var_type = std::dynamic_pointer_cast<reference_type>(ctx.var_type);
    auto ref_sub = ref_var_type->get_subtype();

    // ------------------------------------------------------------------
    // Case A: ref to sized array (T[N]&)
    // ------------------------------------------------------------------
    if (type::is_sized_array(ref_sub)) {
        auto dest_arr = std::dynamic_pointer_cast<sized_array_type>(ref_sub);
        // Case A, step 1: Require exactly one initialiser
        if (!ctx.init_expr || ctx.init_expr->empty()) {
            throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_REF_VAR_NEEDS_INIT), ctx.var_lexeme,
                "Array reference variable '{}' of type '{}' must be initialised at its declaration; "
                "an array reference cannot be left unbound",
                {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?"});
            return;
        }
        if (ctx.init_expr->size() > 1) {
            throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_REF_VAR_INCOMPATIBLE_INIT), ctx.var_lexeme,
                "Array reference variable '{}' of type '{}' must be initialised with exactly one "
                "expression, but {} were provided",
                {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
                 std::to_string(ctx.init_expr->size())});
            return;
        }
        auto arg = ctx.init_expr->argument(0);
        auto arg_type = arg ? arg->get_type() : nullptr;
        // Case A, step 2: The initialiser must be a reference to a sized array
        // Initialiser must be a reference to a sized array of the same element type.
        if (!arg_type || !type::is_reference(arg_type)) {
            throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_REF_VAR_WRONG_SUBTYPE), ctx.var_lexeme,
                "Array reference variable '{}' of type '{}' must be initialised with an array "
                "reference (lvalue), but the initialiser has type '{}' which is not a reference",
                {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
                 arg_type ? arg_type->to_string() : "?"});
            return;
        }
        auto arg_ref = std::dynamic_pointer_cast<reference_type>(arg_type);
        auto arg_sub = arg_ref->get_subtype();
        auto src_arr = std::dynamic_pointer_cast<sized_array_type>(arg_sub);
        if (!type::is_sized_array(arg_sub)) {
            throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_REF_VAR_CONST_MISMATCH), ctx.var_lexeme,
                "Array reference variable '{}' of type '{}' can only be initialised from another "
                "array reference, but the initialiser refers to type '{}' which is not a sized array",
                {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
                 arg_sub ? arg_sub->to_string() : "?"});
            return;
        }
        // Case A, step 3: Element types must match exactly
        // Element types must match exactly.
        if (!type::are_equal(dest_arr->get_subtype(), src_arr->get_subtype())) {
            throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_REF_VAR_MULTIPLE_INIT), ctx.var_lexeme,
                "Array reference variable '{}' of type '{}' cannot be initialised from an array of "
                "type '{}': element types must match exactly",
                {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
                 arg_type ? arg_type->to_string() : "?"});
            return;
        }
        // Validation OK
        return;
    }

    // ------------------------------------------------------------------
    // Case B: plain reference (non-array), e.g.  int&
    // ------------------------------------------------------------------

    // Case B, step 1: Initialisation is mandatory (references cannot be left unbound)
    if (!ctx.init_expr || ctx.init_expr->empty()) {
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_STRUCT_VAR_NO_CTOR), ctx.var_lexeme,
            "Reference variable '{}' of type '{}' must be initialised at its declaration: "
            "a reference is an alias for an existing object and cannot be left unbound",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?"});
        return;
    }

    // Case B, step 2: Only one initialiser expression is allowed
    if (ctx.init_expr->size() > 1) {
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_STRUCT_VAR_CTOR_AMBIGUOUS), ctx.var_lexeme,
            "Reference variable '{}' of type '{}' must be initialised with exactly one expression, "
            "but {} were provided",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
             std::to_string(ctx.init_expr->size())});
        return;
    }

    auto arg = ctx.init_expr->argument(0);
    if (!arg) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F018), ctx.var_lexeme,
            "Reference variable '{}': initialisation argument is null; "
            "this is an internal compiler inconsistency",
            {ctx.var.get_fq_name()});
        return;
    }

    auto arg_type = arg->get_type();

    // Case B, step 3: The initialiser must be a reference (lvalue), not a bare value.
    // Exception: object-backed enum → const T& is allowed (the backing table provides an lvalue).
    if (!type::is_reference(arg_type)) {
        // Check: is this an object-backed enum being assigned to const T& where T is the object type?
        auto arg_enum = std::dynamic_pointer_cast<enum_type>(type::remove_const(arg_type));
        if (arg_enum && arg_enum->is_object_backed()) {
            auto obj_type = arg_enum->get_object_type();
            auto ref_sub_nc = type::remove_const(ref_sub);
            if (obj_type && ref_sub_nc == obj_type) {
                // Adapt: enum → const T& via table GEP cast
                auto adapted = adapt_type(arg, ctx.var_type);
                if (adapted) {
                    ctx.init_expr->assign_argument(0, adapted);
                    return;  // Adaptation succeeded; no further validation needed
                }
            }
        }
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_STRUCT_VAR_CTOR_ARG_MISMATCH), ctx.var_lexeme,
            "Reference variable '{}' of type '{}' must be initialised with a reference (an addressable "
            "object), but the initialiser has type '{}' which is not a reference; "
            "you cannot bind a reference to a temporary or rvalue",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
             arg_type ? arg_type->to_string() : "?"});
        return;
    }

    // Case B, step 4: Type compatibility check: exact match or inheritance cast
    auto arg_ref = std::dynamic_pointer_cast<reference_type>(arg_type);
    auto arg_sub = arg_ref ? arg_ref->get_subtype() : nullptr;
    auto var_sub = ref_var_type->get_subtype();

    // Unprefixed string-literal initialiser: allow it to adopt the variable's
    // element encoding (e.g. `s : const unsigned byte[] = "…"`) by re-typing a
    // clone of the literal, then let the normal reference binding proceed.
    if (auto ve = std::dynamic_pointer_cast<value_expression>(arg)) {
        if (var_sub && ve->is_literal()
            && std::holds_alternative<lex::string>(ve->any_literal())
            && ve->any_literal().get<lex::string>().enc == lex::literal_encoding::unspecified) {
            auto velem = type::remove_const(var_sub);
            if (auto varr = std::dynamic_pointer_cast<array_type>(velem)) {
                auto prim = std::dynamic_pointer_cast<primitive_type>(type::remove_const(varr->get_subtype()));
                std::optional<lex::literal_encoding> ne;
                if (prim && prim->get_type() == primitive_type::UNSIGNED_BYTE) {
                    ne = lex::literal_encoding::utf8;
                } else if (prim && prim->get_type() == primitive_type::UNSIGNED_SHORT) {
                    ne = lex::literal_encoding::utf16;
                }
                if (ne) {
                    auto cloned = std::dynamic_pointer_cast<value_expression>(ve->clone());
                    cloned->set_literal_encoding(*ne);
                    cloned->set_type(_context->from_literal(cloned->any_literal()));
                    ctx.init_expr->assign_argument(0, cloned);
                    arg = cloned;
                    arg_type = cloned->get_type();
                    arg_ref = std::dynamic_pointer_cast<reference_type>(arg_type);
                    arg_sub = arg_ref ? arg_ref->get_subtype() : nullptr;
                }
            }
        }
    }

    if (!arg_sub || !var_sub) {
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_STRUCT_VAR_CTOR_NOT_FOUND), ctx.var_lexeme,
            "Reference variable '{}' of type '{}' cannot be bound to an expression of type '{}': "
            "the referenced type must match exactly",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
             arg_type ? arg_type->to_string() : "?"});
        return;
    }

    // Case B, step 5: Const-compatibility. A mutable reference cannot alias a
    // const source (would allow mutating a const object); a const reference
    // may always bind to a mutable or const source (const promotion).
    if (type::is_const(arg_sub) && !type::is_const(var_sub)) {
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_REF_VAR_CONST_MISMATCH), ctx.var_lexeme,
            "Cannot bind mutable reference variable '{}' of type '{}' to a const expression of type '{}': "
            "this would allow modification of a const object through the mutable reference",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
             arg_type ? arg_type->to_string() : "?"});
        return;
    }

    // Compare/cast on the const-stripped subtypes: const-ness itself is not part
    // of the identity/inheritance check (handled above), only the underlying type is.
    auto arg_sub_nc = type::remove_const(arg_sub);
    auto var_sub_nc = type::remove_const(var_sub);

    if (!type::are_equal(arg_sub_nc, var_sub_nc)) {
        auto adapted = adapt_type(arg, ctx.var_type);
        if (adapted) {
            ctx.init_expr->assign_argument(0, adapted);
            return;
        }
        bool ok = check_and_insert_inheritance_cast(
            arg_sub_nc, var_sub_nc, arg, ctx.var_type,
            [&](std::shared_ptr<expression> e) { ctx.init_expr->assign_argument(0, e); },
            /*null_is_fatal=*/true);
        if (!ok) {
            throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_STRUCT_VAR_CTOR_NOT_FOUND), ctx.var_lexeme,
                "Reference variable '{}' of type '{}' cannot be bound to an expression of type '{}': "
                "the referenced type must match exactly",
                {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
                 arg_type ? arg_type->to_string() : "?"});
            return;
        }
    }
}


/**
 * Validate the initialisation of a pointer variable (T*), checking const-compatibility
 * and pointed-type compatibility (including inheritance casts).
 *
 * Preconditions:
 *   - ctx.var has a resolved pointer_type.
 *   - ctx may or may not have a single init argument (no init → silently accepted).
 *
 * Postconditions:
 *   - If the initialiser is null or absent: accepted without checks.
 *   - If the pointed types are compatible: accepted, with an inheritance cast inserted if needed.
 *   - If const-mutable incompatibility or unrelated types: a diagnostic error is thrown.
 *
 * Steps:
 *   1. No init argument → return (pointers default to null).
 *   2. Null literal → return (always valid).
 *   3. Unwrap ref and owner wrappers from the argument type.
 *   4. Extract the source sub-type from the indirection (pointer/link/view/owner).
 *   5. Check const-compatibility: mutable pointer from const source → error.
 *   6. Check type compatibility: exact match or inheritance cast (upcast/downcast).
 */
void type_reference_resolver::validate_pointer_variable(var_init_context& ctx) {
    // Pointer variable (*): validate const-compatibility of initializer and type compatibility.
    if (!ctx.has_single_init_arg()) return;
    auto arg = ctx.get_single_init_arg();
    if (!arg) return;

    // Step 1: No init argument → return (pointers default to null)
    // Null literal is always compatible with any pointer type — skip type checks.
    bool is_null_init = type::is_null(arg->get_type());
    if (!is_null_init) {
        if (auto ve = std::dynamic_pointer_cast<value_expression>(arg)) {
            is_null_init = std::holds_alternative<std::nullptr_t>(ve->get_value())
                           || (ve->is_literal() && std::holds_alternative<lex::null>(ve->any_literal()));
        }
    }
    if (is_null_init) return;

    // Step 2: Null literal → return (always valid)
    auto arg_type = arg->get_type();
    auto effective_arg = arg_type;
    if (type::is_reference(arg_type)) {
        effective_arg = std::dynamic_pointer_cast<reference_type>(arg_type)->get_subtype();
    }
    // Also accept owner as source
    if (auto own_t = std::dynamic_pointer_cast<owner_type>(effective_arg)) {
        effective_arg = own_t->get_owned_type()->get_pointer();
    }
    auto tgt_ptr = std::dynamic_pointer_cast<pointer_type>(ctx.var_type);
    std::shared_ptr<type> src_sub;
    if (auto src_ptr = std::dynamic_pointer_cast<pointer_type>(effective_arg)) {
        src_sub = src_ptr->get_subtype();
    } else if (auto src_lnk = std::dynamic_pointer_cast<link_type>(effective_arg)) {
        src_sub = src_lnk->get_linked_type();
    } else if (auto src_view = std::dynamic_pointer_cast<view_type>(effective_arg)) {
        src_sub = src_view->get_viewed_type();
    } else if (auto src_own = std::dynamic_pointer_cast<owner_type>(effective_arg)) {
        src_sub = src_own->get_owned_type();
    }
    if (!tgt_ptr || !src_sub) return;

    // Step 3: Unwrap ref and owner wrappers from the argument type
    auto tgt_sub = tgt_ptr->get_subtype();
    if (type::is_const(src_sub) && !type::is_const(tgt_sub)) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_GEN_FUNC_OVERLOAD_AMBIGUOUS), ctx.var_lexeme,
            // Step 5: Check const-compatibility: mutable pointer from const source → error
            "Cannot initialise a pointer-to-mutable ('{}') from a pointer-to-const ('{}'): "
            "this would allow modification of a const object through the mutable pointer",
            {ctx.var_type->to_string(), arg_type ? arg_type->to_string() : "?"});
    }
    auto src_sub_nc = type::remove_const(src_sub);
    auto tgt_sub_nc = type::remove_const(tgt_sub);
    if (!type::are_equal(src_sub_nc, tgt_sub_nc)) {
        auto adapted = adapt_type(arg, ctx.var_type);
        if (adapted) {
            ctx.assign_single_init_arg(adapted);
            return;
        }
        // Step 6: Check type compatibility: exact match or inheritance cast (upcast/downcast)
        bool ok = check_and_insert_inheritance_cast(
            src_sub_nc, tgt_sub_nc, arg, ctx.var_type,
            [&](std::shared_ptr<expression> e) { ctx.assign_single_init_arg(e); },
            /*null_is_fatal=*/false);
        if (!ok) {
            throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_POINTER_VAR_INIT_MISMATCH), ctx.var_lexeme,
                "Pointer variable '{}' of type '{}' cannot be initialised from an expression of type '{}': "
                "the pointed types are incompatible (no inheritance relationship)",
                {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
                 arg_type ? arg_type->to_string() : "?"});
            return;
        }
    }
}


/**
 * Validate the initialisation of a link variable (T~), a non-null rebindable indirection.
 *
 * Preconditions:
 *   - ctx.var has a resolved link_type.
 *   - A link must always be initialised (non-null guarantee).
 *
 * Postconditions:
 *   - On success, the init expression is validated and potentially wrapped with an inheritance cast.
 *   - On failure (missing init, non-indirection source, const mismatch, incompatible types),
 *     a diagnostic error is thrown.
 *
 * Steps:
 *   1. Require exactly one initialiser (links cannot be left unbound).
 *   2. The initialiser must be an indirection type (reference, link, view, pointer, or owner).
 *   3. Check const-compatibility: link-to-mutable from const source → error.
 *   4. Emit a warning if initialising from a nullable source (view, pointer, or owner).
 *   5. Check type compatibility: exact match or inheritance cast (upcast/downcast).
 */
void type_reference_resolver::validate_link_variable(var_init_context& ctx) {
    // Link variable (~): validate const-compatibility of initializer (for rebind semantics).
    auto link_var_type = std::dynamic_pointer_cast<link_type>(ctx.var_type);

    // Step 1: Require exactly one initialiser (links cannot be left unbound)
    if (!ctx.has_single_init_arg()) {
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_LINK_VAR_NEEDS_INIT), ctx.var_lexeme,
            "Link variable '{}' of type '{}' must be initialised at its declaration: "
            "a link is non-null and cannot be left unbound",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?"});
        return;
    }
    auto arg = ctx.get_single_init_arg();
    if (!arg) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F019), ctx.var_lexeme,
            "Link variable '{}': initialisation argument is null; "
            "this is an internal compiler inconsistency",
            {ctx.var.get_fq_name()});
        return;
    }
    auto arg_type = arg->get_type();
    // The initialiser must provide an address: reference, link, view, pointer or owner.
    if (!type::is_any_indirection(arg_type) && !type::is_owner(arg_type)) {
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_LINK_VAR_INIT_MISMATCH), ctx.var_lexeme,
            "Link variable '{}' of type '{}' must be initialised with an addressable expression "
            "(reference, link, view, pointer or owner), but the initialiser has type '{}' "
            "which is not an indirection type",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
             arg_type ? arg_type->to_string() : "?"});
        return;
    }
    // Const-compatibility: link-to-mutable cannot be init from link/pointer/ref-to-const
    {
        auto link_sub = link_var_type->get_linked_type();
        std::shared_ptr<type> src_pointed_type = extract_indirection_subtype(arg_type);
        if (!src_pointed_type && type::is_const(arg_type)) {
            src_pointed_type = arg_type;
        }
        if (src_pointed_type && type::is_const(src_pointed_type) && !type::is_const(link_sub)) {
            throw_error(static_cast<unsigned int>(k::diag::operator_diag::ERR_OVERLOAD_ARG_TYPE_MISMATCH), ctx.var_lexeme,
                "Cannot initialise link-to-mutable ('{}') from a const source (type '{}'): "
                "this would allow modification of a const object",
                {ctx.var_type->to_string(), arg_type ? arg_type->to_string() : "?"});
        }
    }
    // If initialising from a nullable indirection (view, pointer or owner), emit a warning:
    if (type::is_nullable_indirection(arg_type) || type::is_owner(arg_type)) {
        auto diag = k::log::diagnostic::make_warning(static_cast<unsigned int>(k::diag::variable_diag::WARN_NARROWING_INIT),
            "Link variable '{}' of type '{}' is being initialised from a nullable source "
            "(type '{}'): a runtime null-check will be inserted",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
             arg_type ? arg_type->to_string() : "?"});
        logger_relay::report(diag);
    }
    // Type compatibility
    {
        auto link_sub_nc = type::remove_const(link_var_type->get_linked_type());
        auto src_pointed_nc = extract_indirection_subtype(arg_type);
        if (src_pointed_nc) src_pointed_nc = type::remove_const(src_pointed_nc);

        // Step 2: The initialiser must be an indirection type (reference, link, view, pointer, or owner)
        if (src_pointed_nc && !type::are_equal(src_pointed_nc, link_sub_nc)) {
            auto adapted = adapt_type(arg, ctx.var_type);
            if (adapted) {
                ctx.assign_single_init_arg(adapted);
                return;
            }
            // Step 5: Check type compatibility: exact match or inheritance cast (upcast/downcast)
            bool ok = check_and_insert_inheritance_cast(
                src_pointed_nc, link_sub_nc, arg, ctx.var_type,
                [&](std::shared_ptr<expression> e) { ctx.assign_single_init_arg(e); },
                /*null_is_fatal=*/true);
            if (!ok) {
                throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_LINK_VAR_WRONG_TYPE), ctx.var_lexeme,
                    "Link variable '{}' of type '{}' cannot be bound to an expression of type '{}': "
                    "the linked types are incompatible (no inheritance relationship)",
                    {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
                     arg_type ? arg_type->to_string() : "?"});
                return;
            }
        }
    }
}


/**
 * Validate the initialisation of a view variable (T^), an immutable (non-rebindable), nullable indirection.
 *
 * Preconditions:
 *   - ctx.var has a resolved view_type.
 *   - A view must be initialised at declaration (it cannot be rebound later).
 *
 * Postconditions:
 *   - On success, the init expression is validated and potentially wrapped with an inheritance cast.
 *   - On failure (missing init, non-indirection/non-null source, incompatible types),
 *     a diagnostic error is thrown.
 *
 * Steps:
 *   1. Require exactly one initialiser (views cannot be left unbound).
 *   2. Accept null literal as a valid initialiser.
 *   3. The initialiser must be an indirection or owner type if not null.
 *   4. Check type compatibility: exact match or inheritance cast (upcast/downcast).
 */
void type_reference_resolver::validate_view_variable(var_init_context& ctx) {
    // Step 1: Require exactly one initialiser (views cannot be left unbound)
    // Pinned variable (^): immutable (not rebindable after init), nullable.
    // Must be initialised at declaration; initialiser can be any indirection, owner or null.
    if (!ctx.has_single_init_arg()) {
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_VIEW_VAR_NEEDS_INIT), ctx.var_lexeme,
            "Pinned variable '{}' of type '{}' must be initialised at its declaration: "
            "a view indirection cannot be left unbound",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?"});
        return;
    }
    auto arg = ctx.get_single_init_arg();
    if (!arg) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01A), ctx.var_lexeme,
            "Pinned variable '{}': initialisation argument is null; "
            "this is an internal compiler inconsistency",
            {ctx.var.get_fq_name()});
        return;
    }
    auto arg_type = arg->get_type();
    bool is_null_init = type::is_null(arg_type);
    if (!is_null_init) {
        if (auto ve = std::dynamic_pointer_cast<value_expression>(arg)) {
            is_null_init = std::holds_alternative<std::nullptr_t>(ve->get_value());
        }
    }
    if (!is_null_init && !type::is_any_indirection(arg_type) && !type::is_owner(arg_type)) {
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_VIEW_VAR_INIT_MISMATCH), ctx.var_lexeme,
            "View variable '{}' of type '{}' must be initialised with an addressable expression "
            "(reference, link, view, pointer, owner or null), but the initialiser has type '{}' "
            "which is not an indirection type",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
             arg_type ? arg_type->to_string() : "?"});
        return;
    }
    if (!is_null_init && (type::is_any_indirection(arg_type) || type::is_owner(arg_type))) {
        auto view_var_type = std::dynamic_pointer_cast<view_type>(ctx.var_type);
        auto view_sub_nc = type::remove_const(view_var_type->get_viewed_type());

        // Step 2: Accept null literal as a valid initialiser
        auto src_pointed_nc = extract_indirection_subtype(arg_type);
        if (src_pointed_nc) src_pointed_nc = type::remove_const(src_pointed_nc);

        // Step 3: The initialiser must be an indirection or owner type if not null
        if (src_pointed_nc && !type::are_equal(src_pointed_nc, view_sub_nc)) {
            auto adapted = adapt_type(arg, ctx.var_type);
            if (adapted) {
                ctx.assign_single_init_arg(adapted);
                return;
            }
            // Step 4: Check type compatibility: exact match or inheritance cast (upcast/downcast)
            bool ok = check_and_insert_inheritance_cast(
                src_pointed_nc, view_sub_nc, arg, ctx.var_type,
                [&](std::shared_ptr<expression> e) { ctx.assign_single_init_arg(e); },
                /*null_is_fatal=*/false);
            if (!ok) {
                throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_VIEW_VAR_WRONG_TYPE), ctx.var_lexeme,
                    "View variable '{}' of type '{}' cannot be bound to an expression of type '{}': "
                    "the view types are incompatible (no inheritance relationship)",
                    {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
                     arg_type ? arg_type->to_string() : "?"});
                return;
            }
        }
    }
}


/**
 * Validate the initialisation of an owner variable (T!), which holds exclusive ownership
 * of a heap-allocated object.
 *
 * Preconditions:
 *   - ctx.var has a resolved owner_type.
 *   - An owner can optionally be left uninitialised (defaults to null).
 *
 * Postconditions:
 *   - On success, the init expression is validated; if the source is a ref<owner<T>>,
 *     it is wrapped in an owner_move_expression to express ownership transfer.
 *   - On failure (non-owner/non-null source, incompatible owned type), a diagnostic error is thrown.
 *
 * Steps:
 *   1. No init or null literal → accept (owner defaults to null).
 *   2. Unwrap ref<owner<T>> to owner<T> for type checks.
 *   3. Reject non-owner sources (only new-expression, another owner, or null are valid).
 *   4. Check owned-type compatibility: exact match or static upcast for polymorphic types.
 *   5. If source is ref<owner<T>>, wrap in owner_move_expression to transfer ownership.
 */
void type_reference_resolver::validate_owner_variable(var_init_context& ctx) {
    // Owner variable (!): owns a heap-allocated object.
    if (!ctx.has_single_init_arg()) return;
    auto arg = ctx.get_single_init_arg();
    if (!arg) return;

    // Step 1: No init or null literal → accept (owner defaults to null)
    auto arg_type = arg->get_type();
    // Accept: new_expression (owner<T>), null literal, or ref<owner<T>> / owner<compatible_T>
    bool is_null_init = type::is_null(arg_type);
    if (!is_null_init) {
        if (auto ve = std::dynamic_pointer_cast<value_expression>(arg)) {
            is_null_init = std::holds_alternative<std::nullptr_t>(ve->get_value());
        }
    }
    if (is_null_init) return;

    // Step 2: Unwrap ref<owner<T>> to owner<T> for type checks
    // Unwrap ref<owner<T>> to owner<T> for type checks
    auto effective_arg_type = arg_type;
    bool is_ref_owner = false;
    if (type::is_reference(arg_type)) {
        auto inner = std::dynamic_pointer_cast<reference_type>(arg_type)->get_subtype();
        if (type::is_owner(inner)) {
            effective_arg_type = inner;
            is_ref_owner = true;
        }
    }
    // Step 3: Reject non-owner sources (only new-expression, another owner, or null are valid)
    if (!type::is_owner(effective_arg_type)) {
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_OWNER_VAR_NEEDS_INIT), ctx.var_lexeme,
            "Owner variable '{}' of type '{}' must be initialised with a 'new' expression, "
            "another owner variable, or null, but the initialiser has type '{}' which is not "
            "an owner type",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
             arg_type ? arg_type->to_string() : "?"});
        return;
    }
    if (is_struct_owner_upcast(effective_arg_type, ctx.var_type)) {
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_OWNER_VAR_INIT_MISMATCH), ctx.var_lexeme,
            "Cannot convert a structure owner '{}' to a base structure owner '{}'",
            {effective_arg_type->to_string(), ctx.var_type->to_string()});
    }
    // Check owned-type compatibility
    bool needs_upcast = false;
    auto own_var = std::dynamic_pointer_cast<owner_type>(ctx.var_type);
    auto own_arg = std::dynamic_pointer_cast<owner_type>(effective_arg_type);
    if (own_var && own_arg) {
        auto var_sub = type::remove_const(own_var->get_owned_type());
        auto arg_sub = type::remove_const(own_arg->get_owned_type());
        if (!type::are_equal(var_sub, arg_sub)) {
            // Step 4: Check owned-type compatibility: exact match or static upcast for polymorphic types
            // Allow static upcast for polymorphic types
            auto src_st = std::dynamic_pointer_cast<struct_type>(arg_sub);
            auto tgt_st = std::dynamic_pointer_cast<struct_type>(var_sub);
            bool is_upcast = src_st && tgt_st &&
                src_st->get_struct() && tgt_st->get_struct() &&
                src_st->get_struct()->is_derived_from(tgt_st->get_struct());
            needs_upcast = is_upcast;
            // Allow sized array owner (T[N]!) to be assigned to unsized array owner (T[]!):
            // both have the same heap layout { i32 count, [0 x T] }, sized arrays just have
            // a compile-time-known count that the unsized representation tracks at runtime.
            if (!is_upcast) {
                auto src_arr = std::dynamic_pointer_cast<sized_array_type>(arg_sub);
                auto tgt_arr = std::dynamic_pointer_cast<array_type>(var_sub);
                bool is_sized_to_unsized = src_arr && tgt_arr && !tgt_arr->is_sized()
                    && type::are_equal(src_arr->get_subtype(), tgt_arr->get_subtype());
                if (!is_sized_to_unsized) {
                    throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_OWNER_VAR_INIT_MISMATCH), ctx.var_lexeme,
                        "Owner variable '{}' of type '{}' cannot be initialised from "
                        "an owner of incompatible type '{}'",
                        {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?",
                         arg_type ? arg_type->to_string() : "?"});
                    return;
                }
            }
        }
    }
    // Step 5: If source is ref<owner<T>>, wrap in owner_move_expression to transfer ownership
    // If the source is ref<owner<T>>, wrap it in owner_move_expression
    // (load + null source = transfer ownership)
    if (is_ref_owner) {
        auto move = owner_move_expression::make_shared(arg);
        move->set_type(effective_arg_type);
        ctx.assign_single_init_arg(move);
        arg = move;
    }
    // A derived owner stored as a base owner must point at the base subobject.
    // 'arg' is the current initialiser: the context keeps the original expression.
    if (needs_upcast) {
        auto target = type::remove_const(ctx.var_type);
        auto upcast = cast_expression::make_shared(arg, target);
        upcast->set_type(target);
        ctx.assign_single_init_arg(upcast);
    }
}


/**
 * Validate the initialisation of a sized array variable (T[N]).
 *
 * Steps:
 *   1. If a brace-init expression is present, delegate to visit_array_init_expression.
 *   2. If a non-brace explicit initialiser is present, emit an error.
 *   3. No initialiser → zero-init (always valid).
 */
void type_reference_resolver::validate_sized_array_variable(var_init_context& ctx) {
    // Step 1: If a brace-init expression is present, delegate to visit_array_init_expression
    // Sized array variable: int[N]
    auto arr_init = std::dynamic_pointer_cast<array_init_expression>(ctx.init_expr_base);
    if (arr_init) {
        // Array brace init — resolve handled in visit_array_init_expression
        arr_init->accept(*this);
        return;
    } else if (ctx.init_expr && !ctx.init_expr->empty()) {
        // Step 2: If a non-brace explicit initialiser is present, emit an error
        // Non-brace-init explicit initializer is not supported
        throw_error(static_cast<unsigned int>(k::diag::variable_diag::ERR_SIZED_ARRAY_INIT_MISMATCH), ctx.var_lexeme,
            "Array variable '{}' of type '{}' cannot have an explicit initialiser at declaration; "
            "use brace initialization syntax: arr : T[N] {{elem1, elem2, ...}}",
            {ctx.var.get_fq_name(), ctx.var_type ? ctx.var_type->to_string() : "?"});
        return;
    }
    auto array = std::dynamic_pointer_cast<sized_array_type>(ctx.var_type);
    if (!array->get_aggregate_leaf() || array->get_size() == 0) return;

    // Default construction must go through overload resolution, just like T()[N].
    // Zero-filled class storage is not a live object (in particular, it has no vptr).
    if (auto* var_element = dynamic_cast<element*>(&ctx.var)) {
        auto variable = std::dynamic_pointer_cast<variable_definition>(var_element->shared_as<element>());
        auto default_init = array_init_expression::make_uniform_shared(variable, {}, array->get_size());
        ctx.var.set_init_expr(default_init);
        default_init->accept(*this);
    }
}


} // namespace k::model::gen
