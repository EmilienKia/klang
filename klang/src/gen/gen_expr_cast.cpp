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
#include "gen_callable_helpers.hpp"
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
#include "../common/llvm_scope_exit.hpp"
#include <llvm/IR/Constants.h>
#include <llvm/IR/DataLayout.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/Intrinsics.h>
#include <unordered_set>
#include "../errors.hpp"
namespace k::model::gen {
// cast_expression, dynamic_cast, null_check

void type_reference_resolver::visit_cast_expression(cast_expression& expr) {
    auto target_type = expr.get_cast_type();
    if (target_type && !type::is_resolved(target_type)) {
        const element* scope_elem = !_function_stack.empty()
            ? static_cast<const element*>(_function_stack.back().get())
            : static_cast<const element*>(_unit.get_root_namespace().get());
        auto resolved = resolve_type_chain(target_type, scope_elem);
        if (resolved && !type::contains_unresolved(resolved)) {
            target_type = resolved;
            expr.set_cast_type(target_type);
        }
    }

    // Step 1: Resolve the target type first so it can be passed as expected type to sub_expr
    // ── Resolve the target type if it is not yet resolved ────────────────────
    // A `(Type)expr` cast produces an unresolved type for named types (struct/class/interface).
    // We must resolve it here before any validation.
    if (target_type && !type::is_resolved(target_type)) {
        // Step 1: try context::resolve_type — handles composite types (ptr<unresolved>, etc.)
        // and looks up structs in the context's _struct_types registry.
        auto resolved = _context->resolve_type(target_type);
        if (resolved && type::is_resolved(resolved)) {
            target_type = resolved;
            expr.set_cast_type(target_type);
        } else {
            // Step 2: for types not in context registry, use name-based resolution from root ns.
            // This handles types in namespaces or types that haven't been registered yet.
            auto resolve_by_name_composite = [&](const auto& self, const std::shared_ptr<type>& t) -> std::shared_ptr<type> {
                if (!t) return nullptr;
                if (type::is_resolved(t)) return t;
                if (auto unres = std::dynamic_pointer_cast<unresolved_type>(t)) {
                    if (auto already = unres->get_resolved()) return already;
                    auto root_ns = _unit.get_root_namespace();
                    if (root_ns) return resolve_type_by_name(unres->type_id(), *root_ns);
                    return nullptr;
                }
                auto sub = self(self, t->get_subtype());
                if (!sub || !type::is_resolved(sub)) return nullptr;
                if (type::is_pointer(t))   return sub->get_pointer();
                if (type::is_link(t))      return sub->get_link();
                if (type::is_view(t))    return sub->get_view();
                if (type::is_reference(t)) return sub->get_reference();
                if (type::is_const(t))     return sub->get_const();
                return nullptr;
            };
            auto resolved2 = resolve_by_name_composite(resolve_by_name_composite, target_type);
            if (resolved2 && type::is_resolved(resolved2)) {
                target_type = resolved2;
                expr.set_cast_type(target_type);
            } else {
                // Step 3: try resolve_type_chain which handles template types (e.g. OutputStream<byte>&)
                // and struct_type nodes whose LLVM types are not yet materialized.
                const element* scope_elem = !_function_stack.empty()
                    ? static_cast<const element*>(_function_stack.back().get())
                    : static_cast<const element*>(_unit.get_root_namespace().get());
                bool cast_target_resolved = false;
                if (scope_elem) {
                    auto resolved3 = resolve_type_chain(target_type, scope_elem);
                    if (resolved3 && !type::contains_unresolved(resolved3)) {
                        target_type = resolved3;
                        expr.set_cast_type(target_type);
                        cast_target_resolved = true;
                    }
                }
                if (!cast_target_resolved) {
                    throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_CAST_OPERATOR_NOT_FOUND), expr.first_lexeme(),
                        "Cannot resolve target type of explicit cast: '{}' is unknown in this scope",
                        {target_type ? target_type->to_string() : "?"});
                }
            }
        }
    }

    auto sub_expr = expr.sub_expr();
    _replacement_expr = nullptr;
    {
        target_scope scope(*this, target_type, target_context_kind::CAST_DESTINATION);
        sub_expr->accept(*this);
    }
    if (_replacement_expr) {
        expr.sub_expr() = _replacement_expr;
        sub_expr = _replacement_expr;
        _replacement_expr = nullptr;
    }

    auto source_type = sub_expr->get_type();
    if (is_struct_owner_upcast(source_type, target_type)) {
        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_CAST_INCOMPATIBLE), expr.first_lexeme(),
            "Cannot convert a structure owner '{}' to a base structure owner '{}'",
            {source_type->to_string(), target_type->to_string()});
    }

    // ── Alias / typedef casts ────────────────────────────────────────────────
    // A cast to or from an alias is valid exactly when the same cast between the
    // canonical (alias-free) types is valid: the alias layer is a pure renaming.
    // The cast is therefore rewritten on the canonical types — which is also what
    // code generation must see — while the expression keeps the declared type so
    // that the nominal identity of a typedef survives for the K-level checks.
    std::shared_ptr<type> declared_cast_type;
    {
        auto canon_tgt = type::canonical(target_type);
        auto canon_src = type::canonical(source_type);
        // Adapted casts retain a nominal expression type over a canonical target.
        // Repeated resolution must preserve that type without skipping validation.
        auto expression_type = expr.get_type();
        auto canon_expression = type::canonical(expression_type);
        if (expression_type != canon_expression
            && type::are_equal(canon_expression, canon_tgt)) {
            declared_cast_type = expression_type;
        }
        if (canon_tgt != target_type) {
            declared_cast_type = target_type;
            target_type = canon_tgt;
            expr.set_cast_type(canon_tgt);
        }
        if (canon_src != source_type) {
            auto strip = cast_expression::make_shared(sub_expr->shared_as<expression>(), canon_src);
            strip->set_type(canon_src);
            expr.assign(strip);
            sub_expr = expr.sub_expr();
            source_type = canon_src;
        }
    }

    auto indirection_subtype = [](const std::shared_ptr<type>& t) -> std::shared_ptr<type> {
        auto value_type = type::remove_const(t);
        if (auto ref = std::dynamic_pointer_cast<reference_type>(value_type)) {
            value_type = type::remove_const(ref->get_referenced_type());
        }
        if (auto ptr = std::dynamic_pointer_cast<pointer_type>(value_type)) return ptr->get_pointed_type();
        if (auto link = std::dynamic_pointer_cast<link_type>(value_type)) return link->get_linked_type();
        if (auto view = std::dynamic_pointer_cast<view_type>(value_type)) return view->get_viewed_type();
        return nullptr;
    };
    auto source_subtype = indirection_subtype(source_type);
    auto target_subtype = indirection_subtype(target_type);
    if (source_subtype && target_subtype &&
        type::is_const(source_subtype) && !type::is_const(target_subtype)) {
        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_CAST_INCOMPATIBLE), expr.first_lexeme(),
            "Explicit cast: cannot remove const qualification from '{}' to '{}'",
            {source_type->to_string(), target_type->to_string()});
    }

    if(source_type==target_type) {
        // TODO warn about useless casting
    } else {
        // ── Helper: extract struct_type from an indirection (lnk/pin/ptr) ────
        auto get_indir_struct = [](const std::shared_ptr<type>& t) -> std::shared_ptr<struct_type> {
            if (auto lnk = std::dynamic_pointer_cast<link_type>(t))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(lnk->get_linked_type()));
            if (auto view_var = std::dynamic_pointer_cast<view_type>(t))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(view_var->get_viewed_type()));
            if (auto ptr = std::dynamic_pointer_cast<pointer_type>(t))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(ptr->get_pointed_type()));
            return nullptr;
        };

        // ── Helper: is target a non-null indirection (lnk or ref) ────────────
        auto target_is_nonnull = [](const std::shared_ptr<type>& t) -> bool {
            return type::is_link(t) || type::is_reference(t);
        };

        // ── Unwrap ref<indir> source once ─────────────────────────────────────
        // Allows explicit casts like (Base*)(ref<ptr<Derived>>)
        auto effective_source = source_type;
        bool source_unwrapped_ref = false;
        bool should_unwrap_ref_indir = false;
        if (type::is_reference(source_type)) {
            auto inner = type::remove_const(std::dynamic_pointer_cast<reference_type>(source_type)->get_subtype());
            if (type::is_link(inner) || type::is_view(inner) || type::is_pointer(inner) || type::is_owner(inner) || type::is_drain(inner)) {
                if (!type::is_reference(target_type)) {
                    should_unwrap_ref_indir = true;
                } else {
                    auto tgt_inner = type::remove_const(std::dynamic_pointer_cast<reference_type>(target_type)->get_subtype());
                    if (!type::is_link(tgt_inner) && !type::is_view(tgt_inner) && !type::is_pointer(tgt_inner) && !type::is_owner(tgt_inner) && !type::is_drain(tgt_inner)) {
                        should_unwrap_ref_indir = true;
                    }
                }
            }
        }
        if (should_unwrap_ref_indir) {
            auto inner = std::dynamic_pointer_cast<reference_type>(source_type)->get_subtype();
            // An owning cast transfers the original slot before any base-pointer
            // adjustment; loading alone would create a second owner.
            std::shared_ptr<expression> loaded;
            if (type::is_owner(type::remove_const(inner)) &&
                type::is_owner(type::remove_const(target_type))) {
                loaded = owner_move_expression::make_shared(sub_expr);
            } else {
                loaded = load_value_expression::make_shared(sub_expr);
            }
            loaded->set_type(inner);
            expr.assign(loaded);
            sub_expr = expr.sub_expr();
            source_type = inner;
            effective_source = inner;
            source_unwrapped_ref = true;
        }

        // ── Case: ptr/lnk/pin source → ptr/lnk/pin target ────────────────────
        if ((type::is_pointer(effective_source) || type::is_link(effective_source) || type::is_view(effective_source)) &&
            (type::is_pointer(target_type)       || type::is_link(target_type)       || type::is_view(target_type))) {

            auto src_st = get_indir_struct(effective_source);
            auto tgt_st_type = get_indir_struct(target_type);
            if (src_st && tgt_st_type) {
                auto src_agg = src_st->get_struct();
                auto tgt_agg = tgt_st_type->get_struct();
                if (src_agg && tgt_agg && src_agg != tgt_agg) {
                    if (src_agg->is_derived_from(tgt_agg)) {
                        // Static upcast: ptr/lnk/pin<Derived> → ptr/lnk/pin<Base>
                        // IR handles GEP; model-level: no load_value wrapping needed.
                        // null_is_fatal not needed for static upcast.
                    } else if (tgt_agg->is_derived_from(src_agg) &&
                               tgt_agg->has_rtti()) {
                        // Set null_is_fatal on the cast_expression for non-null targets.
                        expr.set_null_is_fatal(target_is_nonnull(target_type));
                    } else if ((src_agg->is_interface() || tgt_agg->is_interface()) &&
                               src_agg->has_rtti() && tgt_agg->has_rtti()) {
                        // Checked class/interface cross-casts use the
                        // dynamic object's RTTI subobject map.
                        expr.set_null_is_fatal(target_is_nonnull(target_type));
                    } else {
                        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_CAST_INCOMPATIBLE), expr.first_lexeme(),
                            "Explicit cast: cannot cast from '{}' to '{}': "
                            "the pointed types have no inheritance relationship",
                            {source_type->to_string(), target_type->to_string()});
                    }
                }
                // Same struct type: allowed (e.g. ptr<T>→lnk<T>).
            }
            // If source or target does not point to a struct/class: allowed (opaque ptr reinterpret).
        }

        else if (auto src_owner = std::dynamic_pointer_cast<owner_type>(
                     type::remove_const(type::canonical(effective_source)));
                 src_owner && (type::is_pointer(target_type) || type::is_link(target_type) ||
                               type::is_view(target_type) || type::is_reference(target_type)) &&
                 [&]() {
                     auto src_st = std::dynamic_pointer_cast<struct_type>(
                         type::remove_const(src_owner->get_owned_type()));
                     auto tgt_inner = type::remove_const(type::is_reference(target_type)
                         ? target_type->get_subtype() : target_type);
                     auto tgt_st = type::is_reference(target_type)
                         ? std::dynamic_pointer_cast<struct_type>(tgt_inner)
                         : get_indir_struct(tgt_inner);
                     if (!src_st || !tgt_st || !src_st->get_struct() || !tgt_st->get_struct()) return false;
                     auto src_agg = src_st->get_struct();
                     auto tgt_agg = tgt_st->get_struct();
                     if (src_agg == tgt_agg || !src_agg->has_rtti() || !tgt_agg->has_rtti()) return false;
                     return tgt_agg->is_derived_from(src_agg) ||
                            src_agg->is_interface() || tgt_agg->is_interface();
                 }()) {
            expr.set_null_is_fatal(target_is_nonnull(target_type));
        }

        // ── Case: indirection/null source → bool target ───────────────────────
        else if ((type::is_pointer(effective_source) || type::is_link(effective_source) ||
                  type::is_view(effective_source) || type::is_owner(effective_source) ||
                  type::is_null(effective_source) || type::is_fat_callable(effective_source))
                 && type::is_prim_bool(target_type)) {
            // Indirection-to-bool or null-to-bool: valid (null check). No model transformation needed.
        }

        // ── Case: ref<Struct> → ref<Struct> (same handling as implicit upcast/downcast) ──
        else if (type::is_reference(source_type) && type::is_reference(target_type)) {
            // Struct reference upcast: ref<Derived> → ref<Base>
            // or dynamic downcast: ref<Base> → ref<Derived> (fatal if RTTI mismatch)
            auto src_ref = std::dynamic_pointer_cast<reference_type>(source_type);
            auto tgt_ref = std::dynamic_pointer_cast<reference_type>(target_type);
            auto src_sub_nc = type::remove_const(src_ref->get_referenced_type());
            auto tgt_sub_nc = type::remove_const(tgt_ref->get_referenced_type());
            auto src_st_type = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
            auto tgt_st_type = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st_type && tgt_st_type && src_st_type != tgt_st_type) {
                auto src_agg = src_st_type->get_struct();
                auto tgt_agg = tgt_st_type->get_struct();
                if (src_agg && tgt_agg) {
                    if (src_agg->is_derived_from(tgt_agg)) {
                        // Static upcast ref<Derived>→ref<Base>: handled by IR GEP.
                    } else if (tgt_agg->is_derived_from(src_agg) &&
                               tgt_agg->has_rtti()) {
                        // Dynamic downcast ref<Base>→ref<Derived>: ref is non-null → fatal.
                        expr.set_null_is_fatal(true);
                    } else if ((src_agg->is_interface() || tgt_agg->is_interface()) &&
                               src_agg->has_rtti() && tgt_agg->has_rtti()) {
                        // Checked cross-casts use the same RTTI lookup while
                        // preserving references' non-null contract.
                        expr.set_null_is_fatal(true);
                    } else {
                        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_CAST_UNSUPPORTED), expr.first_lexeme(),
                            "Explicit cast: cannot cast reference from '{}' to '{}': "
                            "the referenced types have no inheritance relationship",
                            {source_type->to_string(), target_type->to_string()});
                    }
                } else if (!src_agg) {
                    // Source is a union reference: check union alternatives or polymorphic base
                    auto root_ns = _unit.get_root_namespace();
                    auto union_def = find_union_by_struct_type(root_ns, src_st_type);
                    if (union_def) {
                        bool matched = false;
                        if (union_def->is_polymorphic() && union_def->get_polymorphic_base()) {
                            auto poly_base = union_def->get_polymorphic_base();
                            if (poly_base->get_struct_type() == tgt_st_type ||
                                (tgt_agg && poly_base->is_derived_from(tgt_agg))) {
                                matched = true;
                                expr.set_null_is_fatal(true);
                            }
                        }
                        if (!matched) {
                            std::vector<const union_alternative*> alts_match;
                            for (const auto* alt : union_def->all_alternatives_ptrs()) {
                                if (alt->resolved_type && type::remove_const(alt->resolved_type) == tgt_sub_nc) {
                                    alts_match.push_back(alt);
                                }
                            }
                            if (alts_match.size() > 1) {
                                throw_error(static_cast<unsigned int>(k::diag::union_diag::ERR_UNION_CAST_AMBIGUOUS), expr.first_lexeme(),
                                    "Cast of union '{}' to type '{}' is ambiguous: multiple alternatives have this type",
                                    {union_def->get_short_name(), target_type->to_string()});
                            }
                            if (alts_match.empty()) {
                                throw_error(static_cast<unsigned int>(k::diag::union_diag::ERR_UNION_CAST_TYPE_NOT_FOUND), expr.first_lexeme(),
                                    "Cannot cast union '{}' to type '{}': no alternative matches this type",
                                    {union_def->get_short_name(), target_type->to_string()});
                            }
                            expr.set_null_is_fatal(true);
                        }
                    }
                }
            }
            // Keep as-is (no load_value replacement).
        }

        // ── Case: union source → alternative type or polymorphic base ────────────
        else if ([&]() -> bool {
            auto bare_src = type::remove_const(effective_source);
            if (type::is_reference(bare_src)) {
                bare_src = type::remove_const(std::dynamic_pointer_cast<reference_type>(bare_src)->get_subtype());
            }
            std::shared_ptr<struct_type> union_st;
            bool is_address_of_union = false;
            if (type::is_link(bare_src)) {
                union_st = std::dynamic_pointer_cast<struct_type>(type::remove_const(std::dynamic_pointer_cast<link_type>(bare_src)->get_linked_type()));
                is_address_of_union = true;
            } else if (type::is_pointer(bare_src)) {
                union_st = std::dynamic_pointer_cast<struct_type>(type::remove_const(std::dynamic_pointer_cast<pointer_type>(bare_src)->get_pointed_type()));
                is_address_of_union = true;
            } else if (type::is_view(bare_src)) {
                union_st = std::dynamic_pointer_cast<struct_type>(type::remove_const(std::dynamic_pointer_cast<view_type>(bare_src)->get_viewed_type()));
                is_address_of_union = true;
            } else if (auto st = std::dynamic_pointer_cast<struct_type>(bare_src)) {
                if (!st->get_struct()) {
                    union_st = st;
                }
            }

            if (!union_st || union_st->get_struct()) return false; // not a union

            auto root_ns = _unit.get_root_namespace();
            auto union_def = find_union_by_struct_type(root_ns, union_st);
            if (!union_def) return false;

            // Target type analysis:
            auto bare_tgt = type::remove_const(target_type);
            if (type::is_reference(bare_tgt)) {
                bare_tgt = type::remove_const(std::dynamic_pointer_cast<reference_type>(bare_tgt)->get_subtype());
            } else if (type::is_link(bare_tgt)) {
                bare_tgt = type::remove_const(std::dynamic_pointer_cast<link_type>(bare_tgt)->get_linked_type());
            } else if (type::is_pointer(bare_tgt)) {
                bare_tgt = type::remove_const(std::dynamic_pointer_cast<pointer_type>(bare_tgt)->get_pointed_type());
            } else if (type::is_view(bare_tgt)) {
                bare_tgt = type::remove_const(std::dynamic_pointer_cast<view_type>(bare_tgt)->get_viewed_type());
            }

            auto tgt_st = std::dynamic_pointer_cast<struct_type>(bare_tgt);
            // 1. Polymorphic union base target
            if (union_def->is_polymorphic()) {
                auto poly_base = union_def->get_polymorphic_base();
                if (poly_base) {
                    auto poly_st = poly_base->get_struct_type();
                    if (poly_st && (tgt_st == poly_st || (tgt_st && tgt_st->get_struct() && poly_base->is_derived_from(tgt_st->get_struct())))) {
                        expr.set_null_is_fatal(target_is_nonnull(target_type));
                        return true;
                    }
                }
            }

            // 2. Specific alternative target
            std::vector<const union_alternative*> matches;
            for (const auto* alt : union_def->all_alternatives_ptrs()) {
                if (!alt->resolved_type) continue;
                auto alt_bare = type::remove_const(alt->resolved_type);
                if (type::are_equal(alt_bare, bare_tgt)) {
                    matches.push_back(alt);
                }
            }

            if (matches.size() > 1) {
                throw_error(static_cast<unsigned int>(k::diag::union_diag::ERR_UNION_CAST_AMBIGUOUS), expr.first_lexeme(),
                    "Cast of union '{}' to type '{}' is ambiguous: multiple alternatives have this type",
                    {union_def->get_short_name(), target_type->to_string()});
            }
            if (matches.empty()) {
                throw_error(static_cast<unsigned int>(k::diag::union_diag::ERR_UNION_CAST_TYPE_NOT_FOUND), expr.first_lexeme(),
                    "Cannot cast union '{}' to type '{}': no alternative matches this type",
                    {union_def->get_short_name(), target_type->to_string()});
            }

            if (type::is_owner(type::remove_const(type::canonical(target_type)))) {
                check_union_owner_extraction(sub_expr, *matches.front());
            }
            expr.set_null_is_fatal(target_is_nonnull(target_type) || !is_address_of_union);
            return true;
        }()) {
            // A value cast of an lvalue union copies its active alternative;
            // reference and addresser casts continue to borrow its storage.
            auto target_aggregate = std::dynamic_pointer_cast<struct_type>(
                type::canonical(type::remove_const(target_type)));
            const bool temporary_union =
                std::dynamic_pointer_cast<temporary_construction_expression>(sub_expr)
                || (!type::is_reference(source_type)
                    && type::is_struct(type::remove_const(source_type)));
            if (target_aggregate && target_aggregate->get_struct() && !temporary_union) {
                auto union_type = source_type;
                bool const_source = type::is_const(union_type);
                if (type::is_reference(union_type)) union_type = union_type->get_subtype();
                const_source = const_source || type::is_const(union_type);
                union_type = type::remove_const(union_type);
                if (type::is_pointer(union_type) || type::is_link(union_type) || type::is_view(union_type)) {
                    union_type = union_type->get_subtype();
                    const_source = const_source || type::is_const(union_type);
                    union_type = type::remove_const(union_type);
                }
                if (auto union_st = std::dynamic_pointer_cast<struct_type>(union_type)) {
                    if (auto union_def = find_union_by_struct_type(_unit.get_root_namespace(), union_st)) {
                        for (const auto* alt : union_def->all_alternatives_ptrs()) {
                            if (alt && alt->resolved_type &&
                                type::are_equal(type::remove_const(alt->resolved_type), target_aggregate)) {
                                const_source = const_source || alt->is_const || type::is_const(alt->resolved_type);
                                break;
                            }
                        }
                    }
                }
                auto loaded = adapt_union_value_copy(sub_expr, target_aggregate, const_source);
                expr.assign(loaded);
            }
        }

        // Step 2: Check for casting operator overload on the source struct type
        // ── Casting operator overload: (TargetType)struct_value ──────────────
        // Check BEFORE ref→value unwrapping so that the reference is preserved
        // as the 'this' parameter for the casting operator call.
        else {
            auto get_source_aggregate = [](const std::shared_ptr<type>& src) -> std::shared_ptr<aggregate> {
                auto effective = src;
                if (type::is_reference(effective)) {
                    effective = std::dynamic_pointer_cast<reference_type>(effective)->get_referenced_type();
                }
                effective = type::remove_const(effective);
                if (auto st = std::dynamic_pointer_cast<struct_type>(effective)) {
                    return st->get_struct();
                }
                return nullptr;
            };

            // Step 3: Resolve cast operator for ref<Struct> and Struct values.
            // For value sources, materialize a temporary reference receiver.
            auto source_agg = get_source_aggregate(source_type);
            if (source_agg) {
                bool is_const_this = type::is_reference(source_type)
                    ? type::is_const(std::dynamic_pointer_cast<reference_type>(source_type)->get_referenced_type())
                    : type::is_const(source_type);

                auto cast_func = resolve_cast_operator_overload(source_agg, target_type, is_const_this);
                if (cast_func) {
                    auto receiver_type = source_type;
                    if (!type::is_reference(source_type)) {
                        auto source_st = std::dynamic_pointer_cast<struct_type>(type::remove_const(source_type));
                        if (source_st) {
                            auto temp = temporary_construction_expression::make_shared(
                                source_st, std::vector<std::shared_ptr<expression>>{sub_expr->shared_as<expression>()});
                            temp->accept(*this);
                            expr.assign(temp);
                            receiver_type = temp->get_type();
                            source_type = receiver_type;
                        }
                    }

                    expr.set_operator_func(cast_func);

                    // Compute virtual dispatch info if the function is virtual
                    if (cast_func->is_virtual() && cast_func->get_vtable_slot() >= 0) {
                        auto di = compute_operator_dispatch_info(cast_func, receiver_type);
                        expr.set_operator_dispatch_info(std::move(di));
                    }

                    expr.set_type(declared_cast_type ? declared_cast_type : target_type);
                    return;
                }
            }

            // No casting operator found: fall back to ref<T> → T load
            if (type::is_reference(source_type)) {
                auto deref = adapt_reference_load_value(sub_expr->shared_as<expression>());
                expr.assign(deref);
            } else if (type::is_drain(source_type)
                       && type::are_equal(type::canonical(type::remove_const(source_type->get_subtype())),
                                          type::canonical(type::remove_const(target_type)))) {
                expr.assign(adapt_reference_load_value(sub_expr->shared_as<expression>()));
            }
        }
    }

    expr.set_type(declared_cast_type ? declared_cast_type : expr.get_cast_type());

    if (!expr.has_operator_overload() && expr.sub_expr()->is_constant()) {
        auto res = constant_evaluator::cast_to_type(expr.sub_expr()->get_constant_value(), expr.get_type());
        if (res) {
            expr.set_constant_value(*res);
        }
    }
}

/**
 * Generate LLVM IR for a cast expression.
 *
 * Steps:
 *   1. If casting operator overload: delegate to generate_cast_operator_overload.
 *   2. Primitive-to-primitive: emit trunc/zext/sext/fptrunc/fpext/sitofp/fptosi.
 *   3. Pointer/link/view/owner casts: bitcast or GEP for struct upcast.
 *   4. Struct upcast: GEP to base sub-object at known offset.
 *   5. Dynamic downcast: emit RTTI-based dynamic cast IR.
 *   6. Null → pointer/link/view: emit null constant.
 *   7. Enum ↔ underlying: emit zext/trunc as needed.
 */
bool implementation_generator::track_borrowed_owner_rvalue(
    cast_expression& expr, const std::shared_ptr<type>& source_type, llvm::Value* owner_ptr,
    bool borrowing_upcast) {
    // Only a call argument bound to a reference parameter is a bounded borrow;
    // a reference stored in a variable must keep its previous behaviour.
    auto parent = expr.get_parent_expression();
    // Only a freshly produced owner is a temporary; an owner read through a variable or a
    // reference parameter still belongs to its holder and must never be destroyed here.
    auto source = expr.sub_expr();
    const bool fresh_owner = is_fresh_owner_producer(source);
    const bool call_argument = parent
        && (std::dynamic_pointer_cast<function_invocation_expression>(parent)
            || std::dynamic_pointer_cast<constructor_invocation_expression>(parent)
            || std::dynamic_pointer_cast<temporary_construction_expression>(parent)
            || std::dynamic_pointer_cast<new_expression>(parent)
            || std::dynamic_pointer_cast<callable_invocation_expression>(parent));
    // A receiver is destroyed only when the call result cannot alias it; otherwise it keeps
    // its previous lifetime (neither tracked nor rejected).
    const auto receiver = std::dynamic_pointer_cast<member_of_object_expression>(parent);
    const bool tracked_receiver = receiver && is_by_value_receiver_call(*receiver);
    if (owner_ptr && borrowing_upcast && type::is_owner(source_type)
        && (std::dynamic_pointer_cast<ternary_expression>(source)
            || (fresh_owner && !call_argument && !receiver))) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_BORROWED_OWNER_TEMPORARY_ESCAPES),
            expr.first_lexeme(),
            "A temporary owner converted to a reference to its base can only be passed directly as "
            "a call argument or used as a method receiver; bind it to an owner variable first");
    }
    if (!owner_ptr || !fresh_owner || !type::is_owner(source_type) || !(call_argument || tracked_receiver)) {
        return false;
    }
    track_owner_temporary(owner_ptr, source_type);
    return true;
}

void implementation_generator::track_owner_temporary(
    llvm::Value* owner_ptr, const std::shared_ptr<type>& source_type) {
    auto* func = _builder->GetInsertBlock()->getParent();
    llvm::IRBuilder<> entry_builder(&func->getEntryBlock(), func->getEntryBlock().begin());
    auto* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
    auto* slot = entry_builder.CreateAlloca(ptr_ty, nullptr, "borrowed_owner_slot");
    entry_builder.CreateStore(llvm::ConstantPointerNull::get(ptr_ty), slot);
    _builder->CreateStore(owner_ptr, slot);
    expression_temporary_cleanup cleanup;
    cleanup.alloca = slot;
    cleanup.owned_object_type = source_type->get_subtype();
    _expression_temporaries.push_back(std::move(cleanup));
    // Protect the object for the whole statement, including a throwing callee or a later operand.
    if (_active_argument_cleanup) _active_argument_cleanup->track_borrowed_owner(slot, source_type->get_subtype());
    else guard_borrowed_owner(slot, source_type->get_subtype());
}

void implementation_generator::visit_cast_expression(cast_expression& expr) {
    if (expr.is_constant()) {
        auto t = type::remove_const(expr.get_type());
        if (t && (type::is_primitive(t) || type::is_enum(t) || type::is_null(t))) {
            _value = _context->get_llvm_constant_from_constant_value(expr.get_constant_value(), expr.get_type());
            if (_value) return;
        }
    }

    // Keep cast lowering anchored on the cast expression line when available.
    auto cast_lexeme = expr.first_lexeme();
    if (!cast_lexeme && expr.sub_expr()) {
        cast_lexeme = expr.sub_expr()->first_lexeme();
    }
    set_debug_location(cast_lexeme);
    auto reanchor_cast_location = [&]() {
        set_debug_location(cast_lexeme);
    };

    // Step 1: If casting operator overload: delegate to generate_cast_operator_overload
    // ── Casting operator overload: call __operator_cv_<type>() ───────────────
    if (generate_cast_operator_overload(expr)) return;

    auto source_type = expr.sub_expr()->get_type();
    auto target_type = expr.get_cast_type();

    // Aliases never take part in code generation: they are pure renamings of the
    // canonical type, which is the only thing that has a representation.
    // Value-level const has no representation; pointee const remains on the subtype.
    source_type = type::remove_const(type::canonical(source_type));
    target_type = type::remove_const(type::canonical(target_type));

    if (!source_type || !target_type
        || !source_type->is_resolved() || !target_type->is_resolved()) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F033), expr.first_lexeme(),
            "Internal error: cast expression has an unresolved source or target type; "
            "type resolution must complete before code generation");
    }

    if (type::are_equal(source_type, target_type)) {
        _value = nullptr;
        expr.sub_expr()->accept(*this);
        return;
    }

    // ── Callable → callable ──────────────────────────────────────────────────
    // Every callable shares a single representation (the fat { ptr, ptr } value,
    // or a bare function pointer for an unbound member reference), so a cast
    // between two callables — typically the alias-stripping / re-tagging cast
    // introduced by adapt_type around a typedef'd callable — preserves the
    // representation. Nullable-to-nonnull conversions still require a guard.
    {
        auto src_c = std::dynamic_pointer_cast<callable_type>(type::remove_const(source_type));
        auto tgt_c = std::dynamic_pointer_cast<callable_type>(type::remove_const(target_type));
        if (src_c && tgt_c && src_c->is_unbound_member() == tgt_c->is_unbound_member()) {
            _value = nullptr;
            expr.sub_expr()->accept(*this);
            emit_callable_nonnull_check(target_type, source_type, _value, expr.first_lexeme());
            return;
        }
    }

    // ── Enum ↔ primitive / enum ↔ enum casts ─────────────────────────────────
    // At LLVM IR level, enums are just integers. The cast is a no-op if the
    // underlying types match, or an integer truncation/extension otherwise.
    {
        auto src_nc = type::remove_const(source_type);
        auto tgt_nc = type::remove_const(target_type);
        auto enum_src = std::dynamic_pointer_cast<enum_type>(src_nc);
        auto enum_tgt = std::dynamic_pointer_cast<enum_type>(tgt_nc);
        if (enum_src || enum_tgt) {
            // ── Object value/ref -> object-backed enum: linear lookup in backing table ──
            if (!enum_src && enum_tgt && enum_tgt->is_object_backed()) {
                auto obj_type = enum_tgt->get_object_type();
                auto src_st = std::dynamic_pointer_cast<struct_type>(src_nc);
                if (!src_st && type::is_reference(src_nc)) {
                    auto src_ref = std::dynamic_pointer_cast<reference_type>(src_nc);
                    src_st = std::dynamic_pointer_cast<struct_type>(type::remove_const(src_ref->get_subtype()));
                }

                if (obj_type && src_st && src_st == obj_type) {
                    _value = nullptr;
                    expr.sub_expr()->accept(*this);
                    if (!_value) return;

                    auto en = enum_tgt->get_enumeration();
                    if (!en) return;
                    auto* accessor = ensure_enum_object_table_accessor_reference(en, _context);
                    auto* table_gv = accessor ? nullptr : ensure_enum_object_table_reference(en, _context);
                    auto* arr_ty = enum_object_table_type(en, _context);
                    auto* llvm_st = arr_ty ? llvm::dyn_cast<llvm::StructType>(arr_ty->getElementType()) : nullptr;
                    auto* tgt_int_ty = llvm::dyn_cast_or_null<llvm::IntegerType>(enum_tgt->get_llvm_type());
                    if (!arr_ty || !llvm_st || !tgt_int_ty || (!accessor && !table_gv)) return;

                    llvm::Value* src_ptr = _value;
                    // Symbol values for non-reference structs are addresses already; cast expressions may also provide pointers.
                    if (!src_ptr->getType()->isPointerTy()) return;
                    llvm::Value* table_ptr = table_gv;
                    if (accessor)
                        table_ptr = create_call_or_invoke(accessor->getFunctionType(), accessor, {}, "enum_table");

                    auto* cur_fn = _builder->GetInsertBlock()->getParent();
                    auto* i1_ty = llvm::Type::getInt1Ty(_builder->getContext());

                    llvm::Function* equals_fn = nullptr;
                    if (auto obj_agg = obj_type->get_struct()) {
                        std::shared_ptr<function> eq_model = obj_agg->get_function("equals");
                        if (!eq_model) eq_model = obj_agg->get_function("__operator_eq_");
                        if (eq_model) {
                            equals_fn = get_module().getFunction(eq_model->get_mangled_name());
                        }
                    }
                    if (!equals_fn) {
                        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_CAST_UNSUPPORTED), expr.first_lexeme(),
                            "Object-backed enum cast '{}' -> '{}' requires underlying type '{}' to define equality (equals/==)",
                            {source_type->to_string(), target_type->to_string(), obj_type->to_string()});
                    }

                    auto default_entry = en->get_default_entry();
                    llvm::Value* found = llvm::ConstantInt::getFalse(i1_ty);
                    llvm::Value* out_idx = llvm::ConstantInt::get(
                        tgt_int_ty,
                        static_cast<uint64_t>(default_entry.value),
                        default_entry.value < 0);

                    for (size_t i = 0; i < arr_ty->getNumElements(); ++i) {
                        llvm::Value* indices[] = {
                            llvm::ConstantInt::get(llvm::Type::getInt64Ty(_builder->getContext()), 0),
                            llvm::ConstantInt::get(llvm::Type::getInt64Ty(_builder->getContext()), i)
                        };
                        auto* table_elem_ptr = _builder->CreateInBoundsGEP(
                            arr_ty,
                            table_ptr,
                            llvm::ArrayRef<llvm::Value*>(indices),
                            "enum_obj_tbl_elem");

                        llvm::Value* is_match = nullptr;
                        auto* eq_call = _builder->CreateCall(equals_fn, {src_ptr, table_elem_ptr}, "enum_obj_equals");
                        if (eq_call->getType()->isIntegerTy(1)) {
                            is_match = eq_call;
                        } else if (eq_call->getType()->isIntegerTy()) {
                            is_match = _builder->CreateICmpNE(eq_call,
                                llvm::ConstantInt::get(eq_call->getType(), 0),
                                "enum_obj_equals_bool");
                        }

                        if (!is_match) {
                            is_match = llvm::ConstantInt::getTrue(i1_ty);
                            unsigned field_index = 0;
                            for (auto it = obj_type->fields_begin(); it != obj_type->fields_end(); ++it, ++field_index) {
                                auto ft = it->field_type.lock();
                                if (!ft) continue;
                                auto* llvm_ft = _context->get_llvm_type(ft);
                                if (!llvm_ft) continue;

                                auto* src_field_ptr = _builder->CreateStructGEP(
                                    llvm_st, src_ptr, field_index, "enum_obj_src_field_ptr");
                                auto* tbl_field_ptr = _builder->CreateStructGEP(
                                    llvm_st, table_elem_ptr, field_index, "enum_obj_tbl_field_ptr");
                                auto* src_field = _builder->CreateLoad(llvm_ft, src_field_ptr, "enum_obj_src_field");
                                auto* tbl_field = _builder->CreateLoad(llvm_ft, tbl_field_ptr, "enum_obj_tbl_field");

                                llvm::Value* field_eq = nullptr;
                                if (llvm_ft->isIntegerTy() || llvm_ft->isPointerTy()) {
                                    field_eq = _builder->CreateICmpEQ(src_field, tbl_field, "enum_obj_field_eq");
                                } else if (llvm_ft->isFloatingPointTy()) {
                                    field_eq = _builder->CreateFCmpOEQ(src_field, tbl_field, "enum_obj_field_eq");
                                } else {
                                    field_eq = llvm::ConstantInt::getFalse(i1_ty);
                                }
                                is_match = _builder->CreateAnd(is_match, field_eq, "enum_obj_entry_match");
                            }
                        }

                        auto* not_found_yet = _builder->CreateNot(found, "enum_obj_not_found_yet");
                        auto* take_this = _builder->CreateAnd(not_found_yet, is_match, "enum_obj_take_this");
                        auto* idx_const = llvm::ConstantInt::get(tgt_int_ty, static_cast<uint64_t>(i), false);
                        out_idx = _builder->CreateSelect(take_this, idx_const, out_idx, "enum_obj_idx_sel");
                        found = _builder->CreateOr(found, is_match, "enum_obj_found");
                    }

                    if (_null_failure_bb) {
                        auto* ok_bb = llvm::BasicBlock::Create(_builder->getContext(), "enum_obj_cast_ok", cur_fn);
                        auto* should_fail = _builder->CreateNot(found, "enum_obj_cast_fail");
                        _builder->CreateCondBr(should_fail, _null_failure_bb, ok_bb);
                        _builder->SetInsertPoint(ok_bb);
                    } else {
                        auto* ok_bb = llvm::BasicBlock::Create(_builder->getContext(), "enum_obj_cast_ok", cur_fn);
                        auto* fail_bb = llvm::BasicBlock::Create(_builder->getContext(), "enum_obj_cast_fail", cur_fn);
                        _builder->CreateCondBr(found, ok_bb, fail_bb);
                        _builder->SetInsertPoint(fail_bb);
                        _builder->CreateIntrinsic(llvm::Intrinsic::trap, llvm::ArrayRef<llvm::Type*>{}, {});
                        _builder->CreateUnreachable();
                        _builder->SetInsertPoint(ok_bb);
                    }

                    _value = out_idx;
                    return;
                }
            }

            // ── Object-backed enum → const T& (reference to backing table element) ──
            if (enum_src && enum_src->is_object_backed() && !enum_tgt) {
                // Check target is a reference to the object type
                auto obj_type = enum_src->get_object_type();
                auto tgt_ref = std::dynamic_pointer_cast<reference_type>(tgt_nc);
                if (!tgt_ref) {
                    if (auto tgt_const = std::dynamic_pointer_cast<const_type>(tgt_nc)) {
                        tgt_ref = std::dynamic_pointer_cast<reference_type>(tgt_const->get_subtype());
                    }
                }
                bool is_table_gep = tgt_ref && obj_type &&
                    type::remove_const(tgt_ref->get_subtype()) == obj_type;

                if (is_table_gep) {
                    // Get the enum index value
                    _value = nullptr;
                    expr.sub_expr()->accept(*this);
                    if (!_value) return;

                    auto en = enum_src->get_enumeration();
                    if (!en) return;
                    auto* accessor = ensure_enum_object_table_accessor_reference(en, _context);
                    auto* table_gv = accessor ? nullptr : ensure_enum_object_table_reference(en, _context);
                    auto* arr_ty = enum_object_table_type(en, _context);
                    if (!arr_ty || (!accessor && !table_gv)) return;
                    auto* index = _value;
                    llvm::Value* table_ptr = table_gv;
                    if (accessor)
                        table_ptr = create_call_or_invoke(accessor->getFunctionType(), accessor, {}, "enum_table");

                    // Zero-extend the index to i64 for GEP
                    auto* idx_i64 = _builder->CreateZExt(index,
                        llvm::Type::getInt64Ty(_builder->getContext()),
                        "enum_tbl_idx");

                    // GEP: &table[0][enum_index] → ptr to the struct element
                    llvm::Value* indices[] = {
                        llvm::ConstantInt::get(llvm::Type::getInt64Ty(_builder->getContext()), 0),
                        idx_i64
                    };
                    _value = _builder->CreateInBoundsGEP(
                        arr_ty,
                        table_ptr,
                        llvm::ArrayRef<llvm::Value*>(indices),
                        "enum_tbl_elem");

                    // _value is now a pointer to the struct element (= the reference value)
                    return;
                }
            }

            // Evaluate source expression
            _value = nullptr;
            expr.sub_expr()->accept(*this);
            if (!_value) return;
            reanchor_cast_location();

            llvm::Type* src_llvm = enum_src ? enum_src->get_llvm_type()
                : std::dynamic_pointer_cast<primitive_type>(src_nc)->get_llvm_type();
            llvm::Type* tgt_llvm = enum_tgt ? enum_tgt->get_llvm_type()
                : std::dynamic_pointer_cast<primitive_type>(tgt_nc)->get_llvm_type();

            if (src_llvm == tgt_llvm) {
                // Same LLVM type: no-op cast
                return;
            }
            // Integer widening/narrowing
            auto src_int = llvm::dyn_cast<llvm::IntegerType>(src_llvm);
            auto tgt_int = llvm::dyn_cast<llvm::IntegerType>(tgt_llvm);
            if (src_int && tgt_int) {
                if (tgt_int->getBitWidth() > src_int->getBitWidth()) {
                    // Determine signedness from enum's underlying type or primitive
                    bool is_signed = false;
                    if (enum_src) {
                        is_signed = !enum_src->get_underlying_type()->is_unsigned();
                    } else if (auto ps = std::dynamic_pointer_cast<primitive_type>(src_nc)) {
                        is_signed = !ps->is_unsigned();
                    }
                    _value = is_signed
                        ? _builder->CreateSExt(_value, tgt_llvm, "enum_sext")
                        : _builder->CreateZExt(_value, tgt_llvm, "enum_zext");
                } else {
                    _value = _builder->CreateTrunc(_value, tgt_llvm, "enum_trunc");
                }
                return;
            }
            return;
        }
    }

    // ── Union cast to alternative / polymorphic base / addresser ─────────────
    {
        auto bare_src = type::remove_const(source_type);
        if (type::is_reference(bare_src)) {
            bare_src = type::remove_const(std::dynamic_pointer_cast<reference_type>(bare_src)->get_subtype());
        }
        std::shared_ptr<struct_type> union_st;
        bool is_address_of_union = false;
        if (type::is_link(bare_src)) {
            union_st = std::dynamic_pointer_cast<struct_type>(type::remove_const(std::dynamic_pointer_cast<link_type>(bare_src)->get_linked_type()));
            is_address_of_union = true;
        } else if (type::is_pointer(bare_src)) {
            union_st = std::dynamic_pointer_cast<struct_type>(type::remove_const(std::dynamic_pointer_cast<pointer_type>(bare_src)->get_pointed_type()));
            is_address_of_union = true;
        } else if (type::is_view(bare_src)) {
            union_st = std::dynamic_pointer_cast<struct_type>(type::remove_const(std::dynamic_pointer_cast<view_type>(bare_src)->get_viewed_type()));
            is_address_of_union = true;
        } else if (auto st = std::dynamic_pointer_cast<struct_type>(bare_src)) {
            if (!st->get_struct()) {
                union_st = st;
            }
        }

        if (union_st && !union_st->get_struct()) {
            auto root_ns = _unit.get_root_namespace();
            auto udef = find_union_by_struct_type(root_ns, union_st);
            if (udef) {
                auto bare_tgt = type::remove_const(target_type);
                bool tgt_is_ref = type::is_reference(target_type);
                bool tgt_is_ptr = type::is_pointer(bare_tgt);
                bool tgt_is_view = type::is_view(bare_tgt);
                bool tgt_is_link = type::is_link(bare_tgt);

                if (tgt_is_ref) {
                    bare_tgt = type::remove_const(std::dynamic_pointer_cast<reference_type>(target_type)->get_subtype());
                } else if (tgt_is_ptr) {
                    bare_tgt = type::remove_const(std::dynamic_pointer_cast<pointer_type>(bare_tgt)->get_pointed_type());
                } else if (tgt_is_view) {
                    bare_tgt = type::remove_const(std::dynamic_pointer_cast<view_type>(bare_tgt)->get_viewed_type());
                } else if (tgt_is_link) {
                    bare_tgt = type::remove_const(std::dynamic_pointer_cast<link_type>(bare_tgt)->get_linked_type());
                }

                auto tgt_st = std::dynamic_pointer_cast<struct_type>(bare_tgt);
                // 1. Polymorphic union base cast
                if (udef->is_polymorphic()) {
                    auto poly_base = udef->get_polymorphic_base();
                    if (poly_base) {
                        auto poly_st = poly_base->get_struct_type();
                        if (poly_st && (tgt_st == poly_st || (tgt_st && tgt_st->get_struct() && poly_base->is_derived_from(tgt_st->get_struct())))) {
                            _value = nullptr;
                            expr.sub_expr()->accept(*this);
                            if (!_value) return;

                            llvm::Value* union_ptr = _value;
                            auto* union_llvm_type = union_st->get_llvm_type();
                            if (!union_ptr->getType()->isPointerTy()) {
                                auto* temp_alloca = _builder->CreateAlloca(union_llvm_type, nullptr, "poly_cast_tmp");
                                _builder->CreateStore(union_ptr, temp_alloca);
                                union_ptr = temp_alloca;
                            }

                            auto* base_ptr = emit_polymorphic_union_to_base_ptr(
                                _builder.get(), _context.get(), *udef, poly_base.get(), union_ptr);
                            if (tgt_st && tgt_st->get_struct() && poly_base.get() != tgt_st->get_struct().get()) {
                                base_ptr = emit_class_upcast(
                                    _builder.get(), _context.get(), poly_base.get(), poly_st.get(),
                                    tgt_st->get_struct().get(), base_ptr);
                            }

                            if (!tgt_is_ref && !tgt_is_ptr && !tgt_is_view && !tgt_is_link) {
                                _value = _builder->CreateLoad(_context->get_llvm_type(bare_tgt), base_ptr, "poly_val_load");
                            } else {
                                _value = base_ptr;
                            }
                            return;
                        }
                    }
                }

                // 2. Alternative cast
                const union_alternative* matched_alt = nullptr;
                for (const auto* alt : udef->all_alternatives_ptrs()) {
                    if (!alt->resolved_type) continue;
                    auto alt_bare = type::remove_const(alt->resolved_type);
                    if (type::are_equal(alt_bare, bare_tgt)) {
                        matched_alt = alt;
                        break;
                    }
                }

                if (matched_alt) {
                    _value = nullptr;
                    expr.sub_expr()->accept(*this);
                    if (!_value) return;

                    llvm::Value* union_ptr = _value;
                    auto union_llvm_type = union_st->get_llvm_type();
                    if (!union_ptr->getType()->isPointerTy()) {
                        auto* temp_alloca = _builder->CreateAlloca(union_llvm_type, nullptr, "union_cast_tmp");
                        _builder->CreateStore(union_ptr, temp_alloca);
                        union_ptr = temp_alloca;
                    }
                    auto& llvm_ctx = _context->llvm_context();
                    auto* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);
                    auto* cur_fn = _builder->GetInsertBlock()->getParent();

                    // Load discriminant from field 0
                    auto* disc_ptr = _builder->CreateStructGEP(union_llvm_type, union_ptr, 0, "union_cast_disc_ptr");
                    auto* disc_val = _builder->CreateLoad(i32_ty, disc_ptr, "union_cast_disc");
                    auto* cmp = _builder->CreateICmpEQ(
                        disc_val, llvm::ConstantInt::get(i32_ty, matched_alt->index), "union_cast_cmp");

                    auto* storage_ptr = _builder->CreateStructGEP(union_llvm_type, union_ptr, 1, "union_storage");

                    // Handle nullable addresser targets (T* or T?)
                    if (tgt_is_ptr || tgt_is_view) {
                        auto* null_ptr = llvm::ConstantPointerNull::get(llvm::PointerType::get(llvm_ctx, 0));
                        _value = _builder->CreateSelect(cmp, storage_ptr, null_ptr, "union_cast_ptr");
                        return;
                    }

                    // For non-nullable targets (value, ref, link):
                    auto* failure_bb = _union_failure_bb ? _union_failure_bb : _null_failure_bb;

                    auto* ok_bb = llvm::BasicBlock::Create(llvm_ctx, "union_cast_ok", cur_fn);
                    if (failure_bb) {
                        _builder->CreateCondBr(cmp, ok_bb, failure_bb);
                    } else {
                        auto* fail_bb = llvm::BasicBlock::Create(llvm_ctx, "union_cast_fail", cur_fn);
                        _builder->CreateCondBr(cmp, ok_bb, fail_bb);

                        _builder->SetInsertPoint(fail_bb);
                        auto* fatal_fn = get_or_declare_fatal_null_function("__k_fatal_null_dyncast");
                        _builder->CreateCall(fatal_fn);
                        _builder->CreateUnreachable();
                    }

                    _builder->SetInsertPoint(ok_bb);
                    if (tgt_is_ref || tgt_is_link) {
                        _value = storage_ptr;
                    } else {
                        auto elem_llvm_type = _context->get_llvm_type(bare_tgt);
                        _value = _builder->CreateLoad(elem_llvm_type, storage_ptr, "union_cast_val");
                        if (type::is_owner(type::remove_const(type::canonical(bare_tgt)))) {
                            _builder->CreateStore(llvm::Constant::getNullValue(elem_llvm_type), storage_ptr);
                        }
                    }
                    return;
                }
            }
        }
    }

    // ── ref<T> → link<T> or ref<T> → pin<T>: no-op (same LLVM ptr) ────────────
    if (type::is_reference(source_type) &&
        (type::is_link(target_type) || type::is_view(target_type))) {
        auto src_sub = type::remove_const(std::dynamic_pointer_cast<reference_type>(source_type)->get_subtype());
        auto tgt_sub = type::remove_const(target_type->get_subtype());
        if (src_sub == tgt_sub) {
            // ref<T> and link<T>/pin<T> are both LLVM pointers — no IR conversion needed.
            _value = nullptr;
            expr.sub_expr()->accept(*this);
            return;
        }
    }

    // ── drain<T> ↔ ref<T> / drain<T> ↔ drain<T>: no-op (same LLVM opaque ptr) ──
    if ((type::is_drain(source_type) || type::is_reference(source_type)) &&
        (type::is_drain(target_type) || type::is_reference(target_type) ||
         type::is_link(target_type) || type::is_view(target_type))) {
        auto src_sub = type::remove_const(source_type->get_subtype());
        auto tgt_sub = type::remove_const(target_type->get_subtype());
        if (src_sub == tgt_sub) {
            // drain<T> and ref<T> are both LLVM opaque pointers — no IR conversion needed.
            _value = nullptr;
            expr.sub_expr()->accept(*this);
            return;
        }
    }

    // ── Struct reference upcast: ref<Derived> → ref<Base> ────────────────────
    // Both source and target are references to struct types. We need to GEP to the
    // base subobject field within the derived struct.
    // A ref<owner/drain<Derived>> source is handled by the indirection upcast below,
    // which loads the held pointer first; this block would treat it as a no-op.
    const auto ref_holds_owner_or_drain = [](const std::shared_ptr<type>& t) {
        auto r = std::dynamic_pointer_cast<reference_type>(t);
        if (!r) return false;
        auto inner = type::remove_const(r->get_subtype());
        return type::is_owner(inner) || type::is_drain(inner);
    };
    if (type::is_reference(source_type) && type::is_reference(target_type)
        && !ref_holds_owner_or_drain(source_type)) {
        auto src_ref = std::dynamic_pointer_cast<reference_type>(source_type);
        auto tgt_ref = std::dynamic_pointer_cast<reference_type>(target_type);
        auto src_st_type = std::dynamic_pointer_cast<struct_type>(type::remove_const(src_ref->get_referenced_type()));
        auto tgt_st_type = std::dynamic_pointer_cast<struct_type>(type::remove_const(tgt_ref->get_referenced_type()));
        if (src_st_type && tgt_st_type && src_st_type != tgt_st_type) {
            auto src_st = src_st_type->get_struct();
            auto tgt_st = tgt_st_type->get_struct();
            if (src_st && tgt_st && src_st->is_derived_from(tgt_st)) {
                // ── Static upcast: ref<Derived> → ref<Base> — GEP to base subobject ──
                _value = nullptr;
                expr.sub_expr()->accept(*this);
                if (!_value) return;

                // Direct base: a NON-virtual base is embedded as "__base_<name>__";
                // a VIRTUAL base must be reached by loading "__vbptr_<name>__" (which
                // points at the LIVE shared sub-object), never by GEP into an embedded
                // "__vbase_<name>__" copy — that copy is a dead duplicate once this
                // class is itself a sub-object of a more-derived collector. The
                // most-derived collector's own __vbase is applied only as a fallback
                // after the transitive DFS below.
                std::string subobj_name;
                for (auto& bs : src_st->get_bases()) {
                    if (bs.base && bs.base.get() == tgt_st.get()) {
                        if (bs.is_virtual) {
                            std::string vbptr_name = "__vbptr_" + bs.base->get_short_name() + "__";
                            if (auto vbptr_field = src_st_type->get_member(vbptr_name)) {
                                auto src_llvm_type = _context->get_llvm_type(src_st_type);
                                llvm::Type* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
                                llvm::Value* vbptr_addr = _builder->CreateStructGEP(
                                    src_llvm_type, _value, (unsigned)vbptr_field->index,
                                    "vbptr_" + tgt_st->get_short_name() + "_addr");
                                _value = _builder->CreateLoad(ptr_ty, vbptr_addr,
                                    "vbase_" + tgt_st->get_short_name() + "_ptr");
                                return;
                            }
                            subobj_name = "__vbase_" + bs.sanitised_name() + "__";
                        } else {
                            subobj_name = "__base_" + bs.sanitised_name() + "__";
                        }
                        break;
                    }
                }
                if (!subobj_name.empty()) {
                    auto src_llvm_type = _context->get_llvm_type(src_st_type);
                    if (auto field = src_st_type->get_member(subobj_name)) {
                        _value = _builder->CreateStructGEP(
                            src_llvm_type,
                            _value,
                            (unsigned)field->index,
                            "base_" + tgt_st->get_short_name() + "_ptr"
                        );
                        return;
                    }
                }

                // ── Transitive upcast: tgt_st is a transitive (non-direct) base of src_st.
                if (subobj_name.empty()) {
                    llvm::Type* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
                    std::function<bool(aggregate*, struct_type*, llvm::Value*)> dfs_gep;
                    dfs_gep = [&](aggregate* cur_agg, struct_type* cur_st_type, llvm::Value* cur_ptr) -> bool {
                        for (auto& bs : cur_agg->get_bases()) {
                            if (!bs.base) continue;

                            auto base_agg = bs.base;
                            auto base_st_type = base_agg->get_struct_type();
                            if (!base_st_type) continue;
                            llvm::Type* cur_llvm_type = cur_st_type->get_llvm_type();
                            if (!cur_llvm_type) continue;

                            llvm::Value* base_ptr = nullptr;
                            if (bs.is_virtual) {
                                // Virtual base edge: load the __vbptr_X__ field of cur to
                                // obtain the (possibly shared) sub-object address.
                                std::string vbptr_name = "__vbptr_" + bs.base->get_short_name() + "__";
                                auto vbptr_field = cur_st_type->get_member(vbptr_name);
                                if (!vbptr_field) continue;
                                llvm::Value* vbptr_addr = _builder->CreateStructGEP(
                                    cur_llvm_type, cur_ptr, (unsigned)vbptr_field->index,
                                    "trans_vbptr_" + bs.sanitised_name() + "_addr");
                                base_ptr = _builder->CreateLoad(ptr_ty, vbptr_addr,
                                    "trans_vbase_" + bs.sanitised_name() + "_ptr");
                            } else {
                                std::string field_name = "__base_" + bs.sanitised_name() + "__";
                                auto field = cur_st_type->get_member(field_name);
                                if (!field) continue;
                                base_ptr = _builder->CreateStructGEP(
                                    cur_llvm_type, cur_ptr, (unsigned)field->index,
                                    "trans_base_" + bs.sanitised_name() + "_ptr");
                            }

                            if (bs.base.get() == tgt_st.get()) {
                                _value = base_ptr;
                                return true;
                            }

                            // Prefer the vbptr (points at the LIVE shared copy); then
                            // recurse deeper (a deeper base may hold the vbptr); only
                            // then fall back to this intermediate's own embedded __vbase.
                            std::string vbptr_name2 = "__vbptr_" + tgt_st->get_short_name() + "__";
                            if (auto vbptr_field2 = base_st_type->get_member(vbptr_name2)) {
                                llvm::Type* inter_llvm_type = base_st_type->get_llvm_type();
                                if (inter_llvm_type) {
                                    llvm::Value* vbptr_addr = _builder->CreateStructGEP(
                                        inter_llvm_type, base_ptr, (unsigned)vbptr_field2->index,
                                        "trans_vbptr_" + tgt_st->get_short_name() + "_addr");
                                    _value = _builder->CreateLoad(ptr_ty, vbptr_addr,
                                        "trans_vbase_" + tgt_st->get_short_name() + "_ptr");
                                    return true;
                                }
                            }
                            if (dfs_gep(bs.base.get(), base_st_type.get(), base_ptr)) {
                                return true;
                            }
                            std::string vbase_name2 = "__vbase_" + tgt_st->get_short_name() + "__";
                            if (auto vbase_field2 = base_st_type->get_member(vbase_name2)) {
                                llvm::Type* inter_llvm_type = base_st_type->get_llvm_type();
                                if (!inter_llvm_type) continue;
                                _value = _builder->CreateStructGEP(
                                    inter_llvm_type, base_ptr, (unsigned)vbase_field2->index,
                                    "trans_vbase_" + tgt_st->get_short_name() + "_ptr");
                                return true;
                            }
                        }
                        return false;
                    };
                    if (dfs_gep(src_st.get(), src_st_type.get(), _value)) return;
                }

                // Virtual base via vbptr (this class directly holds __vbptr_tgt).
                {
                    std::string vbptr_name = "__vbptr_" + tgt_st->get_short_name() + "__";
                    auto src_llvm_type = _context->get_llvm_type(src_st_type);
                    if (auto vbptr_field = src_st_type->get_member(vbptr_name)) {
                        llvm::Type* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
                        llvm::Value* vbptr_addr = _builder->CreateStructGEP(
                            src_llvm_type, _value, (unsigned)vbptr_field->index,
                            "vbptr_" + tgt_st->get_short_name() + "_addr");
                        _value = _builder->CreateLoad(ptr_ty, vbptr_addr,
                            "vbase_" + tgt_st->get_short_name() + "_ptr");
                        return;
                    }
                }
                // Fallback: this class itself is the collector holding the shared
                // __vbase_tgt storage (most-derived, no vbptr path) — GEP into it.
                {
                    std::string vbase_name = "__vbase_" + tgt_st->get_short_name() + "__";
                    auto src_llvm_type = _context->get_llvm_type(src_st_type);
                    if (auto vbase_field = src_st_type->get_member(vbase_name)) {
                        _value = _builder->CreateStructGEP(
                            src_llvm_type, _value, (unsigned)vbase_field->index,
                            "vbase_" + tgt_st->get_short_name() + "_ptr");
                        return;
                    }
                }
                // Fallback: return as-is (pointer reinterpret for same-layout case)
                return;
            }
            // If tgt_st is derived from src_st (dynamic downcast ref<Base>→ref<Derived>),
            // fall through to the dynamic cast block below — do NOT handle here.
            // Only do a no-op for truly same/unrelated types.
            bool is_dynamic_downcast = src_st && tgt_st &&
                tgt_st->is_derived_from(src_st) &&
                tgt_st->has_rtti();
            if (!is_dynamic_downcast) {
                // Same type or unrelated: no-op
                _value = nullptr;
                expr.sub_expr()->accept(*this);
                return;
            }
            // else: fall through to dynamic cast block
        } else {
            // Same type, no-op
            _value = nullptr;
            expr.sub_expr()->accept(*this);
            return;
        }
    }
    // For lien~, pin^, ptr* pointing to Derived → lien~, pin^, ptr* pointing to Base.
    // All are LLVM opaque pointers; same GEP strategy applies.
    // Also handles ref<ptr<Derived>>→lien<Base> etc. (load through ref first).
    {
        // Determine source and target struct_type from indirection kind
        std::shared_ptr<struct_type> indir_src_st_type, indir_tgt_st_type;
        bool is_indir_upcast = false;
        bool src_needs_load = false; // source is ref<indirection>

        auto get_indir_pointed = [](const std::shared_ptr<type>& t) -> std::shared_ptr<struct_type> {
            if (auto lnk = std::dynamic_pointer_cast<link_type>(t))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(lnk->get_linked_type()));
            if (auto view_var = std::dynamic_pointer_cast<view_type>(t))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(view_var->get_viewed_type()));
            if (auto ptr = std::dynamic_pointer_cast<pointer_type>(t))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(ptr->get_pointed_type()));
            if (auto own = std::dynamic_pointer_cast<owner_type>(t))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(own->get_owned_type()));
            if (auto drn = std::dynamic_pointer_cast<drain_type>(t))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(drn->get_drained_type()));
            return nullptr;
        };

        // Effective source: if ref<indirection>, unwrap ref for type checks (load needed)
        auto effective_source = source_type;
        if (type::is_reference(source_type)) {
            auto inner = std::dynamic_pointer_cast<reference_type>(source_type)->get_subtype();
            if (type::is_link(inner) || type::is_view(inner) || type::is_pointer(inner)
                || type::is_owner(inner) || type::is_drain(inner)) {
                effective_source = inner;
                src_needs_load = true;
            }
        }

        bool src_is_indir = type::is_link(effective_source) || type::is_view(effective_source)
            || type::is_pointer(effective_source) || type::is_owner(effective_source)
            || type::is_drain(effective_source);
        bool tgt_is_indir = type::is_link(target_type) || type::is_view(target_type)
            || type::is_pointer(target_type) || type::is_owner(target_type);

        // ref<Derived> → view/link/ptr<Base>: the ref is already an address; GEP to base sub-object
        if (!src_is_indir && tgt_is_indir && type::is_reference(source_type)) {
            auto src_ref = std::dynamic_pointer_cast<reference_type>(source_type);
            auto src_inner = type::remove_const(src_ref->get_referenced_type());
            indir_src_st_type = std::dynamic_pointer_cast<struct_type>(src_inner);
            indir_tgt_st_type = get_indir_pointed(target_type);
            if (indir_src_st_type && indir_tgt_st_type && indir_src_st_type != indir_tgt_st_type) {
                auto src_st = indir_src_st_type->get_struct();
                auto tgt_st = indir_tgt_st_type->get_struct();
                if (src_st && tgt_st && src_st->is_derived_from(tgt_st)) {
                    is_indir_upcast = true;
                }
            }
        }

        // ref<owner/drain<Derived>> -> ref<Base> (inherited member access through an
        // owner or drain variable): load the held pointer, then GEP to the base sub-object.
        // An owner value (temporary) -> ref<Base> borrows the held pointer the same way,
        // without loading a slot and without transferring ownership.
        if (type::is_reference(target_type)
            && (src_needs_load
                ? (type::is_owner(effective_source) || type::is_drain(effective_source))
                : type::is_owner(effective_source))) {
            auto tgt_ref = std::dynamic_pointer_cast<reference_type>(target_type);
            indir_src_st_type = get_indir_pointed(effective_source);
            indir_tgt_st_type = std::dynamic_pointer_cast<struct_type>(
                type::remove_const(tgt_ref->get_referenced_type()));
            if (indir_src_st_type && indir_tgt_st_type && indir_src_st_type != indir_tgt_st_type) {
                auto src_st = indir_src_st_type->get_struct();
                auto tgt_st = indir_tgt_st_type->get_struct();
                if (src_st && tgt_st && src_st->is_derived_from(tgt_st)) {
                    is_indir_upcast = true;
                }
            }
        }

        if (src_is_indir && tgt_is_indir) {
            indir_src_st_type = get_indir_pointed(effective_source);
            indir_tgt_st_type = get_indir_pointed(target_type);
            if (indir_src_st_type && indir_tgt_st_type && indir_src_st_type != indir_tgt_st_type) {
                auto src_st = indir_src_st_type->get_struct();
                auto tgt_st = indir_tgt_st_type->get_struct();
                if (src_st && tgt_st && src_st->is_derived_from(tgt_st)) {
                    is_indir_upcast = true;
                }
            }
        }

        if (is_indir_upcast) {
            auto src_st_type = indir_src_st_type;
            auto tgt_st = indir_tgt_st_type->get_struct();
            auto src_st = src_st_type->get_struct();

            _value = nullptr;
            expr.sub_expr()->accept(*this);
            if (!_value) return;

            // If source was ref<indirection>, load the pointer value first
            if (src_needs_load) {
                _value = _builder->CreateLoad(
                    _context->get_llvm_type(effective_source), _value, "indir_upcast_load");
            } else if (type::is_reference(target_type)) {
                track_borrowed_owner_rvalue(expr, effective_source, _value, true);
            }

            // A nullable owner borrowed as a non-null link must fail before any
            // base-offset or vbptr adjustment can manufacture a non-null address.
            if (expr.null_is_fatal() && type::is_link(target_type) &&
                type::is_owner(effective_source)) {
                set_debug_location(expr.first_lexeme());
                auto* fatal = get_or_declare_fatal_null_function("__k_fatal_null_assignation");
                emit_null_check(_value, fatal, "owner_link_upcast", _null_failure_bb);
                set_debug_location(expr.first_lexeme());
            }

            llvm::BasicBlock* null_predecessor = nullptr;
            llvm::BasicBlock* upcast_merge = nullptr;
            const bool nullable_source = type::is_pointer(effective_source)
                || type::is_view(effective_source) || type::is_owner(effective_source);
            const bool nullable_target = type::is_pointer(target_type)
                || type::is_view(target_type) || type::is_owner(target_type);
            if (nullable_source && nullable_target) {
                null_predecessor = _builder->GetInsertBlock();
                auto* nonnull = llvm::BasicBlock::Create(
                    _context->llvm_context(), "upcast_nonnull", null_predecessor->getParent());
                upcast_merge = llvm::BasicBlock::Create(
                    _context->llvm_context(), "upcast_merge", null_predecessor->getParent());
                _builder->CreateCondBr(_builder->CreateIsNull(_value), upcast_merge, nonnull);
                _builder->SetInsertPoint(nonnull);
            }

            // Virtual-base adjustment can load a vbptr, so a select after
            // adjustment is insufficient: the null path must bypass all loads.
            auto finish_nullable_upcast = k::make_scope_exit([&]() {
                if (!upcast_merge) return;
                auto* adjusted = _value;
                auto* nonnull_predecessor = _builder->GetInsertBlock();
                _builder->CreateBr(upcast_merge);
                _builder->SetInsertPoint(upcast_merge);
                auto* result = _builder->CreatePHI(adjusted->getType(), 2, "nullable_upcast");
                result->addIncoming(llvm::ConstantPointerNull::get(
                    llvm::cast<llvm::PointerType>(adjusted->getType())), null_predecessor);
                result->addIncoming(adjusted, nonnull_predecessor);
                _value = result;
            });

            // Same GEP strategy as ref<Derived>→ref<Base>: vbptr for a direct virtual
            // base; the top-level __vbase shortcut is applied only as a fallback after
            // the DFS so intermediate collectors do not use a dead embedded copy.
            std::string subobj_name;
            for (auto& bs : src_st->get_bases()) {
                if (bs.base && bs.base.get() == tgt_st.get()) {
                    if (bs.is_virtual) {
                        std::string vbptr_name = "__vbptr_" + bs.base->get_short_name() + "__";
                        if (auto vbptr_field = src_st_type->get_member(vbptr_name)) {
                            auto src_llvm_type = _context->get_llvm_type(src_st_type);
                            llvm::Type* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
                            llvm::Value* vbptr_addr = _builder->CreateStructGEP(
                                src_llvm_type, _value, (unsigned)vbptr_field->index,
                                "vbptr_" + tgt_st->get_short_name() + "_addr");
                            _value = _builder->CreateLoad(ptr_ty, vbptr_addr,
                                "vbase_" + tgt_st->get_short_name() + "_ptr");
                            return;
                        }
                        subobj_name = "__vbase_" + bs.sanitised_name() + "__";
                    } else {
                        subobj_name = "__base_" + bs.sanitised_name() + "__";
                    }
                    break;
                }
            }
            if (!subobj_name.empty()) {
                auto src_llvm_type = _context->get_llvm_type(src_st_type);
                if (auto field = src_st_type->get_member(subobj_name)) {
                    _value = _builder->CreateStructGEP(
                        src_llvm_type, _value, (unsigned)field->index,
                        "base_" + tgt_st->get_short_name() + "_ptr");
                    return;
                }
            }
            // Transitive upcast via DFS
            llvm::Type* dfs_ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
            std::function<bool(aggregate*, struct_type*, llvm::Value*)> dfs_gep;
            dfs_gep = [&](aggregate* cur_agg, struct_type* cur_st_type, llvm::Value* cur_ptr) -> bool {
                for (auto& bs : cur_agg->get_bases()) {
                    if (!bs.base) continue;
                    // Use aggregate directly (works for both structure and klass/interface)
                    auto base_agg = bs.base;
                    auto base_st_type = base_agg->get_struct_type();
                    if (!base_st_type) continue;
                    llvm::Type* cur_llvm_type = cur_st_type->get_llvm_type();
                    if (!cur_llvm_type) continue;

                    llvm::Value* base_ptr = nullptr;
                    if (bs.is_virtual) {
                        std::string vbptr_name = "__vbptr_" + bs.base->get_short_name() + "__";
                        auto vbptr_field = cur_st_type->get_member(vbptr_name);
                        if (!vbptr_field) continue;
                        llvm::Value* vbptr_addr = _builder->CreateStructGEP(
                            cur_llvm_type, cur_ptr, (unsigned)vbptr_field->index,
                            "trans_vbptr_" + bs.sanitised_name() + "_addr");
                        base_ptr = _builder->CreateLoad(dfs_ptr_ty, vbptr_addr,
                            "trans_vbase_" + bs.sanitised_name() + "_ptr");
                    } else {
                        std::string field_name = "__base_" + bs.sanitised_name() + "__";
                        auto field = cur_st_type->get_member(field_name);
                        if (!field) continue;
                        base_ptr = _builder->CreateStructGEP(
                            cur_llvm_type, cur_ptr, (unsigned)field->index,
                            "trans_base_" + bs.sanitised_name() + "_ptr");
                    }
                    if (bs.base.get() == tgt_st.get()) {
                        _value = base_ptr;
                        return true;
                    }
                    // Prefer vbptr, then recurse deeper, then fall back to this
                    // intermediate's own embedded __vbase.
                    std::string vbptr_name2 = "__vbptr_" + tgt_st->get_short_name() + "__";
                    if (auto vbptr_field2 = base_st_type->get_member(vbptr_name2)) {
                        llvm::Type* inter_llvm_type = base_st_type->get_llvm_type();
                        if (inter_llvm_type) {
                            llvm::Value* vbptr_addr = _builder->CreateStructGEP(
                                inter_llvm_type, base_ptr, (unsigned)vbptr_field2->index,
                                "trans_vbptr_" + tgt_st->get_short_name() + "_addr");
                            _value = _builder->CreateLoad(dfs_ptr_ty, vbptr_addr,
                                "trans_vbase_" + tgt_st->get_short_name() + "_ptr");
                            return true;
                        }
                    }
                    if (dfs_gep(bs.base.get(), base_st_type.get(), base_ptr)) return true;
                    std::string vbase_name2 = "__vbase_" + tgt_st->get_short_name() + "__";
                    if (auto vbase_field2 = base_st_type->get_member(vbase_name2)) {
                        llvm::Type* inter_llvm_type = base_st_type->get_llvm_type();
                        if (!inter_llvm_type) continue;
                        _value = _builder->CreateStructGEP(
                            inter_llvm_type, base_ptr, (unsigned)vbase_field2->index,
                            "trans_vbase_" + tgt_st->get_short_name() + "_ptr");
                        return true;
                    }
                }
                return false;
            };
            if (dfs_gep(src_st.get(), src_st_type.get(), _value)) return;

            // Virtual base via vbptr (this class directly holds __vbptr_tgt).
            {
                std::string vbptr_name = "__vbptr_" + tgt_st->get_short_name() + "__";
                auto src_llvm_type = _context->get_llvm_type(src_st_type);
                if (auto vbptr_field = src_st_type->get_member(vbptr_name)) {
                    llvm::Type* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
                    llvm::Value* vbptr_addr = _builder->CreateStructGEP(
                        src_llvm_type, _value, (unsigned)vbptr_field->index,
                        "vbptr_" + tgt_st->get_short_name() + "_addr");
                    _value = _builder->CreateLoad(ptr_ty, vbptr_addr,
                        "vbase_" + tgt_st->get_short_name() + "_ptr");
                    return;
                }
            }
            // Fallback: most-derived collector holding the shared __vbase_tgt storage.
            {
                std::string vbase_name = "__vbase_" + tgt_st->get_short_name() + "__";
                auto src_llvm_type = _context->get_llvm_type(src_st_type);
                if (auto vbase_field = src_st_type->get_member(vbase_name)) {
                    _value = _builder->CreateStructGEP(
                        src_llvm_type, _value, (unsigned)vbase_field->index,
                        "vbase_" + tgt_st->get_short_name() + "_ptr");
                    return;
                }
            }
            // Fallback: return as-is
            return;
        }
    }

    // ── Struct reference → pointer upcast for virtual base vbptr deref ────────
    // When the type resolver sets target type to pointer<VirtualBase>, it means we need
    // to load the __vbptr_<name>__ field and use it as a pointer (which the subsequent
    // GEP in member_of_object_expression will use).
    // ── Struct reference → pointer for virtual base vbptr deref ─────────────
    // Only applies when source is ref<StructType> (not ref<ptr/lnk/pin>).
    // When source referenced type is itself an indirection (e.g. ref<ptr<Base>>→ptr<Derived>),
    // fall through to the dynamic cast block below.
    if (type::is_reference(source_type) && type::is_pointer(target_type)) {
        auto src_ref = std::dynamic_pointer_cast<reference_type>(source_type);
        auto src_inner = src_ref->get_referenced_type();
        // Only handle this block when source references a struct directly (not a ptr/lnk/pin).
        // If source is ref<ptr/lnk/pin>, fall through to dynamic cast.
        if (!type::is_any_indirection(src_inner)) {
            auto tgt_ptr = std::dynamic_pointer_cast<pointer_type>(target_type);
            auto src_st_type = std::dynamic_pointer_cast<struct_type>(type::remove_const(src_inner));
            auto tgt_st_type = std::dynamic_pointer_cast<struct_type>(tgt_ptr->get_pointed_type());
            if (src_st_type && tgt_st_type) {
                // Check if this is a dynamic downcast (Base→Derived): if so, fall through
                auto src_agg = src_st_type->get_struct();
                auto tgt_agg = tgt_st_type->get_struct();
                bool is_dynamic_downcast = src_agg && tgt_agg &&
                    tgt_agg->is_derived_from(src_agg) &&
                    tgt_agg->has_rtti();
                if (!is_dynamic_downcast) {
                    _value = nullptr;
                    expr.sub_expr()->accept(*this);
                    if (!_value) return;

                    std::string vbptr_name = "__vbptr_" + tgt_st_type->name() + "__";
                    auto src_llvm_type = _context->get_llvm_type(src_st_type);
                    if (auto field = src_st_type->get_member(vbptr_name)) {
                        // Load the vbptr field (it's an opaque ptr to the virtual base)
                        llvm::Type* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
                        llvm::Value* vbptr_field_addr = _builder->CreateStructGEP(
                            src_llvm_type, _value, (unsigned)field->index, "vbptr_" + tgt_st_type->name() + "_addr");
                        _value = _builder->CreateLoad(ptr_ty, vbptr_field_addr, "vbptr_" + tgt_st_type->name());
                        return;
                    }
                    // Fallback for non-dynamic ref<Struct>→ptr<Struct> (no vbptr found)
                    return;
                }
                // is_dynamic_downcast → fall through to dynamic cast block
            }
            // src_st_type or tgt_st_type null → fall through
        }
        // ref<ptr/lnk/pin> → fall through to dynamic cast block
    }

    // ── Indirection → bool: emit ICmpNE(ptr, null) ─────────────────────────
    // A callable converts to bool through its target address; the context is irrelevant.
    if((type::is_pointer(source_type) || type::is_link(source_type) ||
        type::is_view(source_type) || type::is_owner(source_type) ||
        type::is_fat_callable(source_type)) &&
       type::is_prim_bool(target_type)) {
        _value = nullptr;
        expr.sub_expr()->accept(*this);
        if (!_value) return;
        if (type::is_fat_callable(source_type)) _value = extract_fn(*_builder, _value);
        auto null_ptr = llvm::ConstantPointerNull::get(
            llvm::PointerType::get(_builder->getContext(), 0));
        _value = _builder->CreateICmpNE(_value, null_ptr, "ind_to_bool");
        return;
    }
    // ── null → bool: always false ────────────────────────────────────────────
    if(type::is_null(source_type) && type::is_prim_bool(target_type)) {
        _value = _builder->getFalse();
        return;
    }

    // ── null → callable: the zeroed `{ null, null }` fat value ───────────────
    if (type::is_null(source_type) && type::is_fat_callable(target_type)) {
        auto* callable_ty = llvm::dyn_cast_or_null<llvm::StructType>(
            _context->get_llvm_type(type::remove_const(target_type)));
        if (!callable_ty) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F05D), expr.first_lexeme(),
                "Internal error: the callable target of a 'null' cast has no LLVM struct type");
        }
        _value = llvm::ConstantAggregateZero::get(callable_ty);
        return;
    }

    // ── null → indirection: emit a null pointer constant of the target type ──
    // All indirection kinds (pointer/link/view/owner) share the same opaque
    // pointer representation at the LLVM IR level.
    if(type::is_null(source_type) &&
       (type::is_pointer(target_type) || type::is_link(target_type) ||
        type::is_view(target_type) || type::is_owner(target_type))) {
        _value = llvm::ConstantPointerNull::get(llvm::PointerType::get(_builder->getContext(), 0));
        return;
    }

    // ── Indirection reinterpret: owner ↔ pointer ↔ link ↔ view ────────────
    // All indirection types share the same LLVM opaque-pointer representation,
    // so an owner-to-pointer borrow (or any other combination) is a no-op cast
    // when the inner types match.  We must NOT short-circuit when inner types
    // differ (e.g. Base* → Derived~ requires a dynamic cast).
    {
        auto is_heap_indirection = [](const std::shared_ptr<type>& t) {
            return type::is_owner(t) || type::is_pointer(t) ||
                   type::is_link(t) || type::is_view(t);
        };
        if (is_heap_indirection(source_type) && is_heap_indirection(target_type)) {
            auto src_inner = type::remove_const(source_type->get_subtype());
            auto tgt_inner = type::remove_const(target_type->get_subtype());
            bool match = (src_inner == tgt_inner);
            if (!match) {
                // Check array element const-widening: array<T> matches array<const<T>>
                auto sa = std::dynamic_pointer_cast<array_type>(src_inner);
                auto ta = std::dynamic_pointer_cast<array_type>(tgt_inner);
                if (sa && ta && !sa->is_sized() && !ta->is_sized()) {
                    match = (type::remove_const(sa->get_subtype()) == type::remove_const(ta->get_subtype()));
                }
            }
            if (match) {
                _value = nullptr;
                expr.sub_expr()->accept(*this);
                return;
            }
        }
        // indirection → reference: owner/ptr/lnk/pin<T> → ref<T>
        // Both are opaque pointers at LLVM IR level — no-op cast.
        // Also handles array element const-widening: array<T> → array<const<T>>.
        if (is_heap_indirection(source_type) && type::is_reference(target_type)) {
            auto src_inner = type::remove_const(source_type->get_subtype());
            auto tgt_inner = type::remove_const(std::dynamic_pointer_cast<reference_type>(target_type)->get_subtype());
            bool match = (src_inner == tgt_inner);
            if (!match) {
                // Check array element const-widening: array<T> matches array<const<T>>
                auto sa = std::dynamic_pointer_cast<array_type>(src_inner);
                auto ta = std::dynamic_pointer_cast<array_type>(tgt_inner);
                if (sa && ta && !sa->is_sized() && !ta->is_sized()) {
                    match = (type::remove_const(sa->get_subtype()) == type::remove_const(ta->get_subtype()));
                }
            }
            if (match) {
                _value = nullptr;
                expr.sub_expr()->accept(*this);
                if (type::is_owner(source_type)) track_borrowed_owner_rvalue(expr, source_type, _value);
                return;
            }
        }
    }

    // ── Dynamic cast (RTTI-based): checked class/interface casts ─────────────
    {
        // Helper: extract struct_type from any indirection or ref<indirection> or ref<struct>
        auto get_pointed_struct = [](const std::shared_ptr<type>& t) -> std::shared_ptr<struct_type> {
            auto effective = t;
            if (auto ref = std::dynamic_pointer_cast<reference_type>(t)) {
                auto inner = ref->get_referenced_type();
                if (type::is_any_indirection(inner)) effective = inner;
                else return std::dynamic_pointer_cast<struct_type>(type::remove_const(inner));
            }
            if (auto own = std::dynamic_pointer_cast<owner_type>(type::remove_const(effective)))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(own->get_owned_type()));
            if (auto lnk = std::dynamic_pointer_cast<link_type>(effective))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(lnk->get_linked_type()));
            if (auto view_var = std::dynamic_pointer_cast<view_type>(effective))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(view_var->get_viewed_type()));
            if (auto ptr = std::dynamic_pointer_cast<pointer_type>(effective))
                return std::dynamic_pointer_cast<struct_type>(type::remove_const(ptr->get_pointed_type()));
            return nullptr;
        };
        auto src_st_type = get_pointed_struct(source_type);
        auto tgt_st_type = type::is_owner(type::remove_const(target_type))
            ? std::shared_ptr<struct_type>{} : get_pointed_struct(target_type);
        if (src_st_type && tgt_st_type) {
            auto src_st = src_st_type->get_struct();
            auto tgt_st = tgt_st_type->get_struct();
            auto borrowed_owner = type::is_reference(source_type)
                ? type::remove_const(source_type->get_subtype()) : type::remove_const(source_type);
            const bool same_type_owner_borrow = src_st == tgt_st && type::is_owner(borrowed_owner);
            bool is_dynamic = src_st && tgt_st && !same_type_owner_borrow &&
                ((tgt_st->is_derived_from(src_st)) ||
                 src_st->is_interface() || tgt_st->is_interface()) &&
                src_st->has_rtti() && tgt_st->has_rtti();
            if (is_dynamic) {
                emit_dynamic_cast(expr, src_st_type, tgt_st_type);
                return;
            }
        }
    }

    // Step 2: Primitive-to-primitive: emit trunc/zext/sext/fptrunc/fpext/sitofp/fptosi
    if(!type::is_primitive(source_type) || !type::is_primitive(target_type)) {
        // ── Generic erasure: both sides are indirection types (all `ptr` in LLVM IR) ──
        // When generic synthesis maps T to byte*, we get casts like byte** → IntBox*
        // which are no-ops at LLVM IR level (opaque pointers).
        bool both_indirections =
            (type::is_any_indirection(source_type) || type::is_reference(source_type)) &&
            (type::is_any_indirection(target_type) || type::is_reference(target_type));
        if (both_indirections) {
            // All indirections are `ptr` at LLVM IR level — just emit the sub-expression.
            _value = nullptr;
            expr.sub_expr()->accept(*this);
            return;
        }
        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_CAST_NOT_SUPPORTED), expr.first_lexeme(),
            "Casting between non-primitive types is not yet supported: "
            "cannot cast from '{}' to '{}'; only casts between primitive types are currently implemented",
            {source_type->to_string(), target_type->to_string()});
    }
    // Strip const before casting to primitive_type: a `const T` source (e.g. reading
    // through a const array/reference) must still be castable exactly like a plain `T`.
    auto src = std::dynamic_pointer_cast<primitive_type>(type::remove_const(source_type));
    auto tgt = std::dynamic_pointer_cast<primitive_type>(type::remove_const(target_type));

    // Step 3: Pointer/link/view/owner casts: bitcast or GEP for struct upcast
    _value = nullptr;
    expr.sub_expr()->accept(*this);
    if(!_value) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F034), expr.first_lexeme(),
            "Internal error: the expression being cast produced no LLVM value; "
            "this indicates a code-generation bug in the sub-expression");
    }
    reanchor_cast_location();

    // Step 4: Struct upcast: GEP to base sub-object at known offset
    if(src->is_boolean()) {
        if(tgt->is_integer()) {
            // Bool is logically 0 or 1: always zero-extend, regardless of target signedness.
            _value = _builder->CreateZExt(_value, _builder->getIntNTy(tgt->type_size()));
        } else if (tgt->is_float()) {
            if(*tgt == primitive_type::FLOAT) {
                auto ftype = _context->get_llvm_type(tgt);
                auto ftrue = llvm::ConstantFP::get(ftype, llvm::APFloat(1.0f));
                auto ffalse = llvm::ConstantFP::get(ftype, llvm::APFloat(0.0f));
                _value = _builder->CreateSelect(_value, ftrue, ffalse);
            } else if(*tgt == primitive_type::DOUBLE) {
                auto dtype = _context->get_llvm_type(tgt);
                auto dtrue = llvm::ConstantFP::get(dtype, llvm::APFloat(1.0));
                auto dfalse = llvm::ConstantFP::get(dtype, llvm::APFloat(0.0));
                _value = _builder->CreateSelect(_value, dtrue, dfalse);
            } // else must not happen
        } else {
            // Support other types
        }
    } else if(src->is_integer()) {
        if(tgt->is_boolean()) {
            _value = _builder->CreateICmpNE(_value, _builder->getIntN(src->type_size(), 0));
        } else if (tgt->is_integer()) {
            bool is_safe_const_cast = false;
            if (expr.sub_expr() && expr.sub_expr()->is_constant()) {
                const auto& cval = expr.sub_expr()->get_constant_value();
                if (cval.is_integer() || cval.is_bool()) {
                    size_t tgt_bits = tgt->type_size();
                    const auto exact = cval.integer_bits();
                    if (exact && (src->is_unsigned() != tgt->is_unsigned())) {
                        const bool negative = exact->is_signed && static_cast<int128_t>(exact->bits) < 0;
                        if (!negative) {
                            const size_t value_bits = tgt->is_signed() ? tgt_bits - 1 : tgt_bits;
                            is_safe_const_cast = value_bits >= 128 || (exact->bits >> value_bits) == 0;
                        }
                    }
                }
            }

            if (tgt->is_signed()) {
                if (src->is_unsigned() && !is_safe_const_cast) {
#ifdef KLANG_WARN_CAST_UNSIGNED_TO_SIGNED
                    auto d = k::log::diagnostic::make_warning(static_cast<unsigned int>(k::diag::type_diag::WARN_CAST_UNSIGNED_TO_SIGNED),
                        "Casting an unsigned integer to a signed integer of the same size may produce "
                        "unexpected results if the value exceeds the signed range (overflow is implementation-defined)");
                    if (auto pos = expr.first_lexeme()) d.at(*pos);
                    report(d);
#endif
                }
            } else /* if (tgt->is_unsigned())*/  {
                if (src->is_signed() && !is_safe_const_cast) {
#ifdef KLANG_WARN_CAST_SIGN_CHANGE
                    auto d = k::log::diagnostic::make_warning(static_cast<unsigned int>(k::diag::type_diag::WARN_CAST_SIGN_CHANGE),
                        "Casting a signed integer to an unsigned integer may reinterpret negative values "
                        "as large positive values (two's complement wrap-around)");
                    if (auto pos = expr.first_lexeme()) d.at(*pos);
                    report(d);
#endif
                }
            }
            // Extension type depends on source signedness:
            // Step 7: Enum ↔ underlying: emit zext/trunc as needed
            // unsigned source → ZExt, signed source → SExt. Truncation is the same either way.
            if (src->is_unsigned()) {
                _value = _builder->CreateZExtOrTrunc(_value, _context->get_llvm_type(tgt));
            } else {
                _value = _builder->CreateSExtOrTrunc(_value, _context->get_llvm_type(tgt));
            }
        } else if (tgt->is_float()) {
            if(src->is_unsigned()) {
                if(*tgt == primitive_type::FLOAT) {
                    _value = _builder->CreateUIToFP(_value, _builder->getFloatTy());
                } else if(*tgt == primitive_type::DOUBLE) {
                    _value = _builder->CreateUIToFP(_value, _builder->getDoubleTy());
                } /* else must not happen */
            } else {
                if(*tgt == primitive_type::FLOAT) {
                    _value = _builder->CreateSIToFP(_value, _builder->getFloatTy());
                } else if(*tgt == primitive_type::DOUBLE) {
                    _value = _builder->CreateSIToFP(_value, _builder->getDoubleTy());
                } /* else must not happen */
            }
        } else {
            // Support other types
        }
    } else if(src->is_float()) {
        if(tgt->is_boolean()) {
            _value = _builder->CreateFCmpUNE(_value, llvm::ConstantFP::get(_context->get_llvm_type(src), 0.0));
        } else if(tgt->is_integer()) {
            if(tgt->is_unsigned()) {
                _value = _builder->CreateFPToUI(_value, _context->get_llvm_type(tgt));
            } else {
                _value = _builder->CreateFPToSI(_value, _context->get_llvm_type(tgt));
            }
        } else if(tgt->is_float()) {
            if(*src == primitive_type::FLOAT && *tgt == primitive_type::DOUBLE) {
                _value = _builder->CreateFPExt(_value, _context->get_llvm_type(tgt));
            } else if(*src == primitive_type::DOUBLE && *tgt == primitive_type::FLOAT) {
                _value = _builder->CreateFPTrunc(_value, _context->get_llvm_type(tgt));
            } else {
                // Do nothing, float type is already aligned
            }
        } else{
            // Support other types
        }
    } else {
        // Support other types
    }
}


// ─── Dynamic cast (RTTI-based): emit_dynamic_cast ────────────────────────────
//
// Called from visit_cast_expression when types require a runtime RTTI check.
// source and target are class/interface indirections.
// Algorithm:
//  1. Evaluate source → raw subobject pointer.
//  2. Ask the runtime to resolve source/target subobject entries in the
//     dynamic class's RTTI cast map and compute the adjusted target pointer.
//  3. On a mismatch or null source: return null.
//  4. If expr.null_is_fatal(): emit the established non-null failure path.
//
/**
 * Emit the call to the runtime cast helper for a source pointer.
 * Returns the adjusted pointer, or null when the dynamic object does not match the target.
 */
llvm::Value* implementation_generator::emit_rtti_adjust_call(
        std::shared_ptr<struct_type> src_st_type,
        std::shared_ptr<struct_type> tgt_st_type,
        llvm::Value* base_raw,
        const lex::opt_any_lexeme& lexeme)
{
    auto& llvm_ctx  = _builder->getContext();
    auto* ptr_ty    = llvm::PointerType::get(llvm_ctx, 0);

    auto src_st = src_st_type->get_struct();
    auto tgt_st = tgt_st_type->get_struct();

    // Find the RTTI global for the target class/annotation
    auto tgt_vt = tgt_st->get_vtable();
    std::string rtti_name = tgt_vt && !tgt_vt->rtti_symbol.empty()
        ? tgt_vt->rtti_symbol : mangler::mangle_rtti(tgt_st->get_name());
    llvm::GlobalVariable* tgt_rtti_gv = _context->module().getNamedGlobal(rtti_name);
    if (!tgt_rtti_gv && has_external_rtti_definition(tgt_st)) {
        tgt_rtti_gv = get_or_declare_typeinfo_global(_context->module(), rtti_name, true);
    }
    if (!tgt_rtti_gv) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F041), lexeme,
            "emit_dynamic_cast: RTTI global '{}' not found in module",
            {rtti_name});
    }
    if (tgt_vt) tgt_vt->llvm_rtti_global = tgt_rtti_gv;

    std::string source_rtti_name = mangler::mangle_rtti(src_st->get_name());
    llvm::GlobalVariable* source_rtti_gv =
        _context->module().getNamedGlobal(source_rtti_name);
    if (!source_rtti_gv) {
        source_rtti_gv = new llvm::GlobalVariable(
            _context->module(), aggregate_rtti_value_type(llvm_ctx), true,
            llvm::GlobalValue::ExternalLinkage, nullptr, source_rtti_name);
    }

    auto* cast_fn_type = llvm::FunctionType::get(
        ptr_ty, {ptr_ty, ptr_ty, ptr_ty}, false);
    auto cast_fn = _context->module().getOrInsertFunction(
        "__k_dynamic_cast_adjust", cast_fn_type);
    return _builder->CreateCall(
        cast_fn, {base_raw, source_rtti_gv, tgt_rtti_gv}, "dyncast_result");
}

/**
 * Emit RTTI-based dynamic cast IR for a cast_expression.
 *
 * Steps:
 *   1. Pass the source pointer and static source/target RTTI identities to the
 *      runtime helper, which checks the dynamic object's cast map.
 *   2. If null_is_fatal: emit a null check + fatal trap.
 *   3. Set _value to the adjusted cast result.
 */
void implementation_generator::emit_dynamic_cast(
        cast_expression& expr,
        std::shared_ptr<struct_type> src_st_type,
        std::shared_ptr<struct_type> tgt_st_type)
{
    set_debug_location(expr.first_lexeme());

    auto& llvm_ctx  = _builder->getContext();
    auto* ptr_ty    = llvm::PointerType::get(llvm_ctx, 0);

    auto source_type = expr.sub_expr()->get_type();

    auto src_st = src_st_type->get_struct();
    auto tgt_st = tgt_st_type->get_struct();

    if (!src_st || !tgt_st || !src_st->has_rtti() || !tgt_st->has_rtti()) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F040), expr.first_lexeme(),
            "emit_dynamic_cast: source or target is not a class/interface/annotation aggregate");
    }

    // ── 1. Evaluate sub-expression → raw base pointer ────────────────────────
    _value = nullptr;
    expr.sub_expr()->accept(*this);
    if (!_value) return;
    set_debug_location(expr.first_lexeme());
    llvm::Value* base_raw = _value;

    // If source is ref<lnk/pin/ptr/owner>, load the stored pointer value.
    {
        if (auto ref_t = std::dynamic_pointer_cast<reference_type>(source_type)) {
            auto inner = type::remove_const(ref_t->get_referenced_type());
            if (type::is_pointer(inner) || type::is_link(inner) || type::is_view(inner) || type::is_owner(inner)) {
                base_raw = _builder->CreateLoad(ptr_ty, base_raw, "dyncast_load_indir");
            }
        }
    }

    // ── 1b. Null-source guard for nullable indirections ─────────────────────
    // If the source is a nullable indirection (ptr, view, owner), the raw
    // pointer may be null.  Loading the vptr from null would segfault, so we
    // must check before proceeding with the RTTI comparison.
    {
        bool src_nullable = type::is_nullable_indirection(source_type);
        if (!src_nullable) {
            if (auto ref_t = std::dynamic_pointer_cast<reference_type>(source_type)) {
                src_nullable = type::is_nullable_indirection(ref_t->get_referenced_type());
            }
        }
        if (src_nullable) {
            auto target_type = expr.get_cast_type();
            if (_null_failure_bb && type::is_link(target_type)) {
                // Soft-fail: branch to else/continue if source is null.
                set_debug_location(expr.first_lexeme());
                auto* cur_fn = _builder->GetInsertBlock()->getParent();
                auto* ok_bb = llvm::BasicBlock::Create(llvm_ctx, "dyncast_src_ok", cur_fn);
                auto* is_null = _builder->CreateICmpEQ(
                    base_raw,
                    llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_ty)),
                    "dyncast_src_null");
                _builder->CreateCondBr(is_null, _null_failure_bb, ok_bb);
                _builder->SetInsertPoint(ok_bb);
                set_debug_location(expr.first_lexeme());
            } else if (expr.null_is_fatal()) {
                // Fatal: trap if source is null.
                set_debug_location(expr.first_lexeme());
                auto* fatal_fn = get_or_declare_fatal_null_function("__k_fatal_null_dyncast");
                emit_null_check(base_raw, fatal_fn, "dyncast_src");
                set_debug_location(expr.first_lexeme());
            }
            // The runtime cast helper handles null for nullable targets.
        }
    }

    // ── 2. Call the runtime cast helper ───────────────────────────────────────
    set_debug_location(expr.first_lexeme());
    llvm::Value* result = emit_rtti_adjust_call(src_st_type, tgt_st_type, base_raw, expr.first_lexeme());

    // Step 4: If null_is_fatal: emit a null check + fatal trap
    // ── 8. Fatal-null check for lnk/ref targets ───────────────────────────────
    if (expr.null_is_fatal()) {
        set_debug_location(expr.first_lexeme());
        auto* fatal_fn = get_or_declare_fatal_null_function("__k_fatal_null_dyncast");
        // For link targets inside an if-condition, soft-fail to _null_failure_bb
        // instead of trapping.  Ref targets remain unconditionally fatal.
        auto target_type = expr.get_cast_type();
        llvm::BasicBlock* soft_bb = (_null_failure_bb && type::is_link(target_type))
                                     ? _null_failure_bb : nullptr;
        emit_null_check(result, fatal_fn, "dyncast", soft_bb);
        set_debug_location(expr.first_lexeme());
    }

    // Step 5: Set _value to the cast result pointer
    _value = result;
}

//
// Fatal null helpers
//

llvm::Function* implementation_generator::get_or_declare_fatal_null_function(const std::string& name) {
    llvm::Module& mod = get_module();
    if (auto* existing = mod.getFunction(name)) {
        return existing;
    }
    auto& llvm_ctx = mod.getContext();
    auto* void_ty  = llvm::Type::getVoidTy(llvm_ctx);
    auto* fn_type  = llvm::FunctionType::get(void_ty, false);
    auto* fn = llvm::Function::Create(fn_type, llvm::Function::ExternalLinkage, name, mod);
    fn->addFnAttr(llvm::Attribute::NoReturn);
    fn->addFnAttr(llvm::Attribute::Cold);
    // NOTE: do NOT add NoUnwind — these functions throw K FatalError exceptions!
    // Body is provided by libk — only emit the extern declaration.
    return fn;
}

void implementation_generator::emit_null_check(llvm::Value* ptr_value, llvm::Function* fatal_fn, const std::string& label,
                                               llvm::BasicBlock* soft_fail_bb) {
    auto current_debug_loc = _builder->getCurrentDebugLocation();

    auto* fn   = _builder->GetInsertBlock()->getParent();
    auto& ctx  = _builder->getContext();
    auto* ptr_ty = llvm::PointerType::get(ctx, 0);
    auto* ok_bb   = llvm::BasicBlock::Create(ctx, label + "_ok",   fn);
    auto* is_null = _builder->CreateICmpEQ(
        ptr_value, llvm::ConstantPointerNull::get(ptr_ty), label + "_is_null");
    if (soft_fail_bb) {
        // Soft-fail mode: branch to the provided block (e.g. if-else or if-continue)
        // instead of trapping. Used for link assignments in if-conditions.
        _builder->CreateCondBr(is_null, soft_fail_bb, ok_bb);
    } else {
        // Normal mode: throw a FatalError-derived exception on null.
        auto* null_bb = llvm::BasicBlock::Create(ctx, label + "_null", fn);
        _builder->CreateCondBr(is_null, null_bb, ok_bb);
        _builder->SetInsertPoint(null_bb);
        _builder->SetCurrentDebugLocation(current_debug_loc);
        auto* unwind_dest = current_unwind_dest();
        if (unwind_dest) {
            // Inside exception context: use invoke so the exception unwinds correctly
            auto* unreachable_bb = llvm::BasicBlock::Create(ctx, label + "_unreachable", fn);
            _builder->CreateInvoke(
                fatal_fn->getFunctionType(), fatal_fn,
                unreachable_bb, unwind_dest, {});
            _builder->SetInsertPoint(unreachable_bb);
            _builder->SetCurrentDebugLocation(current_debug_loc);
            _builder->CreateUnreachable();
        } else {
            // No exception context: plain call (exception propagates past this frame)
            auto* call = _builder->CreateCall(fatal_fn, {});
            call->setDoesNotReturn();
            _builder->CreateUnreachable();
        }
    }
    _builder->SetInsertPoint(ok_bb);
    _builder->SetCurrentDebugLocation(current_debug_loc);
}

llvm::Function* implementation_generator::get_or_declare_fatal_memory_function() {
    llvm::Module& mod = get_module();
    const char* name = "__k_fatal_memory_allocation";
    if (auto* existing = mod.getFunction(name)) {
        return existing;
    }
    auto& llvm_ctx = mod.getContext();
    auto* void_ty = llvm::Type::getVoidTy(llvm_ctx);
    auto* fn_type = llvm::FunctionType::get(void_ty, false);
    auto* fn = llvm::Function::Create(fn_type, llvm::Function::ExternalLinkage, name, mod);
    fn->addFnAttr(llvm::Attribute::NoReturn);
    fn->addFnAttr(llvm::Attribute::Cold);
    // NOTE: do NOT add NoUnwind — this function throws a K OutOfMemory!
    return fn;
}

void implementation_generator::emit_alloc_null_check(llvm::Value* alloc_result, const std::string& label) {
    auto current_debug_loc = _builder->getCurrentDebugLocation();

    auto* fn = _builder->GetInsertBlock()->getParent();
    auto& ctx = _builder->getContext();
    auto* ptr_ty = llvm::PointerType::get(ctx, 0);

    auto* ok_bb   = llvm::BasicBlock::Create(ctx, label + "_ok", fn);
    auto* fail_bb = llvm::BasicBlock::Create(ctx, label + "_fail", fn);

    auto* is_null = _builder->CreateICmpEQ(
        alloc_result, llvm::ConstantPointerNull::get(ptr_ty), label + "_is_null");
    _builder->CreateCondBr(is_null, fail_bb, ok_bb);

    // Fail block: call/invoke __k_fatal_memory_allocation (throws OutOfMemory)
    _builder->SetInsertPoint(fail_bb);
    _builder->SetCurrentDebugLocation(current_debug_loc);
    auto* fatal_fn = get_or_declare_fatal_memory_function();
    auto* unwind_dest = current_unwind_dest();
    if (unwind_dest) {
        // Inside exception context: use invoke so the exception unwinds correctly
        auto* unreachable_bb = llvm::BasicBlock::Create(ctx, label + "_unreachable", fn);
        _builder->CreateInvoke(
            fatal_fn->getFunctionType(), fatal_fn,
            unreachable_bb, unwind_dest, {});
        _builder->SetInsertPoint(unreachable_bb);
        _builder->SetCurrentDebugLocation(current_debug_loc);
        _builder->CreateUnreachable();
    } else {
        // No exception context: plain call (exception propagates past this frame)
        auto* call = _builder->CreateCall(fatal_fn, {});
        call->setDoesNotReturn();
        _builder->CreateUnreachable();
    }

    // Continue in the success block
    _builder->SetInsertPoint(ok_bb);
    _builder->SetCurrentDebugLocation(current_debug_loc);
}


} // namespace k::model::gen
