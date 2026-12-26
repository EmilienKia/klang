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
#include "resolvers_type_ref.hpp"
#include "resolvers_aggregate.hpp"
#include "resolvers_signature.hpp"
#include "resolvers_symbol.hpp"
#include "resolvers_scope_lookup.hpp"
#include "resolvers_constexpr.hpp"
#include "gen_helpers.hpp"
#include "gen_intrinsics.hpp"
#include "gen_callable_helpers.hpp"
#include "ffi_validation.hpp"
#include "../model/imported.hpp"
#include "../model/statements.hpp"
#include "../model/expressions.hpp"
#include "../model/template.hpp"
#include "../model/template_instantiator.hpp"
#include "../model/template_deduction.hpp"
#include "../model/constant_evaluator.hpp"
#include "../model/tools/kdi_type_converter.hpp"
#include "../common/operator_names.hpp"
#include "../common/llvm_scope_exit.hpp"
#include "../parse/ast.hpp"
#include <kdi.hpp>
#include <llvm/IR/DerivedTypes.h>
#include <queue>
#include <set>
#include <unordered_set>
#include <functional>
#include "../errors.hpp"
namespace k::model::gen {

namespace {

const kdi::kdi_template_def* find_kdi_template_def(const kdi::kdi_namespace& ns,
                                                   const std::string& fq_name) {
    for (const auto& tdef : ns.template_defs) {
        if (tdef.fq_name == fq_name) {
            return &tdef;
        }
    }
    for (const auto& child : ns.namespaces) {
        if (auto* found = find_kdi_template_def(child, fq_name)) {
            return found;
        }
    }
    return nullptr;
}

void collect_matching_kdi_method_template_defs(
    const kdi::kdi_namespace& ns,
    const std::string& method_name,
    size_t param_count,
    std::vector<const kdi::kdi_template_def*>& matches) {
    for (const auto& tdef : ns.template_defs) {
        if (!tdef.aggregate_signature) continue;
        for (const auto& method_sig : tdef.aggregate_signature->methods) {
            if (method_sig.name == method_name && method_sig.params.size() == param_count) {
                matches.push_back(&tdef);
                break;
            }
        }
    }
    for (const auto& child : ns.namespaces) {
        collect_matching_kdi_method_template_defs(child, method_name, param_count, matches);
    }
}

const kdi::kdi_template_def* find_imported_kdi_template_def(const unit& u,
                                                            const std::string& fq_name) {
    for (const auto& imp : u.get_imports()) {
        if (imp.kdi) {
            if (auto* found = find_kdi_template_def(imp.kdi->unit.root_ns, fq_name)) {
                return found;
            }
        }
    }
    for (const auto& tdep : u.get_transitive_kdis()) {
        if (tdep) {
            if (auto* found = find_kdi_template_def(tdep->unit.root_ns, fq_name)) {
                return found;
            }
        }
    }
    return nullptr;
}

const kdi::kdi_template_def* find_unique_imported_kdi_method_template_def(
    const unit& u,
    const std::string& method_name,
    size_t param_count) {
    std::vector<const kdi::kdi_template_def*> matches;
    for (const auto& imp : u.get_imports()) {
        if (imp.kdi) {
            collect_matching_kdi_method_template_defs(
                imp.kdi->unit.root_ns, method_name, param_count, matches);
        }
    }
    for (const auto& tdep : u.get_transitive_kdis()) {
        if (tdep) {
            collect_matching_kdi_method_template_defs(
                tdep->unit.root_ns, method_name, param_count, matches);
        }
    }
    return matches.size() == 1 ? matches.front() : nullptr;
}

std::shared_ptr<type> build_model_type_from_kdi_signature(const kdi::kdi_type& sig_type,
                                                          const kdi::kdi_template_def& tdef,
                                                          unit& owner,
                                                          const std::shared_ptr<context>& ctx) {
    std::unordered_set<std::string> param_names;
    for (const auto& param : tdef.params) {
        if (!param.name.empty()) {
            param_names.insert(param.name);
        }
    }

    ctx->push_template_param_scope(param_names);
    auto guard = k::make_scope_exit([&] { ctx->pop_template_param_scope(); });

    return k::model::kdi_type_to_model_type(
        sig_type, owner, ctx, kdi_type_conversion::template_signature);
}

} // namespace

// type_reference_resolver

//
// Type resolver
//

/**
 * Check function visibility from access site.
 * - Namespace-level functions: public = open, protected = same module, private = same ns.
 * - Struct member functions: private = declaring struct (or nested) and friends;
 *   protected additionally permits derived structs and friends.
 * Static constructors and destructors inherit the struct's own visibility — they are not
 * individually checked (their owner struct visibility gates them).
 */
void type_reference_resolver::check_function_visibility(const function& func, const element& access_site) {
    auto vis = func.get_visibility();
    if (vis == PUBLIC) return;

    auto owner_agg = std::const_pointer_cast<aggregate>(func.get_owner());
    if (owner_agg) {
        if (scope_lookup::is_struct_member_accessible(vis, *owner_agg, owner_agg, _function_stack)) return;
        if (scope_lookup::is_friend_of(*owner_agg, _function_stack, _unit)) return;
        throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_FUNC_CTOR_ACCESS_DENIED), func.get_ast_function_decl() ? lex::opt_any_lexeme{lex::any_lexeme{func.get_ast_function_decl()->name}} : lex::opt_any_lexeme{},
            "{} member function '{}' of struct '{}' is not accessible here; "
            "it can only be called from member functions of '{}'{}",
            {vis == PROTECTED ? "protected" : "private",
             func.get_short_name(), owner_agg->get_short_name(), owner_agg->get_short_name(),
             vis == PROTECTED ? " or its subclasses or friends" : " or its friends"});
    } else {
        // Namespace-level function
        auto owner_ns = scope_lookup::enclosing_namespace(func);
        if (!owner_ns) return;

        const element* site = &access_site;
        if (!_function_stack.empty()) site = _function_stack.back().get();

        auto caller = dynamic_cast<const function*>(site);
        if (vis == PRIVATE && caller
            && caller->get_template_definition_scope() == owner_ns) {
            return;
        }
        if (vis == PRIVATE && owner_ns->get_short_name().starts_with("__kdi_private_")) {
            for (auto declaration = access_site.shared_as<const element>(); declaration;
                 declaration = declaration->parent<element>()) {
                if (auto fn = std::dynamic_pointer_cast<const function>(declaration)) {
                    auto info = fn->get_tpl_info();
                    if (fn->get_template_definition_scope() == owner_ns
                        || (info && info->private_definition_scope == owner_ns)) return;
                }
                if (auto agg = std::dynamic_pointer_cast<const aggregate>(declaration)) {
                    auto info = agg->get_tpl_info();
                    if (info && info->private_definition_scope == owner_ns) return;
                }
            }
        }

        if (vis == PROTECTED) {
            auto owner_root = scope_lookup::root_namespace(*owner_ns);
            if (!owner_root || scope_lookup::is_in_same_module(*site, *owner_root)) return;
            throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_FUNC_ACCESS_DENIED), func.get_ast_function_decl() ? lex::opt_any_lexeme{lex::any_lexeme{func.get_ast_function_decl()->name}} : lex::opt_any_lexeme{},
                "protected function '{}' is only accessible within the same module; "
                "it is declared in module '{}' but accessed from outside",
                {func.get_short_name(), owner_root->get_short_name()});
        } else {
            if (!owner_ns->get_short_name().starts_with("__kdi_private_")
                && scope_lookup::is_in_same_namespace(*site, *owner_ns)) return;
            throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_FUNC_ACCESS_DENIED), func.get_ast_function_decl() ? lex::opt_any_lexeme{lex::any_lexeme{func.get_ast_function_decl()->name}} : lex::opt_any_lexeme{},
                "private function '{}' is only accessible within namespace '{}'; "
                "it cannot be called from outside that namespace",
                {func.get_short_name(), owner_ns->get_short_name()});
        }
    }
}

void type_reference_resolver::check_constructor_visibility(const constructor& ctor, const element& access_site) {
    auto vis = ctor.get_visibility();
    if (vis == PUBLIC) return;

    auto owner_agg = std::const_pointer_cast<aggregate>(ctor.get_owner());
    if (!owner_agg) return;

    if (scope_lookup::is_struct_member_accessible(vis, *owner_agg, owner_agg, _function_stack)) return;
    if (scope_lookup::is_friend_of(*owner_agg, _function_stack, _unit)) return;
    if (dynamic_cast<const enumeration*>(&access_site)) {
        for (auto scope = access_site.parent<element>(); scope; scope = scope->parent<element>()) {
            auto enclosing = std::dynamic_pointer_cast<const aggregate>(scope);
            if (!enclosing) continue;
            if (enclosing == owner_agg || (vis == PROTECTED && enclosing->is_derived_from(owner_agg)))
                return;
        }
    }

    throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_FUNC_CTOR_VISIBILITY_MISMATCH), ctor.get_ast_function_decl() ? lex::opt_any_lexeme{lex::any_lexeme{ctor.get_ast_function_decl()->name}} : lex::opt_any_lexeme{},
        "{} constructor of struct '{}' is not accessible here; "
        "it can only be called from member functions of '{}'{}",
        {vis == PROTECTED ? "protected" : "private",
         owner_agg->get_short_name(), owner_agg->get_short_name(),
         vis == PROTECTED ? " or its subclasses or friends" : " or its friends"});
}

// Mirrors the copy-site sequence of adapt_reference_load_value, including its
// early deleted-constructor diagnostic (throw_on_failure).
std::shared_ptr<constructor> type_reference_resolver::resolve_copy_constructor(
    const std::shared_ptr<type>& value_type, const std::shared_ptr<expression>& source,
    const element& access_site) {
    auto structure = std::dynamic_pointer_cast<struct_type>(
        type::canonical(type::remove_const(type::canonical(value_type))));
    auto owner = structure ? structure->get_struct() : nullptr;
    if (!owner) return nullptr;
    auto copies = copy_constructors_of(*owner);
    if (copies.empty()) return nullptr;
    auto [selected, adapted] = get_best_matching_constructor(
        copies, {source}, true, access_site.get_interest_lexeme());
    check_constructor_visibility(*selected, access_site);
    check_call_contract(*selected, access_site.get_interest_lexeme());
    return selected;
}

/**
 * Resolve an aggregate (structure or class) by qualified name descending from elem, without climbing to parents.
 */
std::shared_ptr<aggregate>
type_reference_resolver::resolve_struct_from(const element& elem, const k::name& qualified_name) {
    if (qualified_name.empty()) return {};

    if (qualified_name.size() == 1) {
        // Simple name: look for aggregate directly in this element
        if (auto st_holder = dynamic_cast<const aggregate_holder*>(&elem)) {
            if (auto agg = st_holder->get_aggregate(qualified_name.front())) {
                return agg;
            }
        }
        return {};
    }

    // Qualified: first component is namespace or aggregate, rest continues recursively
    const auto& first = qualified_name.front();
    const auto  rest  = qualified_name.without_front();

    // Try child namespace
    if (auto nspc = dynamic_cast<const ns*>(&elem)) {
        if (auto child = nspc->get_child_namespace(first)) {
            if (auto st = resolve_struct_from(*child, rest)) {
                return st;
            }
        }
    }

    // Try nested aggregate
    if (auto st_holder = dynamic_cast<const aggregate_holder*>(&elem)) {
        if (auto agg = st_holder->get_aggregate(first)) {
            if (auto nested = resolve_struct_from(*agg, rest)) return nested;
        }
    }

    return {};
}

/**
 * Resolve a struct type from the root namespace of the unit.
 * name_without_prefix must have the :: prefix already stripped.
 *
 * Strategy (mirrors resolve_symbol_from_root):
 *  1. If the first component matches the last part of the module name, skip it
 *     and continue from the root namespace.
 *  2. Otherwise resolve directly from the root namespace (omit module prefix).
 */
std::shared_ptr<type>
type_reference_resolver::resolve_type_from_root(const k::name& name_without_prefix) {
    if (name_without_prefix.empty()) return {};

    auto root_ns = _unit.get_root_namespace();
    if (!root_ns) return {};

    const auto unit_name = _unit.get_unit_name().without_root_prefix();

    // A local self-prefix spans the complete module name.
    if (!unit_name.empty() && name_without_prefix.start_with(unit_name)) {
        auto rest = name_without_prefix.without_front(unit_name.size());
        if (!rest.empty()) {
            if (auto st = resolve_struct_from(*root_ns, rest)) {
                return st->get_struct_type();
            }
        }
        // Fall through to strategy 2
    }

    // Strategy 2: resolve directly from root namespace (omit module prefix)
    if (auto st = resolve_struct_from(*root_ns, name_without_prefix)) {
        return st->get_struct_type();
    }

    // Strategy 2b: local enums/unions — navigate the namespace tree from the root.
    // resolve_struct_from only handles aggregates, so multi-part enum/union names
    // (e.g. ::k::io::StreamOutOfData) must be resolved here explicitly. This keeps
    // the resulting type identity consistent with resolve_type_by_name so that two
    // instantiations of the same template (e.g. return type vs static-factory call)
    // share one struct_type.
    {
        std::vector<k::name> candidates_names;
        candidates_names.push_back(name_without_prefix);
        if (!unit_name.empty() && name_without_prefix.start_with(unit_name)) {
            auto rest = name_without_prefix.without_front(unit_name.size());
            if (!rest.empty()) candidates_names.push_back(rest);
        }
        for (const auto& cand : candidates_names) {
            if (cand.size() == 1) {
                if (auto en = root_ns->get_enum(cand.front())) return en->get_enum_type();
                if (auto un = root_ns->get_union(cand.front())) return un->get_struct_type();
                continue;
            }
            auto target_ns = root_ns;
            bool found_path = true;
            for (size_t i = 0; i + 1 < cand.size(); ++i) {
                auto child = target_ns->get_child_namespace(cand[i]);
                if (child) {
                    target_ns = child;
                } else {
                    found_path = false;
                    break;
                }
            }
            if (found_path) {
                if (auto en = target_ns->get_enum(cand.back())) return en->get_enum_type();
                if (auto un = target_ns->get_union(cand.back())) return un->get_struct_type();
            }
        }
    }

    // Strategy 3: fallback — search imported modules.
    if (auto agg = _unit.get_or_create_imported_aggregate(name_without_prefix, _context)) {
        return agg->get_struct_type();
    }
    // Strategy 3b: when an imported module is redundantly used as leading
    // qualifier (e.g. ::k::Expected), retry after stripping that prefix.
    for (const auto& imp : _unit.get_imports()) {
        if (imp.module_name.empty()) continue;
        if (name_without_prefix.size() <= imp.module_name.size()) continue;
        if (!name_without_prefix.start_with(imp.module_name)) continue;
        auto rest = name_without_prefix.without_front(imp.module_name.size());
        if (auto st = resolve_struct_from(*root_ns, rest)) {
            return st->get_struct_type();
        }
        if (auto agg = _unit.get_or_create_imported_aggregate(rest, _context)) {
            return agg->get_struct_type();
        }
    }
    // Strategy 4: fallback — search imported enums.
    if (auto en = _unit.get_or_create_imported_enum(name_without_prefix, _context)) {
        return en->get_enum_type();
    }
    for (const auto& imp : _unit.get_imports()) {
        if (imp.module_name.empty()) continue;
        if (name_without_prefix.size() <= imp.module_name.size()) continue;
        if (!name_without_prefix.start_with(imp.module_name)) continue;
        auto rest = name_without_prefix.without_front(imp.module_name.size());
        if (auto en = _unit.get_or_create_imported_enum(rest, _context)) {
            return en->get_enum_type();
        }
    }

    return {};
}

bool type_reference_resolver::validate_function_template_constraints(
    const function& declaration, const std::vector<template_argument>& args,
    size_t& error_index, std::string& error_kind, bool* proven_bound_violation,
    bool legacy_generic_rules, std::shared_ptr<type>* proven_bound)
{
    if (proven_bound_violation) *proven_bound_violation = false;
    if (proven_bound) proven_bound->reset();
    const auto* info = declaration.get_tpl_info();
    if (!info) return false;

    // Works on a copy: shared template state keeps its written bounds.
    auto resolve_written_bounds = [&](std::vector<template_param_descriptor>& params) {
        for (size_t i = 0; i < params.size(); ++i) {
            auto& param = params[i];
            if (!param.constraint_type || type::is_resolved(param.constraint_type)) continue;
            k::name written;
            if (!is_independent_written_bound(params, i, &written)) continue;
            auto resolved = resolve_type_by_name(written, declaration);
            if (resolved && type::is_resolved(resolved)) param.constraint_type = resolved;
        }
    };
    // An undecided plain-name bound fails closed; dependent bounds are replayed
    // when the instantiation is resolved with concrete arguments.
    auto evaluate = [&](std::vector<template_param_descriptor> params) {
        resolve_written_bounds(params);
        tpl_info checked;
        checked.is_generic = legacy_generic_rules && info->is_generic;
        checked.params = std::move(params);
        auto verdict = evaluate_template_arg_constraints(checked, args);
        if (verdict.is_invalid()) {
            error_index = verdict.error_index;
            error_kind = verdict.error_kind;
            return false;
        }
        k::name written;
        if (verdict.is_unproven_bound()
            && is_independent_written_bound(checked.params, verdict.error_index, &written)) {
            error_index = verdict.error_index;
            error_kind = "unresolved bound '" + written.to_string() + "'";
            return false;
        }
        return true;
    };

    // The lexical declaration-scope proof needs a concrete source declaration
    // and call site: erased substitutions and imported recipes do not retain
    // enough provenance for it.
    bool lexical_proof = !(info->is_generic || info->is_imported_signature_only
        || !info->origin_module_ns_fq.empty() || info->private_definition_scope
        || declaration.get_template_definition_scope()
        || declaration.is_instantiation() || dynamic_cast<const imported_function*>(&declaration)
        || !declaration.get_ast_function_decl()
        || scope_lookup::is_imported_definition_context(declaration)
        || _function_stack.empty() || info->params.size() != args.size()
        || std::any_of(info->params.begin(), info->params.end(),
                       [](const auto& p) { return p.is_pack; }));
    if (lexical_proof) {
        for (const auto& caller : _function_stack) {
            if (!caller || caller->is_instantiation() || caller->is_template()
                || !caller->get_ast_function_decl()) { lexical_proof = false; break; }
            for (auto owner = caller->get_owner(); owner; owner = owner->ancestor<aggregate>())
                if (owner->is_template() || owner->is_instantiation() || owner->is_imported())
                    lexical_proof = false;
        }
    }
    if (lexical_proof) {
        for (auto owner = declaration.get_owner(); owner; owner = owner->ancestor<aggregate>())
            if (owner->is_template() || owner->is_instantiation() || owner->is_imported()
                || !owner->get_ast_aggregate_decl()) lexical_proof = false;
    }

    auto params = bind_same_list_dependent_bounds(*info, args);
    resolve_written_bounds(params);
    for (size_t i = 0; i < params.size() && i < args.size(); ++i) {
        if (params[i].is_pack || !params[i].is_type_param() || !params[i].constraint_type
            || !scope_lookup::is_local_concrete_constraint_argument(args[i])) continue;
        std::shared_ptr<aggregate> bound;
        if (lexical_proof) {
            auto resolution = scope_lookup::inspect_local_constraint_bound(
                _unit, declaration, *info, i, args);
            if (resolution.state == scope_lookup::local_bound_state::missing) {
                error_index = i;
                error_kind = "unresolved bound '" + resolution.name + "'";
                return false;
            }
            if (resolution.state == scope_lookup::local_bound_state::aggregate)
                bound = resolution.bound;
        }
        if (!bound) {
            auto resolved = std::dynamic_pointer_cast<struct_type>(
                type::remove_const(params[i].constraint_type));
            bound = resolved ? resolved->get_struct() : nullptr;
            if (!bound || bound->is_template() || !bound->get_struct_type()
                || bound->get_struct_type()->get_struct() != bound) continue;
        }

        tpl_info one;
        one.binder_scope = info->binder_scope;
        one.params.push_back(info->params[i]);
        one.params[0].constraint_type = bound->get_struct_type();
        one.params[0].constraint_source_type =
            generic_source_type::capture(bound->get_struct_type(), {});
        auto evidence = analyze_template_arg_constraints(
            one, {args[i]}, {generic_source_type::capture(args[i].type_arg, {})});
        if (evidence.checks.size() == 1
            && ((evidence.state == constraint_analysis_state::invalid
                 && evidence.checks[0].reason == constraint_analysis_reason::constraint)
                || (evidence.state == constraint_analysis_state::deferred
                    && evidence.checks[0].reason == constraint_analysis_reason::incomplete_hierarchy
                    && scope_lookup::is_proven_unrelated_with_implicit_object(_unit, args[i], bound)))) {
            error_index = i;
            error_kind = "constraint";
            if (proven_bound_violation) *proven_bound_violation = true;
            if (proven_bound) *proven_bound = bound->get_struct_type();
            return false;
        }
        if (evidence.state == constraint_analysis_state::verified)
            params[i].constraint_type.reset();
    }
    return evaluate(std::move(params));
}

/**
 * Resolve a type by name from the context of context_elem.
 * Handles simple names, qualified names, and root-prefixed names.
 * Falls back to context->from_string for primitive types.
 */
std::shared_ptr<type>
/**
 * Resolve a type by name from a context element, walking up the scope chain.
 *
 * Steps:
 *   1. Root-prefixed: delegate to resolve_type_from_root.
 *   2. Try primitive types via context->from_string.
 *   3. Walk the scope chain: aggregates, enums, using directives.
 *   4. Fallback: imported aggregates and enums.
 */
type_reference_resolver::resolve_type_by_name(const k::name& type_name, const element& context_elem) {
    debug("[type_reference_resolver::resolve_type_by_name] '{}'", {type_name.to_string()});
    // Step 1: Root-prefixed: delegate to resolve_type_from_root
    if (type_name.empty()) return {};

    // Step 2: Try primitive types via context->from_string
    // Try primitive types first via context (for simple names only)
    if (type_name.size() == 1) {
        auto prim = _context->from_string(type_name.front());
        if (prim && type::is_primitive(prim)) {
            return prim;
        }
    }


    // Step 2b: aliases and typedefs. An alias is looked up before aggregates and
    // enums so that it can also shadow an outer type name, exactly like a using
    // declaration would.
    if (auto al = scope_lookup::lookup_alias(context_elem.shared_as<const element>(), type_name)) {
        bool cycle = false;
        auto aliased = scope_lookup::materialize_alias_type(
            al, _context,
            [this](const k::name& n, const element& e) { return resolve_type_by_name(n, e); },
            cycle,
            [this](const std::shared_ptr<type>& t, const element& e) { return resolve_type_chain(t, &e); });
        if (cycle) {
            throw_error(static_cast<unsigned int>(k::diag::alias_diag::ERR_ALIAS_CYCLE), al->get_decl_lexeme(),
                "Alias '{}' is defined in terms of itself", {al->get_fq_name()});
        }
        if (aliased) return aliased;
    }

    if (type_name.has_root_prefix()) {
        return resolve_type_from_root(type_name.without_root_prefix());
    }

    // Step 3: Walk the scope chain: aggregates, enums, unions, using directives
    // Walk up the scope chain looking for the type
    for (auto current = context_elem.shared_as<const element>(); current; current = current->parent<element>()) {
        // Inside a template instantiation, the bare template name designates the instance itself.
        if (type_name.size() == 1) {
            if (auto instance = std::dynamic_pointer_cast<const aggregate>(current);
                instance && instance->has_tpl_args() && !instance->get_tpl_base_name().empty()
                && instance->get_tpl_base_name() == type_name.front()) {
                return instance->get_struct_type();
            }
        }
        if (auto st = resolve_struct_from(*current, type_name)) {
            return st->get_struct_type();
        }
        if (auto st = scope_lookup::lookup_imported_lexical_aggregate(
                _unit, _context, *current, type_name)) {
            if (auto resolved = st->get_struct_type()) return resolved;
        }
        // Imported hosts are parented to the consumer root, not their lexical
        // namespace. Recover that namespace before searching consumer scopes.
        if (auto host = std::dynamic_pointer_cast<const imported_aggregate>(current)) {
            auto scope_name = k::name::from(host->get_fq_name()).without_back();
            if (!scope_name.empty()) scope_name = scope_name.without_front();
            while (!scope_name.empty()) {
                auto qualified = scope_name;
                for (const auto& part : type_name.parts()) qualified = qualified.with_back(part);
                if (auto resolved = resolve_type_from_root(qualified)) return resolved;
                scope_name = scope_name.without_back();
            }
            if (auto resolved = resolve_type_from_root(type_name)) return resolved;
        }
        // Look for union types (single-part name)
        if (type_name.size() == 1) {
            if (auto uh_ptr = std::dynamic_pointer_cast<const union_holder>(current)) {
                if (auto un = uh_ptr->get_union(type_name.front())) {
                    return un->get_struct_type();
                }
            }
        } else {
            // Multi-part union name: navigate through namespaces
            if (auto nspc = std::dynamic_pointer_cast<const ns>(current)) {
                auto target_ns = nspc;
                bool found_path = true;
                for (size_t i = 0; i + 1 < type_name.size(); ++i) {
                    auto child = target_ns->get_child_namespace(type_name[i]);
                    if (child) {
                        target_ns = child;
                    } else {
                        found_path = false;
                        break;
                    }
                }
                if (found_path) {
                    if (auto un = target_ns->get_union(type_name.back())) {
                        return un->get_struct_type();
                    }
                }
            }
            // Multi-part union name: navigate through aggregates
            if (auto ah_ptr = std::dynamic_pointer_cast<const aggregate_holder>(current)) {
                if (auto first_agg = ah_ptr->get_aggregate(type_name.front())) {
                    std::shared_ptr<const aggregate> nav_agg = first_agg;
                    bool found_path = true;
                    for (size_t i = 1; i + 1 < type_name.size(); ++i) {
                        auto nested = nav_agg->get_aggregate(type_name[i]);
                        if (nested) {
                            nav_agg = nested;
                        } else {
                            found_path = false;
                            break;
                        }
                    }
                    if (found_path) {
                        if (auto un = nav_agg->get_union(type_name.back())) {
                            return un->get_struct_type();
                        }
                    }
                }
            }
        }
        // Check if this scope is a concrete template instantiation whose
        // template parameter names match the sought type_name.  This allows
        // nested structs inside a template to reference the outer template's
        // type parameters (e.g. UniSlot<T> inside LinkedList<int>::Node).
        if (type_name.size() == 1) {
            if (auto agg = std::dynamic_pointer_cast<const aggregate>(current)) {
                if (agg->has_tpl_args()) {
                    const auto& args = agg->get_tpl_args();
                    // Try AST template params first (available for locally-parsed templates)
                    if (auto ast_agg = agg->get_ast_aggregate_decl()) {
                        const auto& params = ast_agg->template_params;
                        const size_t count = std::min(params.size(), args.size());
                        for (size_t i = 0; i < count; ++i) {
                            if (!params[i]) continue;
                            if (std::string(params[i]->name.content) == type_name.front()) {
                                if (args[i].is_type()) return args[i].type_arg;
                                break;
                            }
                        }
                    }
                    // Fallback: find the original template by base name and use tpl_info
                    if (!agg->get_tpl_base_name().empty()) {
                        auto parent_elem = agg->parent<element>();
                        if (parent_elem) {
                            if (auto tpl_agg = resolve_struct_from(*parent_elem, k::name{agg->get_tpl_base_name()})) {
                                if (auto* ti = tpl_agg->get_tpl_info()) {
                                    const size_t count = std::min(ti->params.size(), args.size());
                                    for (size_t i = 0; i < count; ++i) {
                                        if (ti->params[i].name == type_name.front()) {
                                            if (args[i].is_type()) return args[i].type_arg;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        // Also look for enum types (simple names only for now)
        if (type_name.size() == 1) {
            if (auto eh = std::dynamic_pointer_cast<const enum_holder>(current)) {
                if (auto en = eh->get_enum(type_name.front())) {
                    return en->get_enum_type();
                }
            }
        } else {
            // Multi-part enum name: navigate through namespaces
            if (auto nspc = std::dynamic_pointer_cast<const ns>(current)) {
                auto target_ns = nspc;
                bool found_path = true;
                for (size_t i = 0; i + 1 < type_name.size(); ++i) {
                    auto child = target_ns->get_child_namespace(type_name[i]);
                    if (child) {
                        target_ns = child;
                    } else {
                        found_path = false;
                        break;
                    }
                }
                if (found_path) {
                    if (auto en = target_ns->get_enum(type_name.back())) {
                        return en->get_enum_type();
                    }
                }
            }
            // Multi-part enum name: navigate through aggregates (nested enum)
            if (auto ah_ptr = std::dynamic_pointer_cast<const aggregate_holder>(current)) {
                if (auto first_agg = ah_ptr->get_aggregate(type_name.front())) {
                    std::shared_ptr<const aggregate> nav_agg = first_agg;
                    bool found_path = true;
                    for (size_t i = 1; i + 1 < type_name.size(); ++i) {
                        auto nested = nav_agg->get_aggregate(type_name[i]);
                        if (nested) {
                            nav_agg = nested;
                        } else {
                            found_path = false;
                            break;
                        }
                    }
                    if (found_path) {
                        if (auto en = nav_agg->get_enum(type_name.back())) {
                            return en->get_enum_type();
                        }
                    }
                }
            }
        }

        // Check using directives at this scope level for type resolution
        if (auto uh = std::dynamic_pointer_cast<const using_holder>(current)) {
            for (const auto& dir : uh->get_using_directives()) {
                if (dir.is_namespace() && !dir.has_alias()) {
                    // 'using namespace X::Y;' (anonymous) — search type_name within the target
                    auto target_elem = resolve_using_target(dir.target_name, _unit);
                    if (!target_elem) {
                        if (auto imp_agg = _unit.get_or_create_imported_aggregate(dir.target_name, _context)) {
                            target_elem = std::dynamic_pointer_cast<const element>(imp_agg);
                        }
                    }
                    if (target_elem) {
                        if (auto st = resolve_struct_from(*target_elem, type_name)) return st->get_struct_type();
                        if (type_name.size() == 1) {
                            if (auto eh = std::dynamic_pointer_cast<const enum_holder>(target_elem)) {
                                if (auto en = eh->get_enum(type_name.front())) {
                                    return en->get_enum_type();
                                }
                            }
                        }
                    }

                } else if (dir.is_namespace() && dir.has_alias()) {
                    // 'using M = namespace X::Y;' — M acts as a prefix: M::Type
                    if (type_name.front() == *dir.alias_name && type_name.size() > 1) {
                        auto rest = type_name.without_front();
                        auto target_elem = resolve_using_target(dir.target_name, _unit);
                        if (!target_elem) {
                            if (auto imp_agg = _unit.get_or_create_imported_aggregate(dir.target_name, _context)) {
                                target_elem = std::dynamic_pointer_cast<const element>(imp_agg);
                            }
                        }
                        if (target_elem) {
                            if (auto st = resolve_struct_from(*target_elem, rest)) return st->get_struct_type();
                            if (rest.size() == 1) {
                                if (auto eh = std::dynamic_pointer_cast<const enum_holder>(target_elem)) {
                                    if (auto en = eh->get_enum(rest.front())) {
                                        return en->get_enum_type();
                                    }
                                }
                            }
                        }
                        // Fallback: construct fully-qualified name and search imported modules
                        {
                            auto fq = dir.target_name;
                            for (size_t i = 0; i < rest.size(); ++i) fq = fq.with_back(rest[i]);
                            if (auto imp_agg = _unit.get_or_create_imported_aggregate(fq, _context)) {
                                return imp_agg->get_struct_type();
                            }
                            if (auto imp_en = _unit.get_or_create_imported_enum(fq, _context)) {
                                return imp_en->get_enum_type();
                            }
                        }
                    }

                } else {
                    // Specific using, with or without alias
                    const std::string& real_name = dir.target_name.back();
                    const std::string& lookup_name = dir.has_alias() ? *dir.alias_name : real_name;
                    if (type_name.front() == lookup_name) {
                        auto parent_name = dir.target_name.without_back();
                        std::shared_ptr<const element> parent_elem;
                        if (parent_name.empty()) {
                            parent_elem = _unit.get_root_namespace();
                        } else {
                            parent_elem = resolve_using_target(parent_name, _unit);
                            if (!parent_elem) {
                                if (auto imp_agg = _unit.get_or_create_imported_aggregate(parent_name, _context)) {
                                    parent_elem = std::dynamic_pointer_cast<const element>(imp_agg);
                                }
                            }
                        }
                        if (parent_elem) {
                            if (type_name.size() == 1) {
                                if (auto st = resolve_struct_from(*parent_elem, k::name{real_name})) return st->get_struct_type();
                                if (auto eh = std::dynamic_pointer_cast<const enum_holder>(parent_elem)) {
                                    if (auto en = eh->get_enum(real_name)) return en->get_enum_type();
                                }
                            } else {
                                if (auto ah = std::dynamic_pointer_cast<const aggregate_holder>(parent_elem)) {
                                    if (auto agg = ah->get_aggregate(real_name)) {
                                        if (auto st = resolve_struct_from(*agg, type_name.without_front())) return st->get_struct_type();
                                    }
                                }
                                if (auto nspc = std::dynamic_pointer_cast<const ns>(parent_elem)) {
                                    if (auto child = nspc->get_child_namespace(real_name)) {
                                        if (auto st = resolve_struct_from(*child, type_name.without_front())) return st->get_struct_type();
                                    }
                                }
                            }
                        }
                        // Fallback: try imported modules directly using the full target name
                        if (type_name.size() == 1) {
                            if (auto imp_agg = _unit.get_or_create_imported_aggregate(dir.target_name, _context)) {
                                return imp_agg->get_struct_type();
                            }
                            if (auto imp_en = _unit.get_or_create_imported_enum(dir.target_name, _context)) {
                                return imp_en->get_enum_type();
                            }
                        }
                    }
                }
            }
        }
        if (scope_lookup::is_definition_namespace_boundary(*current)) break;
    }

    // Step 4: Fallback: imported aggregates and enums
    // Fallback: search imported modules (scope chain exhausted)
    if (scope_lookup::is_imported_definition_context(context_elem) && type_name.size() == 1) {
        const auto standard_name = k::name{"k"}.with_back(type_name.front());
        if (auto agg = _unit.get_or_create_imported_aggregate(standard_name, _context))
            return agg->get_struct_type();
        if (auto en = _unit.get_or_create_imported_enum(standard_name, _context))
            return en->get_enum_type();
        return {};
    }
    if (auto agg = _unit.get_or_create_imported_aggregate(type_name, _context)) {
        return agg->get_struct_type();
    }
    // Fallback: search imported enums
    if (auto en = _unit.get_or_create_imported_enum(type_name, _context)) {
        return en->get_enum_type();
    }

    return {};
}

void type_reference_resolver::resolve()
{
    trace("[type_reference_resolver::resolve] begin");
    // Imported callable bodies are not traversed by the namespace passes.
    // Resolve their defaults before overload selection clones them into calls.
    symbol_resolver symbols(*this, _context, _unit);
    const auto resolve_defaults = [&](function& fn) {
        for (auto param : fn.parameters()) {
            if (!param->has_default_expr()) continue;
            param->get_default_expr()->accept(symbols);
            param->accept(*this);
        }
    };
    for (const auto& [mangled, fn] : _unit.get_imported_functions()) resolve_defaults(*fn);
    for (const auto& [fq, agg] : _unit.get_imported_aggregates()) {
        for (const auto& ctor : agg->constructors()) resolve_defaults(*ctor);
        for (const auto& child : agg->get_children()) {
            if (auto fn = std::dynamic_pointer_cast<function>(child)) resolve_defaults(*fn);
        }
    }
    visit_unit(_unit);
    trace("[type_reference_resolver::resolve] done");
}

//
// Overload collision helpers
//

namespace {
    // Build a human-readable parameter list string for a function overload.
    static std::string param_list_str(const std::vector<std::shared_ptr<model::parameter>>& params) {
        std::string s = "(";
        bool first = true;
        for (auto& p : params) {
            if (!first) s += ", ";
            s += p->get_type() ? p->get_type()->to_string() : "?";
            if (p->has_default_expr()) s += " = <default>";
            first = false;
        }
        s += ")";
        return s;
    }

    // Compute [min_arity, max_arity] for a function (accounting for default parameters).
    static std::pair<size_t,size_t> arity_range(const model::function& fn) {
        size_t min_a = 0, max_a = fn.get_parameter_size();
        for (auto& p : fn.parameters()) if (!p->has_default_expr()) ++min_a;
        return {min_a, max_a};
    }

    static bool default_overloads_collide(const model::function& a, const model::function& b) {
        auto [min_a, max_a] = arity_range(a);
        auto [min_b, max_b] = arity_range(b);
        const size_t supplied = std::max(min_a, min_b);
        if ((min_a == max_a && min_b == max_b) || supplied > std::min(max_a, max_b)) return false;

        // A difference in the smallest shared prefix also distinguishes every
        // longer prefix. The empty prefix deliberately collides at arity zero.
        for (size_t i = 0; i < supplied; ++i) {
            auto left = a.parameters()[i]->get_type();
            auto right = b.parameters()[i]->get_type();
            // These checks run after parameter resolution/callable normalization.
            // Dependent template signatures must not be compared by unresolved names.
            if (!left || !right || type::contains_unresolved(left) || type::contains_unresolved(right)
                || !type::are_equal(left, right)) return false;
        }
        return true;
    }
} // anonymous namespace

/**
 * Check all function overloads in a function_holder for identical supplied-prefix collisions
 * caused by default-parameter values.
 *
 * For each pair of same-named overloads, if at least one has default params and their
 * parameter types are identical at a shared arity, throw an ambiguity error.
 */
void type_reference_resolver::check_overload_collisions(function_holder& fh)
{
    // Collect all unique function names.
    std::set<std::string> names;
    for (auto& fn : fh.functions()) {
        names.insert(fn->get_short_name());
    }

    for (const auto& fname : names) {
        auto overloads = fh.get_functions(fname);
        if (overloads.size() < 2) continue;

        // Check each pair's supplied parameter prefix when defaults permit a shared arity.
        for (size_t i = 0; i < overloads.size(); ++i) {
            for (size_t j = i + 1; j < overloads.size(); ++j) {
                if (default_overloads_collide(*overloads[i], *overloads[j])) {
                    lex::opt_any_lexeme fn_lexeme;
                    if (auto ast_fd = overloads[i]->get_ast_function_decl()) fn_lexeme = lex::any_lexeme{ast_fd->name};
                    throw_error(static_cast<unsigned int>(k::diag::operator_diag::ERR_ARITH_TYPE_MISMATCH), fn_lexeme,
                        "Ambiguous overload: '{}{}' and overload '{}{}' have identical supplied parameter types at a shared arity "
                        "because of default parameter values; rename one overload or remove the default value(s) to resolve the ambiguity",
                        {fname, param_list_str(overloads[i]->parameters()),
                         fname, param_list_str(overloads[j]->parameters())});
                }
            }
        }
    }
}

void type_reference_resolver::check_constructor_overload_collisions(aggregate& st)
{
    const auto& ctors = st.constructors();
    if (ctors.size() < 2) return;

    for (size_t i = 0; i < ctors.size(); ++i) {
        for (size_t j = i + 1; j < ctors.size(); ++j) {
            if (default_overloads_collide(*ctors[i], *ctors[j])) {
                const std::string& sname = st.get_short_name();
                throw_error(static_cast<unsigned int>(k::diag::operator_diag::ERR_ARITH_NO_COMMON_TYPE), st.get_ast_aggregate_decl() ? lex::opt_any_lexeme{lex::any_lexeme{st.get_ast_aggregate_decl()->name}} : lex::opt_any_lexeme{},
                    "Ambiguous constructor overload in '{}': constructor '{}{}' and constructor '{}{}' have identical supplied parameter types at a shared arity "
                    "because of default parameter values; remove one constructor or remove the default value(s) to resolve the ambiguity",
                    {sname,
                     sname, param_list_str(ctors[i]->parameters()),
                     sname, param_list_str(ctors[j]->parameters())});
            }
        }
    }
}


std::shared_ptr<type>
/**
 * Resolve an unresolved_callable_type to a concrete callable_type.
 *
 * Steps:
 *   1. Resolve each parameter type via resolve_type_by_name / from_string.
 *   2. If member function reference: resolve the owner aggregate.
 *   3. Build using callable_type_builder.
 *   4. Cache the resolved type into the unresolved placeholder.
 */
type_reference_resolver::resolve_callable_type(
    const std::shared_ptr<unresolved_callable_type>& ufrt,
    const element& context_elem)
{
    if (!ufrt) return {};

    // Step 1: Resolve each parameter type via resolve_type_by_name / from_string
    const auto resolve_component = [&](const std::shared_ptr<type>& pt,
                                       const char* what) -> std::shared_ptr<type> {
        std::shared_ptr<type> resolved;
        if (type::is_resolved(pt)) {
            resolved = pt;
        } else if (auto u = std::dynamic_pointer_cast<unresolved_type>(pt)) {
            resolved = resolve_type_chain(pt, &context_elem);
            if ((!resolved || !type::is_resolved(resolved)) && !u->has_template_args()) {
                resolved = resolve_type_by_name(u->type_id(), context_elem);
            }
            if ((!resolved || !type::is_resolved(resolved)) && !u->has_template_args()
                && !u->get_definition_namespace()) {
                resolved = _context->from_string(u->type_id());
            }
        } else if (auto nested = std::dynamic_pointer_cast<unresolved_callable_type>(pt)) {
            resolved = resolve_callable_type(nested, context_elem);
        } else {
            resolved = resolve_type_chain(pt, &context_elem);
            if (!resolved || !type::is_resolved(resolved)) {
                resolved = _context->resolve_type(pt);
            }
        }
        if (!resolved || !type::is_resolved(resolved)) {
            throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_SIGNATURE_STRUCT_NOT_FOUND), std::nullopt,
                "Cannot resolve {} '{}' in callable type '{}' from declaration scope '{}'",
                {what, pt ? pt->to_string() : "<none>", ufrt->to_string(),
                 scope_lookup::enclosing_namespace(context_elem)
                     ? scope_lookup::enclosing_namespace(context_elem)->get_fq_name() : "<none>"});
        }
        return _context->collapse_callable_addresser(resolved);
    };

    std::vector<std::shared_ptr<type>> resolved_params;
    for (const auto& pt : ufrt->parameter_types()) {
        resolved_params.push_back(resolve_component(pt, "parameter type"));
    }

    // Declared return type: absent means void.
    std::shared_ptr<type> resolved_return;
    if (ufrt->get_return_type()) {
        resolved_return = resolve_component(ufrt->get_return_type(), "return type");
    }

    std::vector<std::shared_ptr<type>> resolved_throws;
    for (const auto& th : ufrt->get_throws()) {
        resolved_throws.push_back(resolve_component(th, "exception type"));
    }

    callable_type_builder builder(_context);
    builder.addresser(ufrt->get_addresser());
    if (resolved_return) builder.return_type(resolved_return);
    builder.throws(resolved_throws);
    for (const auto& rp : resolved_params) {
        builder.append_parameter_type(rp);
    }

    // Step 2: If member function reference: resolve the owner aggregate
    // Member function reference: resolve the owner structure
    if (!ufrt->owner_name().empty()) {
        auto owner_type = std::dynamic_pointer_cast<struct_type>(
            resolve_type_by_name(ufrt->owner_name(), context_elem));
        auto owner_agg = owner_type ? owner_type->get_struct() : nullptr;
        if (!owner_agg) {
            throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_SIGNATURE_STRUCT_WRONG_KIND), std::nullopt,
                "Cannot find owner struct '{}' for member function reference type",
                {ufrt->owner_name().to_string()});
        }
        // Local and imported aggregates have different model subclasses.
        if (!owner_agg->is_struct() && !owner_agg->is_class() && !owner_agg->is_interface()) {
            throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_SIGNATURE_ENUM_BAD_UNDERLYING), std::nullopt,
                "'{}' is not a structure or class; member function pointers require a struct/class owner",
                {ufrt->owner_name().to_string()});
        }
        builder.member_of(owner_agg);
    }

    // Step 3: Build using callable_type_builder
    auto resolved_type = builder.build();
    // Step 4: Cache the resolved type into the unresolved placeholder
    // Cache the resolved type into the unresolved placeholder
    const_cast<unresolved_callable_type*>(ufrt.get())->resolve(resolved_type);
    return resolved_type;
}

const tpl_info::generic_usage_descriptor*
type_reference_resolver::find_generic_usage_for_site(const variable_definition* site) const
{
    if (!site) return nullptr;
    auto it = _generic_usage_by_site.find(site);
    if (it == _generic_usage_by_site.end()) return nullptr;
    return &it->second;
}

bool type_reference_resolver::check_imported_generic_constructor_contract(
    const function& called_func, const lex::opt_any_lexeme& lexeme, const element* use_site)
{
    auto selected = dynamic_cast<const imported_constructor*>(&called_func);
    auto owner = selected ? selected->get_owner() : nullptr;
    if (!owner) return false;

    const generic_constructor_usage* usage = nullptr;
    if (use_site) {
        auto it = _generic_constructor_usages.find(use_site);
        if (it != _generic_constructor_usages.end() && it->second.definition
            && template_instantiator::find_imported_generic_synthesis(
                *it->second.definition, _unit, _context) == owner) {
            usage = &it->second;
        }
    }
    if (!usage && use_site) {
        auto variable = dynamic_cast<const variable_definition*>(use_site);
        auto declared = variable
            ? std::dynamic_pointer_cast<unresolved_type>(variable->get_declared_template_type())
            : nullptr;
        auto definition_scope = declared ? declared->get_definition_namespace() : nullptr;
        if (declared && (!definition_scope
            || scope_lookup::enclosing_namespace(*use_site) == definition_scope)) {
            auto original = find_template_aggregate(declared->type_id(), *use_site);
            if (original && original->is_generic() && original->get_tpl_info()
                && original->get_tpl_info()->is_imported_signature_only
                && template_instantiator::find_imported_generic_synthesis(
                    *original, _unit, _context) == owner) {
                try_instantiate_template_type(declared, *use_site);
                auto it = _generic_constructor_usages.find(use_site);
                if (it != _generic_constructor_usages.end() && it->second.definition == original) {
                    usage = &it->second;
                }
            }
        }
    }

    auto definition = usage ? usage->definition
        : find_template_aggregate(k::name::from(owner->get_fq_name()), called_func);
    auto* ti = definition ? definition->get_tpl_info() : nullptr;
    if (!ti || !ti->is_generic || !ti->is_imported_signature_only) {
        auto fq = owner->get_fq_name();
        if (fq.size() >= 2 && fq[0] == ':' && fq[1] == ':') fq = fq.substr(2);
        const auto* metadata = find_imported_kdi_template_def(_unit, fq);
        if (metadata && metadata->is_generic && metadata->aggregate_signature) {
            throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_THROWS_TYPE_NOT_FOUND),
                lexeme, "Cannot check imported generic constructor contract for '{}': "
                        "its original signature is unavailable", {owner->get_fq_name()});
        }
        return false;
    }

    const auto fail = [&](const std::string& reason) {
        const auto name = definition->get_fq_name().empty()
            ? owner->get_fq_name() : definition->get_fq_name();
        throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_THROWS_TYPE_NOT_FOUND),
            lexeme, "Cannot check imported generic constructor contract for '{}': {}",
            {name, reason});
    };
    if (template_instantiator::find_imported_generic_synthesis(*definition, _unit, _context) != owner) {
        fail("the selected constructor does not belong to its erased synthesis");
        return true;
    }

    type_substitution_map erased;
    auto byte = _context->from_type(primitive_type::BYTE);
    if (!byte) {
        fail("the erased parameter type is unavailable");
        return true;
    }
    for (const auto& param : ti->params) {
        if (param.is_type_param()) erased[param.name] = byte->get_erased_param();
    }

    std::shared_ptr<constructor> signature;
    bool uncertain = false;
    for (const auto& candidate : definition->constructors()) {
        if (!candidate || candidate->parameters().size() != selected->parameters().size()) continue;
        bool matches = true;
        bool candidate_uncertain = false;
        for (size_t i = 0; i < candidate->parameters().size(); ++i) {
            const auto& original = candidate->parameters()[i];
            const auto& concrete = selected->parameters()[i];
            if (!original || !concrete || original->is_varargs() != concrete->is_varargs()) {
                matches = false;
                break;
            }
            auto expected = substitute_type(original->get_type(), erased);
            auto actual = type::canonical(concrete->get_type());
            if (!actual || type::contains_unresolved(actual)) {
                candidate_uncertain = true;
                continue;
            }
            if (expected
                && ((type::is_reference(expected) && !type::is_reference(actual))
                    || (type::is_pointer(expected) && !type::is_pointer(actual))
                    || (type::is_link(expected) && !type::is_link(actual))
                    || (type::is_view(expected) && !type::is_view(actual))
                    || (type::is_owner(expected) && !type::is_owner(actual))
                    || (type::is_drain(expected) && !type::is_drain(actual))
                    || (type::is_array(expected) && !type::is_array(actual))
                    || (type::is_primitive(expected) && !type::is_primitive(actual)))) {
                matches = false;
                break;
            }
            expected = resolve_type_chain(expected, definition.get());
            if (!expected || type::contains_unresolved(expected)) {
                candidate_uncertain = true;
                continue;
            }
            if (!type::are_equal(type::canonical(expected), actual)) {
                matches = false;
                break;
            }
        }
        if (!matches) continue;
        if (candidate_uncertain) {
            uncertain = true;
            continue;
        }
        if (signature) {
            fail("more than one original signature has the selected erased parameter types");
            return true;
        }
        signature = candidate;
    }
    // No declared constructor matches: use the selected generated constructor's own contract.
    if (!uncertain && !signature) return false;
    if (uncertain || !signature) {
        fail("the selected erased overload cannot be associated with one original signature");
        return true;
    }
    if (signature->is_throws_spec_unknown()
        || (!signature->get_throws_spec_raw().empty()
            && signature->get_throws_spec_raw().size() != signature->get_throws_spec().size())) {
        fail("its exception contract is unavailable in the KDI");
        return true;
    }

    std::vector<std::shared_ptr<type>> exceptions;
    for (const auto& declared : signature->get_throws_spec()) {
        if (!usage && type::contains_template_placeholder(declared)) {
            fail("the concrete template arguments were not retained at this use");
            return true;
        }
        auto specialized = usage ? substitute_type(declared, usage->bindings.type_bindings) : declared;
        auto resolved = resolve_type_chain(specialized, definition.get());
        auto exception = resolved && !type::contains_unresolved(resolved)
            ? get_exception_aggregate(type::canonical(resolved)) : nullptr;
        auto root = _unit.get_root_namespace();
        auto k_ns = root ? root->get_child_namespace("k") : nullptr;
        auto throwable = k_ns ? k_ns->get_aggregate("Throwable") : nullptr;
        if (!throwable) {
            throwable = _unit.get_or_create_imported_aggregate(k::name(false, {"k", "Throwable"}), _context);
        }
        if (!exception || !throwable
            || (exception != throwable && !exception->is_derived_from(throwable))) {
            fail("an exception type could not be resolved with the concrete template arguments");
            return true;
        }
        exceptions.push_back(std::move(resolved));
    }
    check_call_exception_types(called_func, exceptions, lexeme);
    return true;
}

const tpl_info::generic_usage_descriptor*
type_reference_resolver::find_generic_usage_for_receiver(const std::shared_ptr<expression>& receiver) const
{
    if (!receiver) return nullptr;

    if (auto sym = std::dynamic_pointer_cast<symbol_expression>(receiver)) {
        if (sym->is_variable_def() && sym->get_variable_def()) {
            return find_generic_usage_for_site(sym->get_variable_def().get());
        }
    }

    if (auto mem_obj = std::dynamic_pointer_cast<member_of_object_expression>(receiver)) {
        auto& member_sym = mem_obj->symbol();
        if (member_sym.is_variable_def() && member_sym.get_variable_def()) {
            if (auto usage = find_generic_usage_for_site(member_sym.get_variable_def().get())) {
                return usage;
            }
        }
        return find_generic_usage_for_receiver(std::const_pointer_cast<expression>(mem_obj->sub_expr()));
    }

    if (auto mem_ptr = std::dynamic_pointer_cast<member_of_pointer_expression>(receiver)) {
        auto& member_sym = mem_ptr->symbol();
        if (member_sym.is_variable_def() && member_sym.get_variable_def()) {
            if (auto usage = find_generic_usage_for_site(member_sym.get_variable_def().get())) {
                return usage;
            }
        }
        return find_generic_usage_for_receiver(std::const_pointer_cast<expression>(mem_ptr->sub_expr()));
    }

    if (auto unary = std::dynamic_pointer_cast<unary_expression>(receiver)) {
        return find_generic_usage_for_receiver(std::const_pointer_cast<expression>(unary->sub_expr()));
    }

    return nullptr;
}

const tpl_info::generic_usage_descriptor*
type_reference_resolver::find_generic_qualifier_usage(const element* site) const
{
    auto it = _generic_qualifier_usages.find(site);
    return it == _generic_qualifier_usages.end() ? nullptr : &it->second;
}

std::vector<std::shared_ptr<type>>
type_reference_resolver::declared_generic_param_types(const function& called_func)
{
    // Declared (unspecialised) parameter types: from the source for a local generic,
    // from the KDI signature for an imported one.
    std::vector<std::shared_ptr<type>> declared(called_func.parameters().size());
    bool any = false;
    for (size_t i = 0; i < declared.size(); ++i) {
        const auto& param = called_func.parameters()[i];
        if (auto spec = param ? param->get_ast_parameter_spec() : nullptr; spec && spec->type) {
            declared[i] = _context->from_type_specifier(*spec->type);
            any = any || declared[i];
        }
    }
    if (!any) {
        if (auto owner_agg = called_func.parent<aggregate>()) {
            auto agg_fq = owner_agg->get_fq_name();
            if (agg_fq.size() >= 2 && agg_fq[0] == ':' && agg_fq[1] == ':') agg_fq = agg_fq.substr(2);
            const kdi::kdi_template_def* tdef = agg_fq.empty() ? nullptr : find_imported_kdi_template_def(_unit, agg_fq);
            if (!tdef) {
                tdef = find_unique_imported_kdi_method_template_def(
                    _unit, called_func.get_short_name(), called_func.parameters().size());
            }
            if (tdef && tdef->aggregate_signature) {
                for (const auto& method_sig : tdef->aggregate_signature->methods) {
                    if (method_sig.name != called_func.get_short_name()
                        || method_sig.params.size() != declared.size()) continue;
                    for (size_t i = 0; i < declared.size(); ++i) {
                        declared[i] = build_model_type_from_kdi_signature(
                            method_sig.params[i].type, *tdef, _unit, _context);
                        set_type_definition_namespace(
                            declared[i], std::const_pointer_cast<ns>(called_func.ancestor<ns>()));
                    }
                    break;
                }
            }
        }
    }
    return declared;
}

void type_reference_resolver::check_generic_pointee_access(
    const function& called_func,
    const tpl_info::generic_usage_descriptor& usage,
    const lex::opt_any_lexeme& lexeme)
{
    for (const auto& name : called_func.get_generic_pointee_value_params()) {
        auto bound = usage.type_bindings.find(name);
        if (bound == usage.type_bindings.end() || !bound->second) continue;
        auto inner = type::canonical(bound->second);
        while (inner && type::is_const(inner)) inner = type::canonical(inner->get_subtype());
        if (!inner || type::is_erased_param(inner) || type::is_pointer(inner) || type::is_link(inner)
            || type::is_view(inner) || type::is_reference(inner)) continue;
        throw_error(static_cast<unsigned int>(k::diag::generic_diag::ERR_GENERIC_POINTEE_ACCESS_ON_NON_POINTER),
            lexeme,
            "Cannot write through generic type parameter '{}' bound to '{}': the erased body of '{}' "
            "assigns a pointer-sized value through an addresser of it, which needs a pointer-like "
            "type argument",
            {name, bound->second->to_string(), called_func.get_short_name()});
    }
}

void type_reference_resolver::check_generic_call_arguments(
    const function& called_func,
    const std::shared_ptr<expression>& receiver_expr,
    const std::vector<std::shared_ptr<expression>>& args,
    const lex::opt_any_lexeme& lexeme,
    const tpl_info::generic_usage_descriptor* usage_override)
{
    if (!receiver_expr && !usage_override) return;

    const auto* usage = usage_override ? usage_override : find_generic_usage_for_receiver(receiver_expr);
    if (!usage || usage->type_bindings.empty()) return;

    check_generic_pointee_access(called_func, *usage, lexeme);
    if (called_func.parameters().empty()) return;

    type_substitution_map subst;
    for (const auto& kv : usage->type_bindings) {
        if (kv.second) subst[kv.first] = kv.second;
    }
    if (subst.empty()) return;

    validate_generic_cstring_contract(called_func, *usage);

    const auto declared = declared_generic_param_types(called_func);

    for (size_t i = 0; i < declared.size() && i < args.size(); ++i) {
        if (!declared[i] || !args[i]) continue;
        auto specialized = substitute_type(declared[i], subst);
        if (!specialized) continue;
        auto resolved = resolve_type_chain(specialized, &called_func);
        if (!resolved) resolved = specialized;
        if (type::contains_unresolved(resolved) || !type::is_resolved(resolved)) continue;
        if (compute_cast_weight(args[i], resolved) == CAST_IMPOSSIBLE) {
            throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_INVOKE_NO_MATCHING_OVERLOAD), lexeme,
                "Argument {} of '{}' has type '{}' which cannot be converted to '{}', "
                "the parameter type for these generic arguments",
                {std::to_string(i + 1), called_func.get_short_name(),
                 args[i]->get_type() ? args[i]->get_type()->to_string() : std::string("?"),
                 resolved->to_string()});
        }
    }
}

std::shared_ptr<type>
type_reference_resolver::resolve_generic_call_return_type(
    const function& called_func,
    const std::shared_ptr<expression>& receiver_expr,
    const tpl_info::generic_usage_descriptor* usage_override)
{
    if (!called_func.has_return_type() || (!receiver_expr && !usage_override)) return {};

    const auto* usage = usage_override ? usage_override : find_generic_usage_for_receiver(receiver_expr);
    if (!usage || usage->type_bindings.empty()) return {};

    std::shared_ptr<type> declared_ret;
    if (auto ast_decl = called_func.get_ast_function_decl(); ast_decl && ast_decl->type) {
        declared_ret = _context->from_type_specifier(*ast_decl->type);
    }

    if (!declared_ret) {
        if (auto owner_agg = called_func.parent<aggregate>()) {
            auto agg_fq = owner_agg->get_fq_name();
            if (agg_fq.size() >= 2 && agg_fq[0] == ':' && agg_fq[1] == ':') {
                agg_fq = agg_fq.substr(2);
            }

            const kdi::kdi_template_def* tdef = nullptr;
            if (!agg_fq.empty()) {
                tdef = find_imported_kdi_template_def(_unit, agg_fq);
            }
            if (!tdef) {
                tdef = find_unique_imported_kdi_method_template_def(
                    _unit, called_func.get_short_name(), called_func.parameters().size());
            }

            if (tdef && tdef->aggregate_signature) {
                for (const auto& method_sig : tdef->aggregate_signature->methods) {
                    if (method_sig.name == called_func.get_short_name()
                        && method_sig.params.size() == called_func.parameters().size()) {
                        declared_ret = build_model_type_from_kdi_signature(
                            method_sig.return_type, *tdef, _unit, _context);
                        set_type_definition_namespace(
                            declared_ret, std::const_pointer_cast<ns>(called_func.ancestor<ns>()));
                        if (declared_ret) break;
                    }
                }
            }
        } else {
            auto func_fq = called_func.get_fq_name();
            if (func_fq.size() >= 2 && func_fq[0] == ':' && func_fq[1] == ':') {
                func_fq = func_fq.substr(2);
            }
            if (const auto* tdef = find_imported_kdi_template_def(_unit, func_fq)) {
                if (tdef->function_signature) {
                    declared_ret = build_model_type_from_kdi_signature(
                        tdef->function_signature->return_type, *tdef, _unit, _context);
                    set_type_definition_namespace(
                        declared_ret, std::const_pointer_cast<ns>(called_func.ancestor<ns>()));
                }
            }
        }
    }

    if (!declared_ret) return {};

    type_substitution_map subst;
    for (const auto& kv : usage->type_bindings) {
        if (kv.second) subst[kv.first] = kv.second;
    }
    if (subst.empty()) return {};

    auto specialized = substitute_type(declared_ret, subst);
    if (!specialized) return {};

    auto resolved = resolve_type_chain(specialized, &called_func);
    if (!resolved) resolved = specialized;
    if (!resolved || type::contains_unresolved(resolved) || !type::is_resolved(resolved)) return {};
    return resolved;
}

bool type_reference_resolver::concrete_generic_param_types(
    const function& called_func,
    const tpl_info::generic_usage_descriptor& usage,
    std::vector<std::shared_ptr<type>>& params)
{
    type_substitution_map subst;
    for (const auto& kv : usage.type_bindings) {
        if (kv.second) subst[kv.first] = kv.second;
    }
    if (subst.empty()) return false;

    const auto declared = declared_generic_param_types(called_func);
    std::vector<std::shared_ptr<type>> concrete(declared.size());
    for (size_t i = 0; i < declared.size(); ++i) {
        if (!declared[i]) return false;
        auto specialized = substitute_type(declared[i], subst);
        auto resolved = specialized ? resolve_type_chain(specialized, &called_func) : nullptr;
        if (!resolved) resolved = specialized;
        if (!resolved || type::contains_unresolved(resolved) || !type::is_resolved(resolved)) return false;
        concrete[i] = resolved;
    }
    params = std::move(concrete);
    return true;
}

void type_reference_resolver::validate_generic_cstring_contract(
    const function& called_func,
    const tpl_info::generic_usage_descriptor& usage)
{
    if (!called_func.is_extern() || !called_func.is_member()) return;
    const auto& params = called_func.parameters();
    if (std::none_of(params.begin(), params.end(), [](const auto& p) { return p && p->is_ffi_cstring(); }))
        return;

    std::vector<std::shared_ptr<type>> concrete;
    const bool resolved = concrete_generic_param_types(called_func, usage, concrete);
    for (size_t i = 0; i < params.size(); ++i) {
        if (!params[i] || !params[i]->is_ffi_cstring()) continue;
        if (!resolved) {
            throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_PARAM_TYPE_UNRESOLVED),
                lex::opt_any_lexeme{},
                "@ffi::CString on parameter '{}' of '{}': cannot validate the concrete element type "
                "for these generic arguments",
                {params[i]->get_short_name(), called_func.get_short_name()});
        }
        validate_ffi_cstring_parameter(*this, called_func, *params[i], concrete[i]);
    }
}

bool type_reference_resolver::concrete_generic_signature(
    const function& called_func,
    const tpl_info::generic_usage_descriptor& usage,
    std::vector<std::shared_ptr<type>>& params,
    std::shared_ptr<type>& return_type)
{
    std::vector<std::shared_ptr<type>> concrete;
    if (!concrete_generic_param_types(called_func, usage, concrete)) return false;

    std::shared_ptr<type> ret;
    if (called_func.has_return_type()) {
        ret = resolve_generic_call_return_type(called_func, nullptr, &usage);
        if (!ret) return false;
    }
    params = std::move(concrete);
    return_type = std::move(ret);
    return true;
}

// ── Template instantiation from type reference ──────────────────────────────

std::shared_ptr<type> type_reference_resolver::try_resolve_alias_template(
    const std::shared_ptr<unresolved_type>& unres,
    const element& context_elem)
{
    auto al = scope_lookup::lookup_alias(context_elem.shared_as<const element>(), unres->type_id());
    if (!al) return {};

    return scope_lookup::resolve_alias_template(
        al, unres, context_elem, _context,
        [this](const std::shared_ptr<type>& t, const element& e) { return resolve_type_chain(t, &e); },
        [this, &al](unsigned int code, const std::string& msg, const std::vector<std::string>& args) {
            throw_error(code, al->get_decl_lexeme(), msg, args);
        });
}

std::shared_ptr<aggregate> type_reference_resolver::find_template_aggregate(
    const k::name& base_name,
    const element& context_elem)
{
    // 1. Look up the template aggregate by base name (walking scope chain)
    for (auto current = context_elem.shared_as<const element>(); current; current = current->parent<element>()) {
        if (auto st = resolve_struct_from(*current, base_name)) {
            if (st->is_template()) {
                return st;
            }
            return nullptr;
        }
        if (auto st = scope_lookup::lookup_imported_lexical_aggregate(
                _unit, _context, *current, base_name)) {
            return st->is_template() ? st : nullptr;
        }
        if (!base_name.has_root_prefix()) {
            if (auto host = std::dynamic_pointer_cast<const imported_aggregate>(current)) {
                auto origin_scope = k::name::from(host->get_fq_name()).without_back();
                auto scope_name = origin_scope;
                if (!scope_name.empty()) scope_name = scope_name.without_front();
                auto origin_qualified = origin_scope;
                for (const auto& part : base_name.parts()) {
                    origin_qualified = origin_qualified.with_back(part);
                }
                if (auto imported = _unit.get_or_create_imported_aggregate(
                        origin_qualified.with_root_prefix(), _context);
                    imported && imported->is_template()) {
                    return imported;
                }
                if (const auto* tdef = find_imported_kdi_template_def(
                        _unit, origin_qualified.without_root_prefix().to_string())) {
                    if (auto root = _unit.get_root_namespace()) {
                        if (auto tpl = root->get_aggregate(tdef->name); tpl && tpl->is_template()) {
                            return tpl;
                        }
                    }
                }
                while (!scope_name.empty()) {
                    auto qualified = scope_name;
                    for (const auto& part : base_name.parts()) qualified = qualified.with_back(part);
                    if (auto tpl = find_template_aggregate(qualified.with_root_prefix(), context_elem)) {
                        return tpl;
                    }
                    scope_name = scope_name.without_back();
                }
                if (auto tpl = find_template_aggregate(base_name.with_root_prefix(), context_elem)) {
                    return tpl;
                }
            }
        }
        if (auto holder = std::dynamic_pointer_cast<const using_holder>(current)) {
            for (const auto& directive : holder->get_using_directives()) {
                if (!directive.is_namespace() || directive.has_alias()) continue;
                if (auto scope = resolve_using_target(directive.target_name, _unit)) {
                    if (auto st = resolve_struct_from(*scope, base_name)) {
                        return st->is_template() ? st : nullptr;
                    }
                }
            }
        }
        if (scope_lookup::is_definition_namespace_boundary(*current)) break;
    }

    // 2. Try root namespace
    auto root_ns = !scope_lookup::is_imported_definition_context(context_elem)
        || base_name.has_root_prefix() || base_name.size() > 1
        ? _unit.get_root_namespace() : nullptr;
    if (root_ns) {
        if (auto st = resolve_struct_from(*root_ns, base_name)) {
            if (st->is_template()) return st;
        }
        // For root-prefixed names (e.g. ::k::Optional), apply the same
        // module-name-stripping logic as resolve_type_from_root.
        if (base_name.has_root_prefix()) {
            auto name_no_prefix = base_name.without_root_prefix();
            const auto unit_name = _unit.get_unit_name().without_root_prefix();
            // Strip the complete local module prefix, not an imported origin.
            if (!unit_name.empty() && name_no_prefix.start_with(unit_name)) {
                auto rest = name_no_prefix.without_front(unit_name.size());
                if (!rest.empty()) {
                    if (auto st = resolve_struct_from(*root_ns, rest)) {
                        if (st->is_template()) return st;
                    }
                }
            }
            // Strategy 2: try without module-name stripping
            if (auto st = resolve_struct_from(*root_ns, name_no_prefix)) {
                if (st->is_template()) return st;
            }
        }
    }

    if (base_name.size() == 1) {
        for (const auto& imp : _unit.get_imports()) {
            if (imp.module_name.empty()) continue;
            if (scope_lookup::is_imported_definition_context(context_elem)
                && imp.module_name != k::name{"k"}) continue;

            auto imported_ns = _unit.get_root_namespace();
            for (std::size_t i = 0; imported_ns && i < imp.module_name.size(); ++i) {
                imported_ns = imported_ns->get_child_namespace(imp.module_name[i]);
            }

            if (!imported_ns) continue;
            if (auto st = imported_ns->get_aggregate(base_name.front())) {
                if (st->is_template()) {
                    return st;
                }
            }
        }
    }

    if (base_name.size() > 1) {
        for (const auto& imp : _unit.get_imports()) {
            if (imp.module_name.empty()) continue;
            if (!base_name.start_with(imp.module_name)) continue;
            if (auto imp_st = _unit.get_or_create_imported_aggregate(base_name, _context)) {
                auto st = std::dynamic_pointer_cast<aggregate>(imp_st);
                if (st && st->is_template()) return st;
            }
        }
    }

    return nullptr;
}

std::shared_ptr<type> type_reference_resolver::instantiate_template_aggregate(
    const std::shared_ptr<aggregate>& tpl_agg,
    const std::vector<template_argument>& model_args,
    const element& context_elem)
{
    if (!tpl_agg) return {};
    auto* ti = tpl_agg->get_tpl_info();
    auto parent_ns_ptr = scope_lookup::enclosing_namespace(*tpl_agg);
    if (!parent_ns_ptr) return {};

    std::shared_ptr<aggregate> concrete_agg;
    const bool is_imported_signature_only_generic =
        tpl_agg->is_generic() && tpl_agg->get_tpl_info() && tpl_agg->get_tpl_info()->is_imported_signature_only;

    // An imported generic aggregate is not re-synthesised here: the exporting module
    // already produced (and exported) its single erased synthesis, whose layout and
    // symbols this module links against. Only the concrete arguments are recorded, for
    // source-level type checking of the uses.
    if (is_imported_signature_only_generic && ti) {
        auto synthesis = template_instantiator::find_imported_generic_synthesis(*tpl_agg, _unit, _context);
        if (!synthesis) {
            throw_error(static_cast<unsigned int>(k::diag::generic_diag::ERR_GENERIC_IMPORT_NO_SYNTHESIS),
                lex::opt_any_lexeme{},
                "Imported generic '" + tpl_agg->get_short_name() + "' has no exported synthesis in its KDI; "
                "rebuild the library with the current compiler");
        }
        const auto same_cstring_contract = [](const function& left, const function& right) {
            if (!left.is_extern() || !right.is_extern()
                || left.get_short_name() != right.get_short_name()
                || left.get_mangled_name() != right.get_mangled_name()
                || left.parameters().size() != right.parameters().size()) return false;
            for (size_t i = 0; i < left.parameters().size(); ++i)
                if (left.parameters()[i]->is_ffi_cstring() != right.parameters()[i]->is_ffi_cstring())
                    return false;
            return true;
        };
        const auto requires_cstring_contract = [](const function& fn) {
            return fn.is_extern() && std::any_of(fn.parameters().begin(), fn.parameters().end(),
                [](const auto& param) { return param->is_ffi_cstring(); });
        };
        for (const auto& child : synthesis->get_children()) {
            auto method = std::dynamic_pointer_cast<function>(child);
            if (!method || !requires_cstring_contract(*method)) continue;
            auto signatures = tpl_agg->get_functions(method->get_short_name());
            if (std::none_of(signatures.begin(), signatures.end(), [&](const auto& signature) {
                    return signature && same_cstring_contract(*signature, *method);
                })) {
                throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_PARAM_TYPE_UNRESOLVED),
                    lex::opt_any_lexeme{},
                    "Cannot validate CString contract for imported generic method '{}': "
                    "its signature and erased synthesis disagree", {method->get_fq_name()});
            }
        }
        const auto subst = template_instantiator::build_substitution_map_public(*ti, model_args);
        for (const auto& child : tpl_agg->get_children()) {
            auto method = std::dynamic_pointer_cast<function>(child);
            if (!method) continue;
            if (requires_cstring_contract(*method)) {
                auto candidates = synthesis->get_functions(method->get_short_name());
                if (std::none_of(candidates.begin(), candidates.end(), [&](const auto& candidate) {
                        return candidate && same_cstring_contract(*method, *candidate);
                    })) {
                    throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_PARAM_TYPE_UNRESOLVED),
                        lex::opt_any_lexeme{},
                        "Cannot validate CString contract for imported generic method '{}': "
                        "its signature and erased synthesis disagree", {method->get_fq_name()});
                }
            }
            for (const auto& param : method->parameters()) {
                if (!param->is_ffi_cstring() || param->is_ffi_cstring_type_validated()) continue;
                auto specialized = substitute_type(param->get_type(), subst);
                auto resolved = resolve_type_chain(specialized, method.get());
                validate_ffi_cstring_parameter(*this, *method, *param,
                    resolved ? resolved : specialized);
            }
        }
        record_generic_usage(*ti, model_args);
        _generic_constructor_usages[&context_elem] = {
            tpl_agg, build_generic_usage_descriptor(*ti, model_args)};
        if (dynamic_cast<const expression*>(&context_elem)) {
            _generic_qualifier_usages[&context_elem] = build_generic_usage_descriptor(*ti, model_args);
        }
        if (auto site_var = dynamic_cast<const variable_definition*>(&context_elem)) {
            _generic_usage_by_site[site_var] = build_generic_usage_descriptor(*ti, model_args);
        }
        return synthesis->get_struct_type();
    }

    if (tpl_agg->is_generic()) {
        concrete_agg = template_instantiator::synthesize_generic_aggregate(
            *tpl_agg, parent_ns_ptr, _unit, _context, *this);
        if (concrete_agg && ti) {
            const auto key = build_instantiation_key(model_args);
            ti->instantiations[key] = concrete_agg;
            record_generic_usage(*ti, model_args);
            if (dynamic_cast<const expression*>(&context_elem)) {
                _generic_qualifier_usages[&context_elem] = build_generic_usage_descriptor(*ti, model_args);
            }
            if (auto site_var = dynamic_cast<const variable_definition*>(&context_elem)) {
                _generic_usage_by_site[site_var] = build_generic_usage_descriptor(*ti, model_args);
            }
        }
    } else {
        concrete_agg = template_instantiator::instantiate_aggregate(
            *tpl_agg, model_args, parent_ns_ptr, _unit, _context, *this);
    }
    if (!concrete_agg) return {};
    if (concrete_agg->is_imported()) {
        ensure_template_type_ready(concrete_agg->get_struct_type(), context_elem);
        return concrete_agg->get_struct_type();
    }

    // 4b. Resolve unresolved member-variable references in method bodies.
    template_instantiator::resolve_body_symbols(concrete_agg);
    template_instantiator::inject_base_subobject_fields(concrete_agg);
    template_instantiator::ensure_virtual_base_layout_fields(concrete_agg);
    template_instantiator::inject_constructor_member_inits(concrete_agg);

    if (concrete_agg->get_struct_type()) {
        template_instantiator::prepare_inner_aggregates(concrete_agg);
        resolve_instantiated_aggregate(*concrete_agg);
        return concrete_agg->get_struct_type();
    }

    _instantiation_layouts_in_progress.insert(concrete_agg.get());
    auto layout_guard = k::make_scope_exit([&] {
        _instantiation_layouts_in_progress.erase(concrete_agg.get());
    });
    std::string origin_ns_fq = (ti && !ti->origin_module_ns_fq.empty())
                               ? ti->origin_module_ns_fq
                               : (parent_ns_ptr ? parent_ns_ptr->get_fq_name() : std::string{});
    auto enclosing_aggregate = concrete_agg->parent<aggregate>();
    if (enclosing_aggregate) origin_ns_fq = enclosing_aggregate->get_fq_name();
    const std::string inst_key = unit::make_instantiation_registry_key(
        origin_ns_fq, concrete_agg->get_short_name());
    std::shared_ptr<struct_type> st_type;
    if (auto existing = _unit.find_instantiation_struct_type(inst_key)) {
        st_type = existing;
        st_type->reassign_aggregate(concrete_agg->shared_as<aggregate>());
    } else {
        auto type_name = enclosing_aggregate && !concrete_agg->get_fq_name().empty()
            ? concrete_agg->get_name().without_root_prefix().to_string()
            : concrete_agg->get_short_name();
        st_type = std::shared_ptr<struct_type>{
            new struct_type(type_name, concrete_agg->shared_as<aggregate>())};
        _context->add_struct(st_type);
        _unit.register_instantiation_struct_type(inst_key, st_type);
    }
    concrete_agg->set_struct_type(st_type);
    template_instantiator::prepare_inner_aggregates(concrete_agg);

    for (auto& child : concrete_agg->get_children()) {
        if (auto fn = std::dynamic_pointer_cast<function>(child)) {
            if (fn->is_member() && !fn->is_static()) {
                fn->create_this_parameter();
            }
        }
    }
    for (auto& ctor : concrete_agg->constructors()) {
        if (ctor && !ctor->get_this_parameter()) {
            ctor->create_this_parameter();
        }
    }
    if (auto dtor = concrete_agg->get_destructor()) {
        if (!dtor->get_this_parameter()) {
            dtor->create_this_parameter();
        }
    }
    for (auto& child : concrete_agg->get_children()) {
        auto nested = std::dynamic_pointer_cast<aggregate>(child);
        if (!nested || nested->is_template()) continue;
        if (!nested->get_struct_type()) {
            auto nested_st_type = std::make_shared<struct_type>(
                nested->get_short_name(), nested->shared_as<aggregate>());
            _context->add_struct(nested_st_type);
            nested->set_struct_type(nested_st_type);
        }
        for (auto& nc : nested->get_children()) {
            if (auto fn = std::dynamic_pointer_cast<function>(nc)) {
                if (fn->is_member() && !fn->is_static() && !fn->get_this_parameter()) {
                    fn->create_this_parameter();
                }
            }
        }
        for (auto& nc : nested->constructors()) {
            if (nc && !nc->get_this_parameter()) {
                nc->create_this_parameter();
            }
        }
        if (auto nd = nested->get_destructor()) {
            if (!nd->get_this_parameter()) {
                nd->create_this_parameter();
            }
        }
    }
    if (concrete_agg->get_fq_name().empty() && !concrete_agg->get_short_name().empty()) {
        if (auto ancestor = concrete_agg->template ancestor<named_element>()) {
            concrete_agg->assign_name(ancestor->get_name().with_back(concrete_agg->get_short_name()));
        }
    }
    concrete_agg->update_mangled_name();

    if (auto kl = std::dynamic_pointer_cast<model::klass>(concrete_agg)) {
        ensure_klass_vtable_built(*kl);
    }

    auto update_children_names = [](aggregate& agg) {
        for (auto& child : agg.get_children()) {
            if (auto fn = std::dynamic_pointer_cast<function>(child)) {
                if (auto parent_named = fn->template parent<named_element>()) {
                    fn->assign_name(parent_named->get_name().with_back(fn->get_short_name()));
                }
                fn->update_mangled_name();
            } else if (auto gv = std::dynamic_pointer_cast<global_variable_definition>(child)) {
                if (auto parent_named = gv->template parent<named_element>()) {
                    gv->assign_name(parent_named->get_name().with_back(gv->get_short_name()));
                }
            }
        }
    };
    update_children_names(*concrete_agg);

    for (auto& child : concrete_agg->get_children()) {
        if (auto nested = std::dynamic_pointer_cast<aggregate>(child)) {
            if (auto ancestor = nested->template ancestor<named_element>()) {
                nested->assign_name(ancestor->get_name().with_back(nested->get_short_name()));
            }
            nested->update_mangled_name();
            update_children_names(*nested);
        } else if (auto nested_un = std::dynamic_pointer_cast<union_type_def>(child)) {
            if (auto ancestor = nested_un->template ancestor<named_element>()) {
                nested_un->assign_name(ancestor->get_name().with_back(nested_un->get_short_name()));
            }
            nested_un->update_mangled_name();
            if (auto kind_enum = nested_un->get_kind_enum()) {
                kind_enum->assign_name(nested_un->get_name().with_back(kind_enum->get_short_name()));
            }
        }
    }

    std::unordered_map<aggregate*, std::shared_ptr<struct_type>> nested_remap;
    if (tpl_agg) {
        for (auto& tpl_child : tpl_agg->get_children()) {
            auto tpl_nested = std::dynamic_pointer_cast<aggregate>(tpl_child);
            if (!tpl_nested || tpl_nested->is_template()) continue;
            for (auto& conc_child : concrete_agg->get_children()) {
                auto conc_nested = std::dynamic_pointer_cast<aggregate>(conc_child);
                if (!conc_nested) continue;
                if (conc_nested->get_short_name() == tpl_nested->get_short_name()) {
                    if (!conc_nested->get_struct_type()) {
                        auto nested_st = std::make_shared<struct_type>(
                            conc_nested->get_short_name(), conc_nested->shared_as<aggregate>());
                        _context->add_struct(nested_st);
                        conc_nested->set_struct_type(nested_st);
                    }
                    nested_remap[tpl_nested.get()] = conc_nested->get_struct_type();
                    break;
                }
            }
        }
    }

    auto remap_nested_type = [&](const std::shared_ptr<type>& t) -> std::shared_ptr<type> {
        if (!t || nested_remap.empty()) return t;
        std::shared_ptr<type> effective = t;
        if (auto ut = std::dynamic_pointer_cast<unresolved_type>(t)) {
            if (ut->is_resolved()) effective = ut->get_resolved();
        }
        if (auto st = std::dynamic_pointer_cast<struct_type>(effective)) {
            auto agg = st->get_struct();
            if (agg) {
                auto it = nested_remap.find(agg.get());
                if (it != nested_remap.end()) return it->second;
            }
            return t;
        }
        auto inner = effective->get_subtype();
        if (!inner) return t;
        std::function<std::shared_ptr<type>(const std::shared_ptr<type>&)> remap_recursive;
        remap_recursive = [&](const std::shared_ptr<type>& ty) -> std::shared_ptr<type> {
            if (!ty) return ty;
            if (auto st = std::dynamic_pointer_cast<struct_type>(ty)) {
                auto agg = st->get_struct();
                if (agg) {
                    auto it = nested_remap.find(agg.get());
                    if (it != nested_remap.end()) return it->second;
                }
                return ty;
            }
            if (auto ut = std::dynamic_pointer_cast<unresolved_type>(ty)) {
                if (ut->is_resolved()) {
                    auto resolved = ut->get_resolved();
                    if (auto st = std::dynamic_pointer_cast<struct_type>(resolved)) {
                        auto agg = st->get_struct();
                        if (agg) {
                            auto it = nested_remap.find(agg.get());
                            if (it != nested_remap.end()) return it->second;
                        }
                    }
                }
                return ty;
            }
            auto sub = ty->get_subtype();
            if (!sub) return ty;
            auto new_sub = remap_recursive(sub);
            if (new_sub == sub) return ty;
            if (type::is_reference(ty))   return new_sub->get_reference();
            if (type::is_pointer(ty))     return new_sub->get_pointer();
            if (type::is_link(ty))        return new_sub->get_link();
            if (type::is_view(ty))        return new_sub->get_view();
            if (type::is_owner(ty))       return new_sub->get_owner();
            if (type::is_drain(ty))       return new_sub->get_drain();
            if (type::is_const(ty))       return new_sub->get_const();
            if (type::is_array(ty)) {
                if (auto sa = std::dynamic_pointer_cast<sized_array_type>(ty))
                    return new_sub->get_array(sa->get_size());
                return new_sub->get_array();
            }
            return ty;
        };
        auto remapped = remap_recursive(effective);
        if (remapped != effective) return remapped;
        return t;
    };

    auto resolve_member_vars = [&](aggregate& agg) {
        const auto children = agg.get_children();
        for (const auto& child : children) {
            auto mv = std::dynamic_pointer_cast<member_variable_definition>(child);
            if (!mv || mv->get_short_name() == "__parent__") continue;
            auto var_type = mv->get_type();
            if (!var_type) continue;
            auto remapped = remap_nested_type(var_type);
            if (remapped != var_type) {
                mv->set_type(remapped);
                continue;
            }
            if (type::is_resolved(var_type)) continue;
            auto resolved = resolve_type_chain(var_type, &agg);
            if (resolved && (type::is_resolved(resolved) || std::dynamic_pointer_cast<struct_type>(resolved)
                             || (resolved->get_subtype() && std::dynamic_pointer_cast<struct_type>(resolved->get_subtype())))) {
                mv->set_type(resolved);
            }
        }
    };
    resolve_member_vars(*concrete_agg);
    // Resolving a member can instantiate another child of concrete_agg.
    const auto nested_children = concrete_agg->get_children();
    for (const auto& child : nested_children) {
        if (auto nested = std::dynamic_pointer_cast<aggregate>(child)) {
            if (!nested->is_template()) resolve_member_vars(*nested);
        }
    }

    std::unordered_set<struct_type*> in_progress;
    const auto layout_children = concrete_agg->get_children();
    for (const auto& child : layout_children) {
        if (auto nested = std::dynamic_pointer_cast<aggregate>(child)) {
            if (nested->is_template()) continue;
            if (auto nst = nested->get_struct_type()) {
                _context->resolve_struct_type(nst, in_progress);
            }
        }
    }
    _context->resolve_struct_type(st_type, in_progress);
    _instantiation_layouts_in_progress.erase(concrete_agg.get());
    resolve_instantiated_aggregate(*concrete_agg);
    return st_type;
}

type_reference_resolver::ctad_resolution_result type_reference_resolver::resolve_ctad(
    const std::shared_ptr<aggregate>& tpl_agg,
    const std::vector<std::shared_ptr<expression>>& args,
    const element& context_elem,
    const lex::opt_any_lexeme& loc_lexeme)
{
    ctad_resolution_result result;
    if (!tpl_agg || !tpl_agg->is_template()) {
        result.success = false;
        result.failure_reason = "Not a template aggregate";
        return result;
    }

    auto* template_info = tpl_agg->get_tpl_info();
    const bool imported_generic = template_info && template_info->is_generic
        && template_info->is_imported_signature_only;
    bool committed_usage = false;
    auto clear_failed_usage = k::make_scope_exit([&] {
        if (!imported_generic || committed_usage) return;
        _generic_constructor_usages.erase(&context_elem);
        if (auto site = dynamic_cast<const variable_definition*>(&context_elem))
            _generic_usage_by_site.erase(site);
    });
    auto commit_usage = [&](const std::vector<template_argument>& args) {
        if (!imported_generic) return;
        auto bindings = build_generic_usage_descriptor(*template_info, args);
        _generic_constructor_usages[&context_elem] = {tpl_agg, bindings};
        if (auto site = dynamic_cast<const variable_definition*>(&context_elem))
            _generic_usage_by_site[site] = std::move(bindings);
        committed_usage = true;
    };

    std::vector<std::shared_ptr<type>> arg_types;
    for (auto& a : args) {
        arg_types.push_back(a ? a->get_type() : nullptr);
    }

    auto deduction_res = deduce_aggregate_ctad_candidates(
        *tpl_agg, arg_types, [&](const std::vector<template_argument>& candidate_args,
                                ctad_guide_kind guide) {
            auto params = template_info->params;
            bool proven_arguments = false;
            if (!template_info->is_generic && guide == ctad_guide_kind::copy
                && arg_types.size() == 1 && arg_types[0]) {
                auto input = type::canonical(type::remove_const(arg_types[0]));
                if (type::is_reference(input))
                    input = type::canonical(type::remove_const(input->get_subtype()));
                auto st = std::dynamic_pointer_cast<struct_type>(input);
                auto instance = st ? st->get_struct() : nullptr;
                proven_arguments = instance && instance->get_tpl_definition() == tpl_agg
                    && candidate_args.size() == template_info->params.size()
                    && std::all_of(candidate_args.begin(), candidate_args.end(),
                                   scope_lookup::is_local_concrete_constraint_argument);
            } else if (!template_info->is_generic) {
                const bool no_defaults = std::none_of(
                    template_info->params.begin(), template_info->params.end(),
                    [](const auto& param) {
                        return param.default_type || param.default_value.has_value()
                            || param.default_value_expr;
                    });
                proven_arguments = (guide == ctad_guide_kind::constructor && no_defaults)
                    || scope_lookup::has_proven_local_ctad_default(
                           *tpl_agg, *template_info, candidate_args);
            }
            if (proven_arguments) {
                auto local_bound = scope_lookup::analyze_local_aggregate_constraint(
                    _unit, *tpl_agg, *template_info, candidate_args, context_elem);
                // Let the resolver reject these candidates and retain missing-bound diagnostics.
                if (local_bound.state == scope_lookup::local_bound_state::missing
                    || local_bound.state == scope_lookup::local_bound_state::violated) return true;
                for (auto i : local_bound.verified_indices) params[i].constraint_type.reset();
            }
            // An undecided bound is not a violation here: the candidate reaches
            // the instantiation check, which fails closed with its diagnostic.
            return !evaluate_template_arg_constraints(params, candidate_args).is_invalid();
        });
    if (!deduction_res.success || deduction_res.candidates.empty()) {
        result.success = false;
        result.failure_reason = deduction_res.failure_reason;
        return result;
    }

    struct CandidateMatch {
        std::shared_ptr<aggregate> concrete_agg;
        std::shared_ptr<struct_type> concrete_st;
        std::shared_ptr<constructor> selected_ctor;
        std::vector<template_argument> deduced_args;
        std::vector<std::shared_ptr<expression>> adapted_args;
        cast_weight score = CAST_NONE;
        size_t defaults_used = 0;
        bool is_copy_guide = false;
    };

    std::vector<CandidateMatch> viable_matches;
    std::string missing_bound;

    for (const auto& cand : deduction_res.candidates) {
        auto local_bound = scope_lookup::analyze_local_aggregate_constraint(
            _unit, *tpl_agg, *template_info, cand.deduced_args, context_elem);
        if (local_bound.state == scope_lookup::local_bound_state::missing) {
            if (missing_bound.empty()) missing_bound = local_bound.name;
            continue;
        }
        if (local_bound.state == scope_lookup::local_bound_state::violated) continue;
        auto concrete_st_raw = instantiate_template_aggregate(
            tpl_agg, cand.deduced_args, context_elem);
        auto concrete_st = std::dynamic_pointer_cast<struct_type>(concrete_st_raw);
        if (!concrete_st) continue;
        auto concrete_agg = concrete_st->get_struct();
        if (!concrete_agg) continue;

        if (cand.is_copy_guide) {
            CandidateMatch m;
            m.concrete_agg = concrete_agg;
            m.concrete_st = concrete_st;
            m.selected_ctor = nullptr;
            m.deduced_args = cand.deduced_args;
            m.adapted_args = args;
            m.score = CAST_NONE;
            m.defaults_used = 0;
            m.is_copy_guide = true;
            viable_matches.push_back(std::move(m));
            continue;
        }

        if (cand.is_default_guide) {
            auto constructors = concrete_agg->constructors();
            std::shared_ptr<constructor> default_ctor = nullptr;
            for (auto& c : constructors) {
                if (c->parameters().empty() || std::all_of(c->parameters().begin(), c->parameters().end(),
                    [](const auto& p) { return p->has_default_expr(); })) {
                    default_ctor = c;
                    break;
                }
            }
            CandidateMatch m;
            m.concrete_agg = concrete_agg;
            m.concrete_st = concrete_st;
            m.selected_ctor = default_ctor;
            m.deduced_args = cand.deduced_args;
            m.adapted_args = {};
            m.score = CAST_NONE;
            m.defaults_used = 0;
            m.is_copy_guide = false;
            viable_matches.push_back(std::move(m));
            continue;
        }

        // Explicit constructor candidate
        auto constructors = concrete_agg->constructors();
        if (constructors.empty()) continue;

        auto [best_ctor, adapted] = get_best_matching_constructor(constructors, args);
        if (best_ctor) {
            cast_weight total_score = CAST_NONE;
            for (size_t i = 0; i < args.size() && i < best_ctor->parameters().size(); ++i) {
                auto w = compute_cast_weight(args[i], best_ctor->parameters()[i]->get_type());
                if (w > total_score) total_score = w;
            }
            size_t defaults = 0;
            if (best_ctor->parameters().size() > args.size()) {
                defaults = best_ctor->parameters().size() - args.size();
            }
            CandidateMatch m;
            m.concrete_agg = concrete_agg;
            m.concrete_st = concrete_st;
            m.selected_ctor = best_ctor;
            m.deduced_args = cand.deduced_args;
            m.adapted_args = std::move(adapted);
            m.score = total_score;
            m.defaults_used = defaults;
            m.is_copy_guide = false;
            viable_matches.push_back(std::move(m));
        }
    }

    if (viable_matches.empty()) {
        result.success = false;
        result.failure_reason = missing_bound.empty()
            ? "No viable constructor found for deduced template arguments"
            : "unresolved template bound '" + missing_bound + "'";
        return result;
    }

    // Rank viable candidates
    // Prefer copy guide if exact match
    for (const auto& vm : viable_matches) {
        if (vm.is_copy_guide) {
            if (imported_generic) {
                for (const auto& other : viable_matches) {
                    if (other.is_copy_guide
                        && build_instantiation_key(other.deduced_args)
                            != build_instantiation_key(vm.deduced_args)) {
                        result.failure_reason = "Ambiguous generic copy deduction for '" +
                            tpl_agg->get_short_name() + "'";
                        return result;
                    }
                }
            }
            result.success = true;
            result.concrete_aggregate = vm.concrete_agg;
            result.concrete_struct_type = vm.concrete_st;
            result.selected_constructor = vm.selected_ctor;
            result.deduced_args = vm.deduced_args;
            result.adapted_args = vm.adapted_args;
            result.is_copy_guide = true;
            commit_usage(vm.deduced_args);
            return result;
        }
    }

    auto best_it = viable_matches.begin();
    for (auto it = viable_matches.begin() + 1; it != viable_matches.end(); ++it) {
        if (it->score < best_it->score) {
            best_it = it;
        } else if (it->score == best_it->score) {
            if (it->defaults_used < best_it->defaults_used) {
                best_it = it;
            }
        }
    }

    for (auto it = viable_matches.begin(); it != viable_matches.end(); ++it) {
        if (it != best_it && it->score == best_it->score && it->defaults_used == best_it->defaults_used) {
            if (it->concrete_agg != best_it->concrete_agg
                || (imported_generic && build_instantiation_key(it->deduced_args)
                    != build_instantiation_key(best_it->deduced_args))) {
                result.success = false;
                result.failure_reason = "Ambiguous class template argument deduction for '" +
                    tpl_agg->get_short_name() + "'";
                return result;
            }
        }
    }

    result.success = true;
    result.concrete_aggregate = best_it->concrete_agg;
    result.concrete_struct_type = best_it->concrete_st;
    result.selected_constructor = best_it->selected_ctor;
    result.deduced_args = best_it->deduced_args;
    result.adapted_args = best_it->adapted_args;
    result.is_copy_guide = best_it->is_copy_guide;
    commit_usage(best_it->deduced_args);
    return result;
}

std::shared_ptr<type> type_reference_resolver::try_instantiate_template_type(
    const std::shared_ptr<unresolved_type>& unres,
    const element& context_elem)
{
    const auto& base_name = unres->type_id();
    const auto& ast_args = unres->get_ast_template_args();
    const auto& model_targs = unres->get_model_template_args();
    const bool model_only = unres->has_model_only_template_args();
    const auto arg_count = model_only ? model_targs.size() : ast_args.size();
    const auto resolved_argument = [](const std::shared_ptr<type>& argument) {
        return argument && (type::is_resolved(argument)
            || std::dynamic_pointer_cast<struct_type>(argument));
    };

    // 0. A parameterised alias renames a family of types and is resolved by
    // substitution, never by instantiating an entity of its own.
    if (auto aliased = try_resolve_alias_template(unres, context_elem)) {
        return aliased;
    }

    // 1. Look up the template aggregate by base name
    std::shared_ptr<aggregate> tpl_agg = find_template_aggregate(base_name, context_elem);
    // 1b. If no template aggregate found, look for template unions
    std::shared_ptr<union_type_def> tpl_union;
    if (!tpl_agg) {
        for (auto current = context_elem.shared_as<const element>(); current; current = current->parent<element>()) {
            if (auto uh = std::dynamic_pointer_cast<const union_holder>(current)) {
                if (base_name.size() == 1) {
                    if (auto un = uh->get_union(base_name.front())) {
                        if (un->is_template()) { tpl_union = un; break; }
                        return {};
                    }
                }
            }
            if (scope_lookup::is_definition_namespace_boundary(*current)) break;
        }
        if (!tpl_union && !scope_lookup::is_imported_definition_context(context_elem)) {
            auto root_ns = _unit.get_root_namespace();
            if (root_ns && base_name.size() == 1) {
                if (auto un = root_ns->get_union(base_name.front())) {
                    if (un->is_template()) tpl_union = un;
                }
            }
        }
        if (!tpl_union) {
            if (auto un = scope_lookup::lookup_union(
                    std::const_pointer_cast<element>(context_elem.shared_as<const element>()),
                    base_name.to_string()); un && un->is_template()) tpl_union = un;
        }
        if (!tpl_union && base_name.size() == 1) {
            for (const auto& imp : _unit.get_imports()) {
                if (imp.module_name.empty()) continue;
                if (scope_lookup::is_imported_definition_context(context_elem)
                    && imp.module_name != k::name{"k"}) continue;
                auto imported_ns = _unit.get_root_namespace();
                for (std::size_t i = 0; imported_ns && i < imp.module_name.size(); ++i) {
                    imported_ns = imported_ns->get_child_namespace(imp.module_name[i]);
                }
                if (!imported_ns) continue;
                if (auto un = imported_ns->get_union(base_name.front())) {
                    if (un->is_template()) { tpl_union = un; break; }
                }
            }
        }
    }
    if (!tpl_agg && !tpl_union) return {};

    tpl_info* ti = tpl_agg ? tpl_agg->get_tpl_info() : tpl_union->get_tpl_info();
    if (!ti) return {};

    // 2. Validate argument count (allow fewer args if trailing params have defaults)
    if (arg_count > ti->params.size()) return {};
    if (arg_count < ti->params.size()) {
        for (size_t i = arg_count; i < ti->params.size(); ++i) {
            auto& param = ti->params[i];
            if (param.is_type_param() && !param.default_type) return {};
            if (param.is_value_param() && !param.default_value.has_value()) return {};
        }
    }

    // 3. Convert AST template args to model template_arguments
    std::vector<template_argument> model_args;
    model_args.reserve(ti->params.size());
    // Pre-resolved model-level template arguments, set by substitute_type() during
    // template instantiation when the AST arg name (e.g. "T") is no longer in scope
    // in the concrete entity. Indexed parallel to ast_args; a null slot means "use
    // the normal AST resolution path below".
    for (size_t i = 0; i < arg_count; ++i) {
        if (model_only) {
            if (!ti->params[i].is_type_param() || !model_targs[i]
                || type::contains_template_placeholder(model_targs[i])) return {};
            auto arg_type = resolve_type_chain(model_targs[i], &context_elem);
            if (!arg_type || type::contains_unresolved(arg_type)) return {};
            model_args.push_back(template_argument::make_type(arg_type));
            continue;
        }
        const auto& ast_arg = ast_args[i];
        // Resolve the value parameter's declared type once, up-front, so that
        // enum-typed value params (still an unresolved_type placeholder at
        // model_builder time) are properly validated by the evaluator below.
        std::shared_ptr<type> expected_value_type;
        if (i < ti->params.size()) {
            expected_value_type = ti->params[i].value_type;
            if (expected_value_type && !type::is_resolved(expected_value_type)) {
                auto resolved_vt = _context->resolve_type(expected_value_type);
                if (resolved_vt && type::is_resolved(resolved_vt)) expected_value_type = resolved_vt;
            }
        }
        if (i < ti->params.size() && ti->params[i].is_value_param() && ast_arg->is_type()) {
            // Bare qualified name always parses as a type-specifier arg; since
            // this parameter position is a VALUE parameter, reinterpret it as
            // a constant expression (enum constant, dependent value param, ...).
            auto eval = evaluate_template_value_arg_from_type_spec(
                ast_arg->type_arg.get(), context_elem, _context, expected_value_type, &_unit);
            if (eval.is_error()) {
                throw_error(eval.error_code, lex::opt_any_lexeme{}, eval.message, eval.message_args);
            }
            if (eval.ok()) {
                model_args.push_back(template_argument::make_value(*eval.value, expected_value_type));
                continue;
            }
            return {};
        }
        if (ast_arg->is_type()) {
            // Prefer a pre-resolved model-level template argument when present.
            if (i < model_targs.size() && model_targs[i]
                && (type::is_resolved(model_targs[i])
                    || std::dynamic_pointer_cast<struct_type>(model_targs[i]))) {
                model_args.push_back(template_argument::make_type(model_targs[i]));
                continue;
            }
            // A nested template reference produced by substitution (e.g. 'Box<T>'
            // in 'Pair<Box<T>, int>') is itself an unresolved_type carrying
            // substituted model arguments: resolve it recursively.
            if (i < model_targs.size() && model_targs[i]) {
                if (auto nested = std::dynamic_pointer_cast<unresolved_type>(model_targs[i])) {
                    if (nested->has_model_template_args()) {
                        if (auto nested_res = try_instantiate_template_type(nested, context_elem)) {
                            if (resolved_argument(nested_res)) {
                                model_args.push_back(template_argument::make_type(nested_res));
                                continue;
                            }
                        }
                    }
                }
            }
            // Resolve the type argument through the context (normal path)
            auto arg_type = _context->from_type_specifier(*ast_arg->type_arg);
            if (!resolved_argument(arg_type)) {
                // Try resolving it further through the resolver
                if (arg_type) {
                    if (auto unres_arg = std::dynamic_pointer_cast<unresolved_type>(arg_type)) {
                        // Nested template instantiation (e.g. 'Box<K>' used as a template
                        // argument, where 'K' is itself an enclosing template parameter that
                        // still needs substitution). Recurse so the inner placeholder(s) go
                        // through the very same substitution-map machinery used below for a
                        // bare placeholder -- otherwise only the base name ('Box') would be
                        // looked up (ignoring its own template arguments) and resolution
                        // would spuriously fail or match the uninstantiated template itself.
                        if (unres_arg->has_template_args()) {
                            auto nested = try_instantiate_template_type(unres_arg, context_elem);
                            if (resolved_argument(nested)) {
                                arg_type = nested;
                            } else {
                                return {};
                            }
                        }
                        // A bare template-parameter placeholder (e.g. 'I'/'O'/'T' used
                        // inside the defining template's own body) must NOT be resolved
                        // via a global/namespace name lookup — an unrelated user type
                        // that happens to share the same short name (e.g. `interface I`)
                        // would be spuriously matched. Only the substitution-map
                        // recovery paths below may legitimately resolve it.
                        if (!resolved_argument(arg_type)
                            && !unres_arg->is_template_param_placeholder()
                            && !is_enclosing_template_param_name(context_elem, unres_arg->type_id().to_string())) {
                            auto resolved = resolve_type_by_name(unres_arg->type_id(), context_elem);
                            if (resolved_argument(resolved)) {
                                arg_type = resolved;
                            }
                        }
                        // If still not resolved, check if we are inside a concrete template
                        // function instantiation that carries the substitution map.  This
                        // handles cases like  e : Expected<R,E>  in expected__int_int where
                        // "R" and "E" are no longer in scope but the subst map is stored on the
                        // containing function.
                        if (!resolved_argument(arg_type)) {
                            // Check if context_elem itself is the concrete function
                            const function* owning_fn = dynamic_cast<const function*>(&context_elem);
                            if (!owning_fn) {
                                // Walk up to find the nearest enclosing function
                                if (auto parent_fn = context_elem.ancestor<function>()) {
                                    owning_fn = parent_fn.get();
                                }
                            }
                            if (owning_fn && owning_fn->has_tpl_instantiation_subst()) {
                                const auto& fn_subst = owning_fn->get_tpl_instantiation_subst();
                                auto sit = fn_subst.find(unres_arg->type_id().to_string());
                                if (sit == fn_subst.end() && !unres_arg->type_id().empty()) {
                                    sit = fn_subst.find(unres_arg->type_id().back());
                                }
                                if (sit != fn_subst.end() && resolved_argument(sit->second)) {
                                    arg_type = sit->second;
                                }
                            }
                            // If still not resolved, check if context is inside a
                            // template-instantiated aggregate that carries param→arg mapping.
                            if (!resolved_argument(arg_type)) {
                                const aggregate* owning_agg = dynamic_cast<const aggregate*>(&context_elem);
                                if (!owning_agg) {
                                    if (auto parent_agg = context_elem.ancestor<aggregate>()) {
                                        owning_agg = parent_agg.get();
                                    }
                                }
                                if (owning_agg && owning_agg->has_tpl_args()) {
                                    // Reconstruct subst map from template params and args
                                    auto tpl_base_name = owning_agg->get_tpl_base_name();
                                    // Find the template definition to get param names
                                    std::shared_ptr<aggregate> tpl_def;
                                    if (auto parent_ns = owning_agg->parent<ns>()) {
                                        tpl_def = parent_ns->get_aggregate(tpl_base_name);
                                    }
                                    if (tpl_def && tpl_def->get_tpl_info()) {
                                        const auto& params = tpl_def->get_tpl_info()->params;
                                        const auto& args = owning_agg->get_tpl_args();
                                        for (size_t pi = 0; pi < params.size() && pi < args.size(); ++pi) {
                                            if (params[pi].is_type_param() && args[pi].is_type()) {
                                                std::string pname = params[pi].name;
                                                if (pname == unres_arg->type_id().to_string() ||
                                                    (!unres_arg->type_id().empty() && pname == unres_arg->type_id().back())) {
                                                    if (resolved_argument(args[pi].type_arg)) {
                                                        arg_type = args[pi].type_arg;
                                                        break;
                                                    }
                                                }
                                            }
                                        }
                                    } else {
                                    }
                                } else {
                                }
                            }
                        }
                    } else {
                        // Wrapper type (pointer, owner, reference, etc.) around an unresolved inner type.
                        // Use resolve_type_chain to recursively resolve inner types.
                        auto resolved = resolve_type_chain(arg_type, &context_elem);
                        if (resolved && type::is_resolved(resolved)) {
                            arg_type = resolved;
                        }
                    }
                }
            }
            if (!resolved_argument(arg_type)) return {};
            model_args.push_back(template_argument::make_type(arg_type));
        } else if (ast_arg->is_value()) {
            // Value template argument — evaluate as a compile-time constant
            // expression (literal, enum constant, dependent value parameter,
            // or an arithmetic/logical/cast combination thereof).
            auto eval = evaluate_template_value_arg(ast_arg->value_arg.get(), context_elem, _context, expected_value_type, &_unit);
            if (eval.is_error()) {
                throw_error(eval.error_code, lex::opt_any_lexeme{}, eval.message, eval.message_args);
            }
            if (!eval.ok()) return {};
            model_args.push_back(template_argument::make_value(*eval.value, expected_value_type));
        } else {
            return {};
        }
    }
    // 3b. Fill in default arguments for missing trailing parameters
    for (size_t i = arg_count; i < ti->params.size(); ++i) {
        auto& param = ti->params[i];
        if (param.is_type_param() && param.default_type) {
            auto def_type = param.default_type;
            if (!type::is_resolved(def_type)) {
                auto unres_def = std::dynamic_pointer_cast<unresolved_type>(param.default_type);
                const element& declaration = tpl_agg ? static_cast<const element&>(*tpl_agg)
                                                     : static_cast<const element&>(*tpl_union);
                auto using_target = !ti->is_generic && unres_def && !unres_def->is_template_param_placeholder()
                    && !unres_def->has_template_args() && !unres_def->has_model_template_args()
                    ? scope_lookup::lookup_qualified_using(
                          declaration.shared_as<const element>(), unres_def->type_id())
                    : std::nullopt;
                if (using_target) {
                    def_type = resolve_type_by_name(using_target->target, *using_target->scope);
                } else {
                    def_type = _context->resolve_type(def_type);
                    if ((!def_type || !type::is_resolved(def_type)) && unres_def) {
                        auto resolved = resolve_type_by_name(unres_def->type_id(), context_elem);
                        if (resolved && type::is_resolved(resolved)) def_type = resolved;
                    }
                }
            }
            if (!def_type || !type::is_resolved(def_type)) return {};
            model_args.push_back(template_argument::make_type(def_type));
        } else if (param.is_value_param() && param.default_value.has_value()) {
            model_args.push_back(template_argument::make_value(*param.default_value, param.value_type));
        } else {
            return {};
        }
    }

    auto local_bound = tpl_agg
        ? scope_lookup::analyze_local_aggregate_constraint(
              _unit, *tpl_agg, *ti, model_args, context_elem)
        : scope_lookup::local_bound_result{};
    if (local_bound.state == scope_lookup::local_bound_state::missing) {
        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_UNRESOLVED_TYPE_EXPR),
                    lex::opt_any_lexeme{}, "Template '{}' has unresolved bound '{}'",
                    {tpl_agg->get_short_name(), local_bound.name});
    }
    if (local_bound.state == scope_lookup::local_bound_state::violated) {
        auto params = ti->params;
        params[local_bound.parameter_index].constraint_type = local_bound.bound->get_struct_type();
        auto [code, msg] = format_constraint_error(
            tpl_agg->get_short_name(), params, model_args, local_bound.parameter_index, "constraint");
        throw_error(code, lex::opt_any_lexeme{}, msg);
    }

    // Keep the proven declaration-scope result separate from the shared template.
    // Unsupported/dependent cases retain their existing resolution path.
    {
        const element& constraint_ctx = tpl_agg ? static_cast<const element&>(*tpl_agg) : static_cast<const element&>(*tpl_union);
        for (size_t i = 0; i < ti->params.size(); ++i) {
            if (std::find(local_bound.verified_indices.begin(), local_bound.verified_indices.end(), i)
                != local_bound.verified_indices.end()) continue;
            if (scope_lookup::same_declaration_constraint_binder(*ti, i)) continue;
            auto& param = ti->params[i];
            if (param.is_type_param() && param.constraint_type && !type::is_resolved(param.constraint_type)) {
                auto resolved = _context->resolve_type(param.constraint_type);
                if (resolved && type::is_resolved(resolved)) {
                    param.constraint_type = resolved;
                } else if (auto unres = std::dynamic_pointer_cast<unresolved_type>(param.constraint_type)) {
                    auto r = resolve_type_by_name(unres->type_id(), constraint_ctx);
                    if (r && type::is_resolved(r)) param.constraint_type = r;
                }
            }
        }
    }

    // 3d. Validate type constraints (kind filter + base-type constraint)
    {
        std::string tpl_short_name = tpl_agg ? tpl_agg->get_short_name() : tpl_union->get_short_name();
        auto params = bind_same_list_dependent_bounds(*ti, model_args);
        for (auto i : local_bound.verified_indices) params[i].constraint_type.reset();
        tpl_info checked;
        checked.is_generic = ti->is_generic;
        checked.params = params;
        auto verdict = evaluate_template_arg_constraints(checked, model_args);
        k::name written_bound;
        if (verdict.is_unproven_bound()
            && is_independent_written_bound(params, verdict.error_index, &written_bound)) {
            throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_UNRESOLVED_TYPE_EXPR),
                        lex::opt_any_lexeme{}, "Template '{}' has unresolved bound '{}'",
                        {tpl_short_name, written_bound.to_string()});
        }
        if (verdict.is_invalid()) {
            auto [code, msg] = format_constraint_error(
                tpl_short_name, params, model_args, verdict.error_index, verdict.error_kind);
            throw_error(code, lex::opt_any_lexeme{}, msg);
        }
    }

    // 4. Instantiate the template (aggregate or union)
    if (tpl_union) {
        // Template union instantiation
        auto parent_ns_ptr = scope_lookup::enclosing_namespace(*tpl_union);
        if (!parent_ns_ptr) return {};

        auto concrete_union = template_instantiator::instantiate_union(
            *tpl_union, model_args, parent_ns_ptr, _unit, _context, *this);
        if (!concrete_union) return {};

        // If the union already has an LLVM type (from cache), return it
        if (concrete_union->get_struct_type()) return concrete_union->get_struct_type();

        // Create a struct_type and run LLVM type resolution for it
        auto& llvm_ctx = _context->llvm_context();
        auto* union_llvm_type = llvm::StructType::create(llvm_ctx, concrete_union->get_mangled_name() + "_union");
        auto st_type = std::make_shared<struct_type>(concrete_union->get_short_name(), std::weak_ptr<aggregate>{});
        _context->attach_llvm_struct_type(st_type, union_llvm_type);
        concrete_union->set_struct_type(st_type);
        _context->add_struct(st_type);

        // Resolve alternative types
        for (auto& alt : concrete_union->alternatives_mutable()) {
            if (alt.resolved_type && !type::is_resolved(alt.resolved_type)) {
                auto resolved = resolve_type_chain(alt.resolved_type, concrete_union.get());
                if (resolved && (type::is_resolved(resolved) || !type::contains_unresolved(resolved))) {
                    alt.resolved_type = resolved;
                }
            }
        }

        // Body finalization (discriminant + storage) is deferred to
        // declaration_generator::visit_union, which runs after the LLVM module
        // is initialized.

        return st_type;
    }

    // Template aggregate instantiation
    return instantiate_template_aggregate(tpl_agg, model_args, context_elem);
}

void type_reference_resolver::ensure_template_type_ready(
    const std::shared_ptr<type>& t, const element& scope)
{
    if (!t) return;
    auto canonical = type::canonical(t);
    if (!canonical) return;
    if (auto unresolved = std::dynamic_pointer_cast<unresolved_type>(canonical)) {
        if (unresolved->get_resolved()) ensure_template_type_ready(unresolved->get_resolved(), scope);
        return;
    }
    if (auto sub = canonical->get_subtype()) {
        ensure_template_type_ready(sub, scope);
        return;
    }
    auto st = std::dynamic_pointer_cast<struct_type>(canonical);
    if (auto local = st ? st->get_struct() : nullptr;
        local && local->is_instantiation() && !local->is_imported()) {
        // A late signature pre-pass can create this type after its namespace was
        // visited. A completed LLVM layout does not mean its members are resolved.
        resolve_instantiated_aggregate(*local);
        return;
    }
    auto host = st ? std::dynamic_pointer_cast<imported_aggregate>(st->get_struct()) : nullptr;
    if (!host || !host->has_tpl_args() || host->get_tpl_definition()) return;
    const auto* metadata = host->get_kdi_aggregate();
    if (!metadata || !metadata->template_origin) return;
    auto origin = k::name::from(metadata->template_origin->base_fq_name);
    if (origin.empty()) {
        origin = host->get_name().without_back().with_back(host->get_tpl_base_name());
    }
    auto recipe = find_template_aggregate(origin.with_root_prefix(), scope);
    if (!recipe) return;
    auto added = template_instantiator::hydrate_imported_aggregate(
        *recipe, host->get_tpl_args(), host, _context, *this,
        [this](const std::shared_ptr<type>& field_type, const element& field_scope) {
            return resolve_type_chain(field_type, &field_scope);
        });
    for (const auto& fn : added) {
        if (fn->is_template()) continue;
        symbol_resolver symbols(*this, _context, _unit);
        fn->accept(symbols);
        aggregate_type_resolver aggregates(*this, _context, _unit);
        fn->accept(aggregates);
        signature_resolver signatures(*this, _context, _unit);
        fn->accept(signatures);
        if (_copy_plan_depth > 0) {
            _deferred_plan_work.push_back([this, fn] { fn->accept(*this); });
        } else {
            fn->accept(*this);
        }
    }
}

std::shared_ptr<type> type_reference_resolver::resolve_type_chain(
    const std::shared_ptr<type>& t,
    const element* scope_elem)
{
    if (scope_elem) ensure_template_type_ready(t, *scope_elem);
    if (!t || type::is_resolved(t)) return _context->collapse_callable_addresser(t);
    // A struct_type is semantically resolved even before its LLVM type is materialized.
    if (std::dynamic_pointer_cast<struct_type>(t)) return t;

    // Leaf: a callable prototype whose components are now known (typically the
    // target of a parameterised alias after argument substitution).
    if (auto ucall = std::dynamic_pointer_cast<unresolved_callable_type>(t)) {
        return resolve_callable_type(ucall, scope_elem ? *scope_elem
                                                       : static_cast<const element&>(_unit));
    }

    // Leaf: unresolved_type — delegate to resolve_inner_type which can
    // trigger template instantiation via try_instantiate_template_type.
    if (auto unres = std::dynamic_pointer_cast<unresolved_type>(t)) {
        return resolve_inner_type(t, scope_elem);
    }

    // Wrapper: peel one layer, resolve the subtype recursively, then
    // rebuild the wrapper around the resolved subtype.
    auto sub = t->get_subtype();
    if (!sub) return t;

    auto resolved_sub = resolve_type_chain(sub, scope_elem);
    // Recursive specializations can have complete model types before LLVM layout.
    if (!resolved_sub || type::contains_unresolved(resolved_sub)) return t;

    auto rewrapped = rewrap_like(t, resolved_sub);
    // An addresser applied to a name denoting a callable re-addresses it in
    // place instead of wrapping it.
    if (auto collapsed = _context->collapse_callable_addresser(rewrapped);
        collapsed) {
        return collapsed;
    }

    return rewrapped;
}

/** Rebuild the wrapper kind of @p model around @p sub. */
std::shared_ptr<type> type_reference_resolver::rewrap_like(
    const std::shared_ptr<type>& model,
    const std::shared_ptr<type>& sub)
{
    if (auto pinned = type::make_pinned_wrapper(model, sub)) {
        return pinned;
    }
    if (auto sarr = std::dynamic_pointer_cast<sized_array_type>(model))
        return sub->get_array(sarr->get_size());
    if (std::dynamic_pointer_cast<array_type>(model))     return sub->get_array();
    return model;
}

void type_reference_resolver::finalize_aggregate_destructor(aggregate& agg) {
    std::unordered_set<aggregate*> visited;
    std::function<void(aggregate&)> finalize = [&](aggregate& current) {
        if (current.is_template()
            || std::dynamic_pointer_cast<imported_aggregate>(current.shared_as<aggregate>())
            || !visited.insert(&current).second) {
            return;
        }

        bool needs_dtor = false;
        auto inspect_subobject = [&](const std::shared_ptr<aggregate>& subobject) {
            if (!subobject) return;
            finalize(*subobject);
            if (subobject->get_destructor()) needs_dtor = true;
        };
        for (const auto& base : current.get_bases()) {
            inspect_subobject(base.base);
        }
        for (const auto& base : current.get_all_virtual_base_structs()) {
            inspect_subobject(base);
        }
        for (const auto& [name, var] : current.variables()) {
            auto member = std::dynamic_pointer_cast<member_variable_definition>(var);
            if (!member || name.rfind("__", 0) == 0) continue;
            auto value_type = type::canonical(type::remove_const(member->get_type()));
            while (auto array = std::dynamic_pointer_cast<sized_array_type>(value_type)) {
                value_type = type::canonical(type::remove_const(array->get_subtype()));
            }
            if (value_type_needs_cleanup(value_type)) needs_dtor = true;
            // Recurse only into embedded values; owners need cleanup regardless
            // of their referent's destructor and may point back to this aggregate.
            if (auto member_type = std::dynamic_pointer_cast<struct_type>(value_type)) {
                if (auto member_aggregate = member_type->get_struct()) {
                    inspect_subobject(member_aggregate);
                } else if (auto un = find_union_by_struct_type(_unit.get_root_namespace(), member_type)) {
                    for (const auto* alternative : un->all_alternatives_ptrs()) {
                        if (auto alternative_type = std::dynamic_pointer_cast<struct_type>(
                                alternative->resolved_type)) {
                            if (auto alternative_aggregate = alternative_type->get_struct()) {
                                finalize(*alternative_aggregate);
                            }
                        }
                    }
                    if (un->has_nontrivial_destructor_alternative()) needs_dtor = true;
                }
            }
        }

        if (needs_dtor && !current.get_destructor()) {
            auto dtor = current.create_destructor();
            dtor->set_compiler_generated(true);
            dtor->create_this_parameter();
        }
    };
    finalize(agg);
}

void type_reference_resolver::resolve_instantiated_aggregate(aggregate& agg) {
    // Recursive field types may find the instance before its field map is built.
    if (_instantiation_layouts_in_progress.contains(&agg)) return;
    // Idempotency / recursion guard: each instantiated aggregate is resolved once.
    if (!_resolved_instantiations.insert(&agg).second) return;

    // Body-local specializations are created after the declaration pass. Run
    // its aggregate work before resolving bodies, including nested union
    // alternatives and synthesis of their containing aggregate's destructor.
    aggregate_type_resolver declarations(*this, _context, _unit);
    agg.accept(declarations);

    // Resolve instantiated base classes first, so this aggregate's own method
    // resolution and its base-constructor calls see fully-resolved base signatures
    // (return/param types, constructors). Without this, a transitively-instantiated
    // base that is never itself the direct instantiation target — e.g.
    // ConstIterator<int> as the base of a late Iterator<int> — keeps unresolved
    // signatures and its constructor never gets declared (error 0F031 at codegen).
    // Imported bases carry no cloned bodies and need no resolution here.
    for (auto& bs : agg.get_bases()) {
        if (!bs.base) continue;
        if (std::dynamic_pointer_cast<imported_aggregate>(bs.base)) continue;
        if (bs.base->is_instantiation()) {
            resolve_instantiated_aggregate(*bs.base);
        }
    }

    // Step 0: Resolve member variable types that contain unresolved template types.
    //         After template instantiation, member fields like `next : Node<T>*` may
    //         still carry unresolved inner types that need template instantiation.
    for (auto& [name, var] : agg.variables()) {
        if (name == "__parent__") continue;
        if (var && var->get_type() && !type::is_resolved(var->get_type())) {
            auto resolved = resolve_type_chain(var->get_type(), &agg);
            if (resolved && !type::contains_unresolved(resolved)) {
                var->set_type(resolved);
            }
        }
    }

    // Step 1: Resolve function parameter and return types that contain
    //         unresolved template types.  This is needed because the
    //         signature_resolver pre-pass only runs on namespaces, and the
    //         aggregate was created after that pass finished.
    auto resolve_fn_types = [&](function& fn) {
        // Skip member template definitions — their parameter and return types
        // still contain uninstantiated template parameters (e.g. R in accumulate<R>).
        if (fn.is_template()) return;
        // Resolve return type
        if (fn.get_return_type()) {
            auto resolved = resolve_type_chain(fn.get_return_type(), &agg);
            if (resolved && !type::contains_unresolved(resolved)) {
                fn.set_return_type(resolved);
            }
        }
        // Resolve parameter types
        for (auto& param : fn.parameters()) {
            if (param && param->get_type()) {
                auto resolved = resolve_type_chain(param->get_type(), &agg);
                if (resolved && !type::contains_unresolved(resolved)) {
                    param->set_type(resolved);
                }
            }
        }
    };

    auto resolve_agg_fn_types = [&](aggregate& a) {
        const auto children = a.get_children();
        for (const auto& child : children) {
            if (auto fn = std::dynamic_pointer_cast<function>(child)) {
                resolve_fn_types(*fn);
            }
        }
        const auto constructors = a.constructors();
        for (const auto& ctor : constructors) {
            if (ctor) resolve_fn_types(*ctor);
        }
        if (auto dtor = a.get_destructor()) {
            resolve_fn_types(*dtor);
        }
    };

    resolve_agg_fn_types(agg);

    // Also resolve function types in nested aggregates
    const auto children = agg.get_children();
    for (const auto& child : children) {
        if (auto nested = std::dynamic_pointer_cast<aggregate>(child)) {
            if (!nested->is_template()) resolve_agg_fn_types(*nested);
        }
    }

    // Instances need the memberwise copy the declaration pass gives ordinary aggregates:
    // member types are only classified once they are fully declared.
    synthesize_instantiated_memberwise_copy(agg);

    // Step 2: Visit the aggregate with type_reference_resolver to resolve
    //         method bodies and class-specific vtable types. While a generated copy is
    //         being planned only declarations are needed: bodies wait for the plan.
    if (_copy_plan_depth > 0) {
        auto instance = agg.shared_as<aggregate>();
        _deferred_plan_work.push_back([this, instance] { instance->accept(*this); });
        return;
    }
    agg.accept(*this);
}

std::shared_ptr<type> type_reference_resolver::resolve_inner_type(
    const std::shared_ptr<type>& inner,
    const element* scope_elem)
{
    if (type::is_resolved(inner)) return inner;

    // Peel a const wrapper around an otherwise-unresolved inner type
    // (e.g. `const Vector<int>` inside `const Vector<int>&`): resolve the
    // wrapped type first -- which may trigger template instantiation -- then
    // re-apply const to the resolved result. Without this, callers that pass
    // a reference/pointer/etc.'s subtype straight into resolve_inner_type
    // (as gen_variable_definition.cpp's Step 4 does) would see a const_type
    // that is neither already-resolved nor a plain unresolved_type, and fall
    // through to the unconditional _context->resolve_type(inner) call below,
    // which cannot instantiate templates and thus fails to resolve at all.
    if (auto const_inner = std::dynamic_pointer_cast<const_type>(inner)) {
        auto resolved_sub = resolve_inner_type(const_inner->get_subtype(), scope_elem);
        if (resolved_sub && !type::contains_unresolved(resolved_sub)) {
            return type::make_pinned_const(resolved_sub);
        }
        return nullptr;
    }

    if (auto unres_inner = std::dynamic_pointer_cast<unresolved_type>(inner)) {
        auto definition_namespace = unres_inner->get_definition_namespace();
        if (definition_namespace
            && (!scope_elem || scope_lookup::enclosing_namespace(*scope_elem) != definition_namespace)) {
            scope_elem = definition_namespace.get();
        }

        // ── Template instantiation path ─────────────────────────────────
        // If the unresolved type carries AST template arguments (e.g. Box<int>),
        // look up the template definition, convert the AST args to model-level
        // template_argument values, instantiate, and return the concrete type.
        if (unres_inner->has_template_args() && scope_elem) {
            auto resolved = try_instantiate_template_type(unres_inner, *scope_elem);
            if (resolved && (type::is_resolved(resolved) || std::dynamic_pointer_cast<struct_type>(resolved))) return resolved;
            return {};
        }

        std::shared_ptr<type> resolved;
        if (scope_elem) {
            resolved = resolve_type_by_name(unres_inner->type_id(), *scope_elem);
        }
        if ((!resolved || (!type::is_resolved(resolved) && !std::dynamic_pointer_cast<struct_type>(resolved)))
            && !unres_inner->get_definition_namespace()) {
            resolved = _context->from_string(unres_inner->type_id());
        }
        if ((!resolved || (!type::is_resolved(resolved) && !std::dynamic_pointer_cast<struct_type>(resolved)))
            && !unres_inner->get_definition_namespace()) {
            auto imported_agg = _unit.get_or_create_imported_aggregate(unres_inner->type_id(), _context);
            if (imported_agg && imported_agg->get_struct_type()) resolved = imported_agg->get_struct_type();
        }
        if ((!resolved || (!type::is_resolved(resolved) && !std::dynamic_pointer_cast<struct_type>(resolved)))
            && !unres_inner->get_definition_namespace()) {
            auto imported_en = _unit.get_or_create_imported_enum(unres_inner->type_id(), _context);
            if (imported_en && imported_en->get_enum_type()) resolved = imported_en->get_enum_type();
        }
        return resolved;
    }
    // Composite inner types must use the same lexical lookup as plain names.
    // In particular, an owner of an unsized array can contain a using-imported
    // alias that the context's unqualified type registry cannot resolve.
    return resolve_type_chain(inner, scope_elem);
}
std::shared_ptr<type> type_reference_resolver::strip_ref_array(const std::shared_ptr<type>& t) {
    if (auto ref = std::dynamic_pointer_cast<reference_type>(t)) {
        if (auto arr = std::dynamic_pointer_cast<array_type>(ref->get_subtype())) {
            if (!arr->is_sized()) return arr;
        }
    }
    return t;
}


/**
 * Visit a variable definition: resolve its type, process init expressions, and validate.
 *
 * Steps:
 *   1. Extract AST lexeme for error reporting.
 *   2. Phase 1: resolve the unresolved type (resolve_variable_type).
 *   3. Resolve init expressions via visitor.
 *   4. For callable_type: propagate return type from init symbol.
 *   5. Phase 2: dispatch to per-type-category validation.
 */
void type_reference_resolver::visit_variable_definition(variable_definition& var)
{
    // Step 1: Extract AST lexeme for error reporting
    // Extract AST lexeme for error reporting
    lex::opt_any_lexeme var_lexeme;
    if (auto* vs = dynamic_cast<variable_statement*>(&var)) {
        if (auto ast_vd = vs->get_ast_variable_decl()) var_lexeme = lex::any_lexeme{ast_vd->name};
    } else if (auto* var_elem = dynamic_cast<element*>(&var)) {
        if (auto ast_node = var_elem->get_ast_node()) {
            if (auto ast_vd = std::dynamic_pointer_cast<k::parse::ast::variable_decl>(ast_node))
                var_lexeme = lex::any_lexeme{ast_vd->name};
        }
    }

    // Step 2: Phase 1: resolve the unresolved type (resolve_variable_type)
    // Phase 1: resolve the unresolved type
    resolve_variable_type(var, var_lexeme);

    // Step 3: Resolve init expressions via visitor
    // Resolve init expressions if any
    auto init_expr_base = var.get_init_expr();
    if (init_expr_base) {
        _replacement_expr = nullptr;
        std::shared_ptr<type> expected = var.get_type();
        if (expected && !type::is_resolved(expected)) {
            expected = _context->resolve_type(expected);
        }
        target_scope scope(*this, expected, target_context_kind::VARIABLE_INIT);
        init_expr_base->accept(*this);
        if (_replacement_expr) {
            var.set_init_expr(_replacement_expr);
            init_expr_base = _replacement_expr;
            _replacement_expr = nullptr;
        }
    }

    // Step 4: nothing to infer for a callable type — the declared type is complete.
    // (A callable type is interned and shared by every declaration with the same
    //  signature, so it must never be mutated in place to adopt an initialiser's
    //  return type; the return type is part of the declaration syntax.)
    auto init_expr = std::dynamic_pointer_cast<constructor_invocation_expression>(init_expr_base);

    // Step 5: Phase 2: dispatch to per-type-category validation
    // Phase 2: validate init expression per type category
    // The initialiser is validated against the canonical (alias-free) type: the
    // declaration states the intended type immediately before the initialiser, so
    // no explicit cast is required there even for a strong alias.
    auto var_type = type::canonical(var.get_type());
    var_init_context ctx{var, var_lexeme, var_type, init_expr_base, init_expr};

    if (type::is_primitive(var_type)) {
        validate_primitive_variable(ctx);
    } else if (type::is_enum(var_type)) {
        validate_primitive_variable(ctx);
    } else if (std::dynamic_pointer_cast<struct_type>(var_type)) {
        validate_struct_variable(ctx);
    } else if (type::is_reference(var_type)) {
        validate_reference_variable(ctx);
    } else if (type::is_pointer(var_type)) {
        validate_pointer_variable(ctx);
    } else if (type::is_link(var_type)) {
        validate_link_variable(ctx);
    } else if (type::is_view(var_type)) {
        validate_view_variable(ctx);
    } else if (type::is_owner(var_type)) {
        validate_owner_variable(ctx);
    } else if (type::is_sized_array(var_type)) {
        validate_sized_array_variable(ctx);
    } else if (auto ct = std::dynamic_pointer_cast<callable_type>(type::remove_const(var_type))) {
        if (ct->is_prototype()) {
            throw_error(static_cast<unsigned int>(k::diag::callable_diag::ERR_CALLABLE_PROTOTYPE_NOT_INSTANTIABLE),
                var_lexeme,
                "A bare callable prototype '{}' denotes a signature, not a value type; "
                "add an addresser ('*', '?', '+' or '&') to declare a variable",
                {var_type->to_string()});
        }
        if (!ct->is_nullable() && !ctx.has_single_init_arg()) {
            throw_error(static_cast<unsigned int>(k::diag::callable_model_diag::ERR_CALLABLE_NONNULL_UNINITIALIZED),
                var_lexeme,
                "A non-null callable of type '{}' must be explicitly initialised",
                {var_type->to_string()});
        }
        // The model builder wraps an initialiser in a constructor_invocation_expression
        // for value types but stores it directly for indirection types, and it decides
        // on the *unresolved* declared type. A callable declared through an alias
        // (`a : F*` with `alias F : (int):int;`) still looked like a pointer there and
        // took the direct-store path. Normalise it back to a constructor invocation:
        // code generation emits the initialising store only from that node.
        if (!ctx.init_expr && ctx.init_expr_base) {
            std::shared_ptr<variable_definition> var_sp;
            if (auto* var_elem = dynamic_cast<element*>(&var)) {
                var_sp = std::dynamic_pointer_cast<variable_definition>(var_elem->shared_as<element>());
            }
            if (var_sp) {
                auto ctor = constructor_invocation_expression::make_shared(var_sp, {ctx.init_expr_base});
                var.set_init_expr(ctor);
                ctx.init_expr = ctor;
                ctx.init_expr_base = ctor;
            }
        }
        // Adapt the initialiser to the declared callable type: this is where a
        // function designation (`fn`, `obj.method`, a functor…) is rewritten into a
        // callable_bind_expression against the destination prototype.
        if (auto init_arg = ctx.get_single_init_arg()) {
            auto adapted = adapt_type(init_arg, ct);
            if (!adapted) {
                // Without this check an aggregate (or any other non-callable value)
                // silently kept its own representation and was later read back as a
                // `{ fn, ctx }` pair — a silent miscompilation.
                throw_error(static_cast<unsigned int>(k::diag::callable_diag::ERR_CALLABLE_INCOMPATIBLE_SIGNATURE),
                    var_lexeme,
                    "An initialiser of type '{}' cannot be bound to the callable type '{}'",
                    {init_arg->get_type() ? init_arg->get_type()->to_string() : "?",
                     var_type->to_string()});
            }
            if (adapted != init_arg) {
                ctx.assign_single_init_arg(adapted);
            }
        }
    } else {
        // Unsupported construction for other types for now
        // TODO Support construction for other types (array, etc.)
    }

    // Propagate constant value if variable is declared const
    if (var.is_const()) {
        auto init_expr = var.get_init_expr();
        if (init_expr) {
            std::optional<constant_value> const_val;
            if (init_expr->is_constant()) {
                const_val = init_expr->get_constant_value();
            } else if (auto ctor_inv = std::dynamic_pointer_cast<constructor_invocation_expression>(init_expr)) {
                if (ctor_inv->size() == 1 && ctor_inv->argument(0) && ctor_inv->argument(0)->is_constant()) {
                    const_val = ctor_inv->argument(0)->get_constant_value();
                    ctor_inv->set_constant_value(*const_val);
                } else if (ctor_inv->empty()) {
                    const_val = constant_evaluator::default_value_for_type(var.get_type());
                    if (const_val) ctor_inv->set_constant_value(*const_val);
                }
            }

            if (const_val && const_val->is_valid()) {
                auto cast_val = constant_evaluator::cast_to_type(*const_val, var.get_type());
                if (cast_val) {
                    var.set_constant_value(*cast_val);
                } else {
                    var.set_constant_value(*const_val);
                }
            }
        }
    }
}

/**
 * Compare two array types allowing const-widening on elements, and/or a
 * sized→unsized widening on the source side. Returns true when:
 *   - src_nc == tgt_nc (identity), or
 *   - both are unsized array types whose element types match after
 *     stripping const (e.g. array<char> matches array<const<char>>), or
 *   - src is a *sized* array T[N] and tgt is an *unsized* array T[] with the
 *     same element type after stripping const (sized→unsized widening; both
 *     share the same { count, data[] } heap/opaque-pointer representation).
 * The caller is responsible for ensuring the conversion direction is safe:
 * this helper only ever widens (source non-const → target const, or source
 * sized → target unsized); it never narrows in the reverse direction.
 */
bool type_reference_resolver::types_match_array_const_compatible(
        const std::shared_ptr<type>& src_nc,
        const std::shared_ptr<type>& tgt_nc) {
    if (src_nc == tgt_nc) return true;
    auto src_arr = std::dynamic_pointer_cast<array_type>(src_nc);
    auto tgt_arr = std::dynamic_pointer_cast<array_type>(tgt_nc);
    if (src_arr && tgt_arr && !tgt_arr->is_sized()) {
        auto src_elem = type::remove_const(src_arr->get_subtype());
        auto tgt_elem = type::remove_const(tgt_arr->get_subtype());
        return src_elem == tgt_elem;
    }
    return false;
}

type_reference_resolver::fixed_array_reference_match
type_reference_resolver::match_fixed_array_reference(
        const std::shared_ptr<type>& src_sub,
        const std::shared_ptr<type>& tgt_sub) {
    auto src = std::dynamic_pointer_cast<sized_array_type>(type::remove_const(src_sub));
    auto tgt = std::dynamic_pointer_cast<sized_array_type>(type::remove_const(tgt_sub));
    if (!src || !tgt) return fixed_array_reference_match::not_applicable;

    auto src_elem = src->get_subtype();
    auto tgt_elem = tgt->get_subtype();
    if (src->get_size() != tgt->get_size()
        || !type::are_equal(type::remove_const(src_elem), type::remove_const(tgt_elem))) {
        return fixed_array_reference_match::incompatible;
    }

    // Array const qualifies the element slot, not the referent of an addresser.
    const bool src_readonly = type::is_const(src_sub) || type::is_const(src_elem);
    const bool tgt_readonly = type::is_const(tgt_sub) || type::is_const(tgt_elem);
    if (src_readonly && !tgt_readonly) return fixed_array_reference_match::incompatible;
    return src_readonly == tgt_readonly
        ? fixed_array_reference_match::exact
        : fixed_array_reference_match::widening;
}

type_reference_resolver::cast_weight
/**
 * Compute the cost (weight) of an implicit conversion from expr's type to the target type.
 *
 * Returns a cast_weight value (NONE, REF_CONV, WIDENING, NARROWING, CONSTRUCT, IMPOSSIBLE).
 *
 * Steps:
 *   1. Function reference type cases.
 *   2. Pointer/link/view/owner/drain cases: same-kind, cross-kind, ref borrow, struct upcast.
 *   3. ref<owner/ptr/lnk/view/drain> unwrapping.
 *   4. Double reference: unwrap one level.
 *   5. Reference cases: const widening, struct upcast, value load, primitive cast.
 *   6. Null → pointer/link/view/owner.
 *   7. Enum, struct, primitive conversions.
 */
type_reference_resolver::compute_cast_weight(const std::shared_ptr<expression>& expr, const std::shared_ptr<k::model::type>& tgt) {
    // Template instantiations can be semantically complete before their LLVM
    // layout is materialized. Score them by the same criterion as adapt_type.
    const auto type_is_usable = [](const std::shared_ptr<type>& t) {
        return t && (type::is_resolved(t) || !type::contains_unresolved(t));
    };
    if (!expr || !type_is_usable(tgt) || !type_is_usable(expr->get_type())) {
        return CAST_IMPOSSIBLE;
    }
    if (is_struct_owner_upcast(expr->get_type(), tgt)) return CAST_IMPOSSIBLE;

    // Aliases (soft and strong) are nominal only: conversion weight is always
    // computed on the real underlying types. The nominal distinction of a
    // strong alias is enforced separately by check_strong_alias_conversion().
    {
        auto canon_tgt = type::canonical(tgt);
        auto canon_src = type::canonical(expr->get_type());
        if (canon_tgt != tgt || canon_src != expr->get_type()) {
            auto stripped = cast_expression::make_shared(expr->clone(), canon_src);
            stripped->set_type(canon_src);
            return compute_cast_weight(stripped, canon_tgt);
        }
    }

    auto type_src = expr->get_type();

    // Step 0: an unprefixed string literal can adopt an `unsigned byte` /
    // `unsigned short` element type from context (committed in adapt_type by
    // cloning). Treat such a target as a viable conversion here so overload
    // resolution does not reject it.
    if (auto ve = std::dynamic_pointer_cast<value_expression>(expr)) {
        if (ve->is_literal() && std::holds_alternative<lex::string>(ve->any_literal())
            && ve->any_literal().get<lex::string>().enc == lex::literal_encoding::unspecified) {
            auto t = type::remove_const(tgt);
            if (auto ref = std::dynamic_pointer_cast<reference_type>(t)) {
                t = type::remove_const(ref->get_subtype());
            }
            if (auto arr = std::dynamic_pointer_cast<array_type>(t)) {
                auto elem = type::remove_const(arr->get_subtype());
                if (auto prim = std::dynamic_pointer_cast<primitive_type>(elem)) {
                    if (prim->get_type() == primitive_type::UNSIGNED_BYTE
                        || prim->get_type() == primitive_type::UNSIGNED_SHORT) {
                        // Worse than the native char[] match so an unprefixed
                        // literal still prefers char[] when several array
                        // overloads are viable; only chosen when char[] is not.
                        return CAST_NARROWING;
                    }
                }
            }
        }
    }

    // Strip const from both sides: const T and T are interchangeable for value conversions.
    // Const-checking for assignment targets is done separately in visit_assignation_expression.
    auto tgt_nc = type::remove_const(tgt);

    // Step 1: Function reference type cases
    // ── Function reference type cases ─────────────────────────────────────────
    // A reference to an owned callable is loaded with ownership transfer; it is
    // not a borrowed callable. Binding a function symbol creates a fresh value.
    auto callable_source = expr;
    while (callable_source) {
        if (auto cast = std::dynamic_pointer_cast<cast_expression>(callable_source)) {
            callable_source = cast->sub_expr();
        } else if (auto load = std::dynamic_pointer_cast<load_value_expression>(callable_source)) {
            callable_source = load->sub_expr();
        } else {
            break;
        }
    }
    auto callable_symbol = std::dynamic_pointer_cast<symbol_expression>(callable_source);
    const bool binds_function = callable_symbol && callable_symbol->is_function();
    const bool fresh_lambda = std::dynamic_pointer_cast<lambda_expression>(callable_source) != nullptr;
    auto check_callable_match = [&](const std::shared_ptr<callable_type>& src_ct,
                                    const std::shared_ptr<callable_type>& tgt_ct) -> cast_weight {
        if (!src_ct || !tgt_ct) return CAST_IMPOSSIBLE;
        if (type::are_equal(src_ct, tgt_ct)) return CAST_NONE;
        auto compat = binds_function || fresh_lambda
            ? callable_signature_compatible(*src_ct, *tgt_ct)
            : callable_conversion_compatible(*src_ct, *tgt_ct);
        if (compat.ok()) return CAST_WIDENING;
        if (!compat.ownership_violation && !src_ct->get_return_type()) {
            if (std::dynamic_pointer_cast<lambda_expression>(callable_source)) {
                callable_signature_view src_view = callable_signature_view::of(*src_ct);
                src_view.return_type = tgt_ct->get_return_type();
                auto lcompat = callable_signature_compatible(src_view, callable_signature_view::of(*tgt_ct));
                if (lcompat.ok()) return CAST_WIDENING;
            }
        }
        return CAST_IMPOSSIBLE;
    };

    if (auto tgt_frt = std::dynamic_pointer_cast<callable_type>(tgt_nc)) {
        if (type::is_null(type_src) && !tgt_frt->is_unbound_member() && tgt_frt->is_nullable()) {
            return CAST_WIDENING;
        }
        if (auto src_frt = std::dynamic_pointer_cast<callable_type>(type::remove_const(type_src))) {
            return check_callable_match(src_frt, tgt_frt);
        }
        if (type::is_reference(type_src)) {
            auto src_inner = type::remove_const(std::dynamic_pointer_cast<reference_type>(type_src)->get_subtype());
            if (auto src_frt = std::dynamic_pointer_cast<callable_type>(src_inner)) {
                auto w = check_callable_match(src_frt, tgt_frt);
                if (w == CAST_NONE) return CAST_REF_CONV;
                return w;
            }
        }
        return CAST_IMPOSSIBLE;
    }
    // ref<frt> → ref<frt>: pass through.
    if (type::is_reference(tgt_nc)) {
        auto tgt_sub_nc = type::remove_const(std::dynamic_pointer_cast<reference_type>(tgt_nc)->get_subtype());
        if (auto tgt_frt = std::dynamic_pointer_cast<callable_type>(tgt_sub_nc)) {
            if (type_src == tgt_nc || type_src == tgt) return CAST_NONE;
            if (type::is_reference(type_src)) {
                auto src_sub = type::remove_const(std::dynamic_pointer_cast<reference_type>(type_src)->get_subtype());
                if (auto src_frt = std::dynamic_pointer_cast<callable_type>(src_sub)) {
                    return check_callable_match(src_frt, tgt_frt);
                }
            }
            if (auto src_frt = std::dynamic_pointer_cast<callable_type>(type::remove_const(type_src))) {
                auto w = check_callable_match(src_frt, tgt_frt);
                if (w == CAST_NONE) return CAST_WIDENING;
                return w;
            }
            return CAST_IMPOSSIBLE;
        }
    }
    // ── End function reference type cases ─────────────────────────────────────

    // --- Enumeration identity -------------------------------------------------
    // Two unrelated enumerations are never implicitly convertible into each other,
    // even though they share the same underlying integer representation. Without this
    // rule, overload resolution scores f(EnumA) and f(EnumB) identically for an EnumB
    // argument and silently selects the first candidate. Derivation (enum B : A) stays
    // allowed in the derived → base direction.
    {
        const auto peel_enum = [](std::shared_ptr<type> t) -> std::shared_ptr<enum_type> {
            t = type::remove_const(t);
            if (type::is_reference(t)) t = type::remove_const(t->get_subtype());
            return std::dynamic_pointer_cast<enum_type>(t);
        };
        auto src_enum = peel_enum(type_src);
        auto tgt_enum = peel_enum(tgt_nc);
        if (src_enum && tgt_enum && src_enum != tgt_enum) {
            auto src_en = src_enum->get_enumeration();
            auto tgt_en = tgt_enum->get_enumeration();
            const auto derives_from = [](std::shared_ptr<enumeration> derived,
                                         const std::shared_ptr<enumeration>& base) {
                for (auto e = std::move(derived); e; e = e->get_base()) {
                    if (e == base) return true;
                }
                return false;
            };
            const bool related = src_en && tgt_en
                && (src_en == tgt_en || derives_from(src_en, tgt_en));
            if (!related) {
                return CAST_IMPOSSIBLE;
            }
        }
    }

    // --- Null literal → any nullable indirection: always valid ─────────────
    if (type::is_null(type_src)) {
        if (type::is_pointer(tgt_nc) || type::is_view(tgt_nc) ||
            type::is_link(tgt_nc) || type::is_owner(tgt_nc)) {
            return CAST_WIDENING;
        }
    }

    // --- Pointer cases ---
    if (type::is_pointer(type_src)) {
        if (type::is_pointer(tgt_nc) || type::is_link(tgt_nc)) {
            // For pointer weight, compare after stripping const on pointed types (widening const allowed).
            auto src_sub = type_src->get_subtype();
            auto tgt_sub = tgt_nc->get_subtype();
            auto src_sub_nc = type::remove_const(src_sub);
            auto tgt_sub_nc = type::remove_const(tgt_sub);
            if (same_conversion_type(src_sub_nc, tgt_sub_nc)) {
                // const T* <- T*: allowed (widening), T* <- const T*: forbidden
                if (type::is_const(src_sub) && !type::is_const(tgt_sub)) return CAST_IMPOSSIBLE;
                return (type_src == tgt) ? CAST_NONE : CAST_WIDENING;
            }
            // Struct upcast: ptr<Derived> → ptr<Base> or ptr<Derived> → lnk<Base>.
            // The same-kind upcast ranks above the cross-kind one, so that overloads on
            // 'Base*' and 'Base+' stay distinguishable.
            auto src_st_type = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
            auto tgt_st_type = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st_type && tgt_st_type) {
                auto src_st = src_st_type->get_struct();
                auto tgt_st = tgt_st_type->get_struct();
                if (src_st && tgt_st && src_st->is_derived_from(tgt_st)) {
                    return type::is_pointer(tgt_nc) ? CAST_REF_CONV : CAST_WIDENING;
                }
            }
            // Generic erasure: ptr<Concrete> ↔ ptr<byte*> or ptr<byte*> ↔ ptr<Concrete>
            {
                auto is_generic_opaque_sub = [](const std::shared_ptr<k::model::type>& sub) -> bool {
                    return type::is_erased_param(sub);
                };
                if ((src_st_type && is_generic_opaque_sub(tgt_sub_nc)) ||
                    (tgt_st_type && is_generic_opaque_sub(src_sub_nc)) ||
                    (is_generic_opaque_sub(src_sub_nc) && is_generic_opaque_sub(tgt_sub_nc))) {
                    return CAST_WIDENING;
                }
            }
            return CAST_IMPOSSIBLE;
        }
        // ptr<T> → ref<T>: borrow pointer target as reference (same LLVM representation)
        if (type::is_reference(tgt_nc)) {
            auto tgt_sub_nc = type::remove_const(std::dynamic_pointer_cast<reference_type>(tgt_nc)->get_subtype());
            auto src_sub_nc = type::remove_const(type_src->get_subtype());
            if (same_conversion_type(src_sub_nc, tgt_sub_nc) || types_match_array_const_compatible(src_sub_nc, tgt_sub_nc))
                return CAST_WIDENING;
        }
        return CAST_IMPOSSIBLE;
    }

    // --- Link cases ---
    if (type::is_link(type_src)) {
        if (type::is_link(tgt_nc) || type::is_pointer(tgt_nc)) {
            auto src_sub = type_src->get_subtype();
            auto tgt_sub = tgt_nc->get_subtype();
            auto src_sub_nc = type::remove_const(src_sub);
            auto tgt_sub_nc = type::remove_const(tgt_sub);
            if (same_conversion_type(src_sub_nc, tgt_sub_nc)) {
                if (type::is_const(src_sub) && !type::is_const(tgt_sub)) return CAST_IMPOSSIBLE;
                return (type_src == tgt) ? CAST_NONE : CAST_WIDENING;
            }
            // Struct upcast: lnk<Derived> → lnk<Base> (same kind, preferred) or
            // lnk<Derived> → ptr<Base> (cross kind).
            auto src_st_type = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
            auto tgt_st_type = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st_type && tgt_st_type) {
                auto src_st = src_st_type->get_struct();
                auto tgt_st = tgt_st_type->get_struct();
                if (src_st && tgt_st && src_st->is_derived_from(tgt_st)) {
                    return type::is_link(tgt_nc) ? CAST_REF_CONV : CAST_WIDENING;
                }
            }
            // Generic erasure: lnk<Concrete> ↔ ptr<erased> (e.g. '&d' passed to a 'T*' parameter)
            if ((src_st_type && type::is_erased_param(tgt_sub_nc)) ||
                (tgt_st_type && type::is_erased_param(src_sub_nc)) ||
                (type::is_erased_param(src_sub_nc) && type::is_erased_param(tgt_sub_nc))) {
                return CAST_WIDENING;
            }
            return CAST_IMPOSSIBLE;
        }
        // lnk<T> → ref<T>: borrow link target as reference
        if (type::is_reference(tgt_nc)) {
            auto tgt_sub_nc = type::remove_const(std::dynamic_pointer_cast<reference_type>(tgt_nc)->get_subtype());
            auto src_sub_nc = type::remove_const(type_src->get_subtype());
            if (same_conversion_type(src_sub_nc, tgt_sub_nc) ||
                types_match_array_const_compatible(src_sub_nc, tgt_sub_nc))
                return CAST_WIDENING;
        }
        return CAST_IMPOSSIBLE;
    }

    // --- Pinned cases ---
    if (type::is_view(type_src)) {
        if (type::is_view(tgt_nc) || type::is_pointer(tgt_nc)) {
            auto src_sub = type_src->get_subtype();
            auto tgt_sub = tgt_nc->get_subtype();
            auto src_sub_nc = type::remove_const(src_sub);
            auto tgt_sub_nc = type::remove_const(tgt_sub);
            if (same_conversion_type(src_sub_nc, tgt_sub_nc)) {
                if (type::is_const(src_sub) && !type::is_const(tgt_sub)) return CAST_IMPOSSIBLE;
                return (type_src == tgt) ? CAST_NONE : CAST_WIDENING;
            }
            // Struct upcast: view<Derived> → view<Base> (same kind, preferred) or
            // view<Derived> → ptr<Base> (cross kind).
            auto src_st_type = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
            auto tgt_st_type = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st_type && tgt_st_type) {
                auto src_st = src_st_type->get_struct();
                auto tgt_st = tgt_st_type->get_struct();
                if (src_st && tgt_st && src_st->is_derived_from(tgt_st)) {
                    return type::is_view(tgt_nc) ? CAST_REF_CONV : CAST_WIDENING;
                }
            }
            // Generic erasure: view<Concrete> ↔ view/ptr<erased>
            if ((src_st_type && type::is_erased_param(tgt_sub_nc)) ||
                (tgt_st_type && type::is_erased_param(src_sub_nc)) ||
                (type::is_erased_param(src_sub_nc) && type::is_erased_param(tgt_sub_nc))) {
                return CAST_WIDENING;
            }
            return CAST_IMPOSSIBLE;
        }
        // view<T> → ref<T>: borrow view target as reference
        if (type::is_reference(tgt_nc)) {
            auto tgt_sub_nc = type::remove_const(std::dynamic_pointer_cast<reference_type>(tgt_nc)->get_subtype());
            auto src_sub_nc = type::remove_const(type_src->get_subtype());
            if (same_conversion_type(src_sub_nc, tgt_sub_nc) || types_match_array_const_compatible(src_sub_nc, tgt_sub_nc))
                return CAST_WIDENING;
        }
        return CAST_IMPOSSIBLE;
    }

    // Step 2: Pointer/link/view/owner/drain cases: same-kind, cross-kind, ref borrow, struct upcast
    // --- Owner cases ---
    // owner<T> → owner<T>  : move (CAST_NONE)
    // owner<T> → owner<Base>: implicit upcast-move (CAST_REF_CONV)
    // owner<T> → ptr<T>    : borrow/observer view (CAST_WIDENING, no ownership transfer)
    if (type::is_owner(type_src)) {
        auto src_sub = type_src->get_subtype();
        auto src_sub_nc = type::remove_const(src_sub);
        if (type::is_owner(tgt_nc)) {
            auto tgt_sub = tgt_nc->get_subtype();
            auto tgt_sub_nc = type::remove_const(tgt_sub);
            if (same_conversion_type(src_sub_nc, tgt_sub_nc)) {
                return (type_src == tgt) ? CAST_NONE : CAST_WIDENING;
            }
            // Upcast: owner<Derived> → owner<Base>
            auto src_st = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
            auto tgt_st = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct() &&
                src_st->get_struct()->is_derived_from(tgt_st->get_struct())) {
                return CAST_REF_CONV;
            }
            // Generic erasure: owner<Concrete> ↔ owner<byte*>
            {
                auto is_generic_opaque_sub = [](const std::shared_ptr<k::model::type>& sub) -> bool {
                    return type::is_erased_param(sub);
                };
                if ((std::dynamic_pointer_cast<struct_type>(src_sub_nc) && is_generic_opaque_sub(tgt_sub_nc)) ||
                    (is_generic_opaque_sub(src_sub_nc) && std::dynamic_pointer_cast<struct_type>(tgt_sub_nc))) {
                    return CAST_WIDENING;
                }
            }
            return CAST_IMPOSSIBLE;
        }
        if (type::is_pointer(tgt_nc)) {
            // owner<T> as an observer pointer: address is borrowed, no ownership change
            auto tgt_sub = tgt_nc->get_subtype();
            auto tgt_sub_nc = type::remove_const(tgt_sub);
            // Owner borrow ranking: exact referent (1), then base link/view (2),
            // then base pointer (3). The same tiers apply to a 'ref<owner>' argument.
            if (same_conversion_type(src_sub_nc, tgt_sub_nc) || types_match_array_const_compatible(src_sub_nc, tgt_sub_nc)) {
                return CAST_REF_CONV;
            }
            // Upcast observer: owner<Derived> → ptr<Base>, ranked after 'Base+' / 'Base?'.
            auto src_st = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
            auto tgt_st = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct() &&
                src_st->get_struct()->is_derived_from(tgt_st->get_struct())) {
                return CAST_NARROWING;
            }
            return CAST_IMPOSSIBLE;
        }
        // owner<T> → lnk<T> / view<T>: borrow as link or view
        if (type::is_link(tgt_nc) || type::is_view(tgt_nc)) {
            auto tgt_sub = tgt_nc->get_subtype();
            auto tgt_sub_nc = type::remove_const(tgt_sub);
            if (same_conversion_type(src_sub_nc, tgt_sub_nc) || types_match_array_const_compatible(src_sub_nc, tgt_sub_nc))
                return CAST_REF_CONV;
            // Upcast observer: owner<Derived> → lnk/view<Base>, never dropping const
            // from the referent. Ranks above the base pointer borrow.
            if (is_static_base_borrow(src_sub, tgt_sub)) return CAST_WIDENING;
        }
        // owner<T> → ref<T>: borrow owned object as reference
        if (type::is_reference(tgt_nc)) {
            auto tgt_sub = std::dynamic_pointer_cast<reference_type>(tgt_nc)->get_subtype();
            auto tgt_sub_nc = type::remove_const(tgt_sub);
            if (same_conversion_type(src_sub_nc, tgt_sub_nc) || types_match_array_const_compatible(src_sub_nc, tgt_sub_nc))
                return CAST_WIDENING;
            // Borrowing upcast: owner<Derived> → ref<Base>; ownership stays in the source
            auto src_st = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
            auto tgt_st = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct() &&
                src_st->get_struct()->is_derived_from(tgt_st->get_struct())) {
                if (type::is_const(src_sub) && !type::is_const(tgt_sub)) return CAST_IMPOSSIBLE;
                // Ranks below every same-type match and below observer upcasts
                // (Base+/Base? = 1, Base* = 2); the value only orders candidates.
                return CAST_NARROWING;
            }
        }
        return CAST_IMPOSSIBLE;
    }

    // --- Drain cases ---
    // drain<T> behaves like a reference for conversion purposes, except that
    // a reference is NOT implicitly convertible to a drain (explicit # required).
    if (type::is_drain(type_src)) {
        auto drn = std::dynamic_pointer_cast<drain_type>(type_src);
        auto src_sub = drn->get_drained_type();
        auto src_sub_nc = type::remove_const(src_sub);

        // drain<T> → drain<T>: identity
        if (type::is_drain(tgt_nc)) {
            auto tgt_sub_nc = type::remove_const(tgt_nc->get_subtype());
            if (same_conversion_type(src_sub_nc, tgt_sub_nc)) return CAST_NONE;
            // Struct upcast: drain<Derived> → drain<Base>
            auto src_st = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
            auto tgt_st = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct() &&
                src_st->get_struct()->is_derived_from(tgt_st->get_struct())) {
                return CAST_REF_CONV;
            }
            return CAST_IMPOSSIBLE;
        }
        // drain<T> → ref<T>: implicit (drain can always be used as a reference)
        if (type::is_reference(tgt_nc)) {
            auto tgt_sub = std::dynamic_pointer_cast<reference_type>(tgt_nc)->get_subtype();
            auto tgt_sub_nc = type::remove_const(tgt_sub);
            if (same_conversion_type(src_sub_nc, tgt_sub_nc)) {
                if (type::is_const(src_sub) && !type::is_const(tgt_sub)) return CAST_IMPOSSIBLE;
                return type::is_const(tgt_sub) && !type::is_const(src_sub) ? CAST_WIDENING : CAST_REF_CONV;
            }
            if (types_match_array_const_compatible(src_sub_nc, tgt_sub_nc)) return CAST_REF_CONV;
            // Struct upcast: drain<Derived> → ref<Base>
            auto src_st = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
            auto tgt_st = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct() &&
                src_st->get_struct()->is_derived_from(tgt_st->get_struct())) {
                return CAST_REF_CONV;
            }
            return CAST_IMPOSSIBLE;
        }
        // drain<T> → link<T>: implicit borrow
        if (type::is_link(tgt_nc)) {
            auto tgt_sub_nc = type::remove_const(tgt_nc->get_subtype());
            if (src_sub_nc == tgt_sub_nc) return CAST_REF_CONV;
            return CAST_IMPOSSIBLE;
        }
        // drain<T> → view<T> / ptr<T>: implicit borrow
        if (type::is_view(tgt_nc) || type::is_pointer(tgt_nc)) {
            auto tgt_sub_nc = type::remove_const(tgt_nc->get_subtype());
            if (src_sub_nc == tgt_sub_nc) return CAST_REF_CONV;
            return CAST_IMPOSSIBLE;
        }
        // drain<T> → value T: load through drain (like ref → value)
        if (same_conversion_type(src_sub_nc, tgt_nc)) return CAST_REF_CONV;

        // drain<T> → different primitive: load + cast
        auto prim_sub = std::dynamic_pointer_cast<primitive_type>(src_sub_nc);
        auto prim_tgt_d = std::dynamic_pointer_cast<primitive_type>(tgt_nc);
        if (prim_sub && prim_tgt_d) {
            if (*prim_sub == *prim_tgt_d) return CAST_REF_CONV;
            if (prim_sub->is_integer() && prim_tgt_d->is_integer() &&
                prim_sub->is_unsigned() == prim_tgt_d->is_unsigned() &&
                prim_tgt_d->type_size() >= prim_sub->type_size()) {
                return CAST_WIDENING;
            }
            if (prim_sub->is_float() && prim_tgt_d->is_float() &&
                prim_tgt_d->type_size() >= prim_sub->type_size()) {
                return CAST_WIDENING;
            }
            return CAST_NARROWING;
        }

        return CAST_IMPOSSIBLE;
    }

    // Step 3: ref<owner/ptr/lnk/view/drain> unwrapping
    // ref<owner<T>> → ptr<T>: load owner and borrow as pointer
    // Also handles ref<const<owner<T>>> (const class member) → ptr<T>
    if (type::is_reference(type_src) && !type::is_double_reference(type_src)) {
        auto ref_src = std::dynamic_pointer_cast<reference_type>(type_src);
        auto inner = ref_src->get_subtype();
        auto inner_nc = type::remove_const(inner);
        if (type::is_owner(inner_nc)) {
            auto own_sub = inner_nc->get_subtype();
            auto own_sub_nc = type::remove_const(own_sub);
            if (type::is_pointer(tgt_nc)) {
                auto tgt_sub_nc = type::remove_const(tgt_nc->get_subtype());
                if (same_conversion_type(own_sub_nc, tgt_sub_nc) ||
                    types_match_array_const_compatible(own_sub_nc, tgt_sub_nc))
                    return CAST_REF_CONV;
                // Base pointer borrow ranks after the base link/view borrow.
                auto src_st = std::dynamic_pointer_cast<struct_type>(own_sub_nc);
                auto tgt_st = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
                if (src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct() &&
                    src_st->get_struct()->is_derived_from(tgt_st->get_struct())) {
                    return CAST_NARROWING;
                }
            }
            if (type::is_owner(tgt_nc)) {
                // Move from ref<owner>: allowed (load the owner, move it)
                auto tgt_sub_nc = type::remove_const(tgt_nc->get_subtype());
                if (own_sub_nc == tgt_sub_nc) return CAST_REF_CONV;
                // Generic erasure: ref<owner<Concrete>> → owner<byte*>
                {
                    auto is_generic_opaque_sub = [](const std::shared_ptr<k::model::type>& sub) -> bool {
                        return type::is_erased_param(sub);
                    };
                    if (std::dynamic_pointer_cast<struct_type>(own_sub_nc) && is_generic_opaque_sub(tgt_sub_nc))
                        return CAST_WIDENING;
                }
            }
            // ref<owner<T>> → lnk<T> / view<T>: load owner, borrow as link or view
            if (type::is_link(tgt_nc) || type::is_view(tgt_nc)) {
                auto tgt_sub = tgt_nc->get_subtype();
                auto tgt_sub_nc = type::remove_const(tgt_sub);
                if (same_conversion_type(own_sub_nc, tgt_sub_nc) ||
                    types_match_array_const_compatible(own_sub_nc, tgt_sub_nc))
                    return CAST_REF_CONV;
                // Upcast observer: ref<owner<Derived>> → lnk/view<Base>, never dropping
                // const from the referent. Ranks above the base pointer borrow.
                if (is_static_base_borrow(own_sub, tgt_sub)) return CAST_WIDENING;
            }
            // ref<owner<T>> → ref<T>: load owner pointer value, borrow as reference
            if (type::is_reference(tgt_nc)) {
                auto tgt_sub = std::dynamic_pointer_cast<reference_type>(tgt_nc)->get_subtype();
                auto tgt_sub_nc = type::remove_const(tgt_sub);
                if (same_conversion_type(own_sub_nc, tgt_sub_nc) ||
                    types_match_array_const_compatible(own_sub_nc, tgt_sub_nc))
                    return CAST_REF_CONV;
                // Borrowing upcast: ref<owner<Derived>> → ref<Base>; the owner slot is untouched
                auto src_st = std::dynamic_pointer_cast<struct_type>(own_sub_nc);
                auto tgt_st = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
                if (src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct() &&
                    src_st->get_struct()->is_derived_from(tgt_st->get_struct())) {
                    if (type::is_const(inner_nc->get_subtype()) && !type::is_const(tgt_sub)) return CAST_IMPOSSIBLE;
                    return CAST_NARROWING; // below same-type (1) and observer upcasts (1..2)
                }
            }
        }
    }

    // --- ref<ptr/lnk/pin> → ptr/lnk/pin: unwrap the ref and delegate ─────────
    // Allows passing a ref<ptr<Derived>> where a ptr<Base> is expected, for example.
    if (type::is_reference(type_src) && !type::is_double_reference(type_src)) {
        auto ref_src = std::dynamic_pointer_cast<reference_type>(type_src);
        auto inner = ref_src->get_subtype();
        auto inner_value = type::remove_const(inner);
        if (type::is_pointer(inner_value) || type::is_link(inner_value) || type::is_view(inner_value)) {
            if (type::is_pointer(tgt_nc) || type::is_link(tgt_nc) || type::is_view(tgt_nc)) {
                auto src_sub = inner_value->get_subtype();
                auto tgt_sub = tgt_nc->get_subtype();
                if (type::is_const(inner)) {
                    // A frozen observer slot may be loaded, but must retain pointee const
                    // and use only conversions supported by the observer value adapter.
                    if (type::is_const(src_sub) && !type::is_const(tgt_sub)) return CAST_IMPOSSIBLE;
                    if ((type::is_pointer(inner_value) && type::is_view(tgt_nc)) ||
                        (type::is_view(inner_value) && type::is_link(tgt_nc))) return CAST_IMPOSSIBLE;
                }
                auto src_sub_nc = type::remove_const(src_sub);
                auto tgt_sub_nc = type::remove_const(tgt_sub);
                // A conversion that keeps the observer kind ranks above a cross-kind one.
                const bool same_kind = (type::is_pointer(inner_value) && type::is_pointer(tgt_nc)) ||
                                       (type::is_link(inner_value) && type::is_link(tgt_nc)) ||
                                       (type::is_view(inner_value) && type::is_view(tgt_nc));
                const cast_weight observer_conv = same_kind ? CAST_REF_CONV : CAST_WIDENING;
                if (same_conversion_type(src_sub_nc, tgt_sub_nc)) {
                    if (type::is_const(src_sub) && !type::is_const(tgt_sub)) return CAST_IMPOSSIBLE;
                    return observer_conv;
                }
                // Struct upcast: ref<lnk/pin/ptr<Derived>> → lnk/pin/ptr<Base>
                auto src_st_type = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
                auto tgt_st_type = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
                if (src_st_type && tgt_st_type) {
                    auto src_st = src_st_type->get_struct();
                    auto tgt_st = tgt_st_type->get_struct();
                    if (src_st && tgt_st && src_st->is_derived_from(tgt_st)) {
                        return observer_conv;
                    }
                }
                return CAST_IMPOSSIBLE;
            }
        }
        if (type::is_pointer(inner) || type::is_link(inner) || type::is_view(inner)) {
            // ref<ptr/lnk/view<T>> → ref<T>: load indirection value, use as reference
            if (type::is_reference(tgt_nc)) {
                auto tgt_sub_nc = type::remove_const(std::dynamic_pointer_cast<reference_type>(tgt_nc)->get_subtype());
                auto src_sub_nc = type::remove_const(inner->get_subtype());
                if (same_conversion_type(src_sub_nc, tgt_sub_nc) ||
                    types_match_array_const_compatible(src_sub_nc, tgt_sub_nc))
                    return CAST_REF_CONV;
            }
        }
        // --- ref<drain<T>> → ...: unwrap the ref, then check drain conversions ──
        if (type::is_drain(inner)) {
            auto drn_sub_nc = type::remove_const(inner->get_subtype());
            // ref<drain<T>> → drain<T>: load the stored drain
            if (type::is_drain(tgt_nc)) {
                auto tgt_sub_nc = type::remove_const(tgt_nc->get_subtype());
                if (same_conversion_type(drn_sub_nc, tgt_sub_nc)) return CAST_REF_CONV;
            }
            // ref<drain<T>> → ref<T>: load drain, use as ref
            if (type::is_reference(tgt_nc)) {
                auto tgt_sub_nc = type::remove_const(std::dynamic_pointer_cast<reference_type>(tgt_nc)->get_subtype());
                if (same_conversion_type(drn_sub_nc, tgt_sub_nc)) return CAST_REF_CONV;
            }
            // ref<drain<T>> → T: load drain, load value
            if (drn_sub_nc == tgt_nc) return CAST_REF_CONV;
            // ref<drain<T>> → link<T>, view<T>, ptr<T>: load drain, borrow
            if (type::is_link(tgt_nc) || type::is_view(tgt_nc) || type::is_pointer(tgt_nc)) {
                auto tgt_sub_nc = type::remove_const(tgt_nc->get_subtype());
                if (same_conversion_type(drn_sub_nc, tgt_sub_nc)) return CAST_REF_CONV;
            }
            // ref<drain<T>> → different primitive: load + cast
            auto prim_drn = std::dynamic_pointer_cast<primitive_type>(drn_sub_nc);
            auto prim_tgt_w = std::dynamic_pointer_cast<primitive_type>(tgt_nc);
            if (prim_drn && prim_tgt_w) {
                if (*prim_drn == *prim_tgt_w) return CAST_REF_CONV;
                return CAST_WIDENING;
            }
        }
    }

    // Step 4: Double reference: unwrap one level
    // --- Double reference: unwrap one level ---
    std::shared_ptr<k::model::type> effective_src = type_src;
    if (type::is_reference(type_src)
        && type::is_reference(type::remove_const(type_src->get_subtype()))) {
        effective_src = type::remove_const(type_src->get_subtype());
    }

    auto enum_backing_src = type::remove_const(effective_src);
    if (type::is_reference(enum_backing_src)) {
        enum_backing_src = type::remove_const(enum_backing_src->get_subtype());
    }
    if (is_enum_backing_const_reference(
            std::dynamic_pointer_cast<enum_type>(enum_backing_src), tgt_nc)) {
        return CAST_WIDENING;
    }

    // --- Union conversion to alternative or polymorphic base ---
    {
        auto bare_src_un = type::remove_const(effective_src);
        if (type::is_reference(bare_src_un)) {
            bare_src_un = type::remove_const(std::dynamic_pointer_cast<reference_type>(bare_src_un)->get_subtype());
        }
        if (auto src_st = std::dynamic_pointer_cast<struct_type>(bare_src_un)) {
            if (!src_st->get_struct()) {
                auto root_ns = _unit.get_root_namespace();
                if (auto udef = find_union_by_struct_type(root_ns, src_st)) {
                    auto bare_tgt = type::remove_const(tgt_nc);
                    if (type::is_reference(bare_tgt)) {
                        bare_tgt = type::remove_const(std::dynamic_pointer_cast<reference_type>(bare_tgt)->get_subtype());
                    }
                    auto tgt_st = std::dynamic_pointer_cast<struct_type>(bare_tgt);
                    // 1. Polymorphic union base
                    if (udef->is_polymorphic() && udef->get_polymorphic_base()) {
                        auto poly_base = udef->get_polymorphic_base();
                        if (poly_base->get_struct_type() && (tgt_st == poly_base->get_struct_type() ||
                            (tgt_st && tgt_st->get_struct() && poly_base->is_derived_from(tgt_st->get_struct())))) {
                            return CAST_WIDENING;
                        }
                    }
                    // 2. Union alternative
                    for (const auto* alt : udef->all_alternatives_ptrs()) {
                        if (!alt || !alt->resolved_type) continue;
                        if (type::are_equal(type::remove_const(alt->resolved_type), bare_tgt)) {
                            return CAST_NARROWING;
                        }
                    }
                }
            }
        }
    }
    {
        auto bare_src_un = type::remove_const(effective_src);
        std::shared_ptr<struct_type> src_st;
        if (type::is_link(bare_src_un)) {
            src_st = std::dynamic_pointer_cast<struct_type>(type::remove_const(std::dynamic_pointer_cast<link_type>(bare_src_un)->get_linked_type()));
        } else if (type::is_pointer(bare_src_un)) {
            src_st = std::dynamic_pointer_cast<struct_type>(type::remove_const(std::dynamic_pointer_cast<pointer_type>(bare_src_un)->get_pointed_type()));
        } else if (type::is_view(bare_src_un)) {
            src_st = std::dynamic_pointer_cast<struct_type>(type::remove_const(std::dynamic_pointer_cast<view_type>(bare_src_un)->get_viewed_type()));
        }
        if (src_st && !src_st->get_struct()) {
            auto root_ns = _unit.get_root_namespace();
            if (auto udef = find_union_by_struct_type(root_ns, src_st)) {
                auto bare_tgt = type::remove_const(tgt_nc);
                if (type::is_pointer(bare_tgt)) {
                    bare_tgt = type::remove_const(std::dynamic_pointer_cast<pointer_type>(bare_tgt)->get_pointed_type());
                } else if (type::is_view(bare_tgt)) {
                    bare_tgt = type::remove_const(std::dynamic_pointer_cast<view_type>(bare_tgt)->get_viewed_type());
                } else if (type::is_link(bare_tgt)) {
                    bare_tgt = type::remove_const(std::dynamic_pointer_cast<link_type>(bare_tgt)->get_linked_type());
                }
                auto tgt_st = std::dynamic_pointer_cast<struct_type>(bare_tgt);
                if (udef->is_polymorphic() && udef->get_polymorphic_base()) {
                    auto poly_base = udef->get_polymorphic_base();
                    if (poly_base->get_struct_type() && (tgt_st == poly_base->get_struct_type() ||
                        (tgt_st && tgt_st->get_struct() && poly_base->is_derived_from(tgt_st->get_struct())))) {
                        return CAST_WIDENING;
                    }
                }
                for (const auto* alt : udef->all_alternatives_ptrs()) {
                    if (!alt || !alt->resolved_type) continue;
                    if (type::are_equal(type::remove_const(alt->resolved_type), bare_tgt)) {
                        return CAST_NARROWING;
                    }
                }
            }
        }
    }

    // --- Reference cases ---
    if (type::is_reference(effective_src)) {
        auto ref_src = std::dynamic_pointer_cast<reference_type>(effective_src);
        if (type::is_reference(tgt_nc)) {
            if (effective_src == tgt_nc) return CAST_NONE;
            // Mutable → const widening: ref<T> → ref<const T>
            auto src_sub = ref_src->get_referenced_type();
            auto tgt_ref = std::dynamic_pointer_cast<reference_type>(tgt_nc);
            auto tgt_sub = tgt_ref->get_referenced_type();
            auto src_sub_nc = type::remove_const(src_sub);
            auto tgt_sub_nc = type::remove_const(tgt_sub);
            switch (match_fixed_array_reference(src_sub, tgt_sub)) {
            case fixed_array_reference_match::incompatible: return CAST_IMPOSSIBLE;
            case fixed_array_reference_match::exact: return CAST_NONE;
            case fixed_array_reference_match::widening: return CAST_WIDENING;
            case fixed_array_reference_match::not_applicable: break;
            }
            // ref<T> → ref<const T>: allowed if base types are the same (strip const)
            if (src_sub_nc == tgt_sub_nc || type::are_equal(src_sub_nc, tgt_sub_nc)) {
                // If target has const but source doesn't: widening
                if (type::is_const(tgt_sub) && !type::is_const(src_sub)) return CAST_WIDENING;
                // If source has const but target doesn't: narrowing (forbidden for assignments)
                if (type::is_const(src_sub) && !type::is_const(tgt_sub)) return CAST_IMPOSSIBLE;
                // Same constness (both or neither): same type, already handled above
                return CAST_NONE;
            }
            // Array element const-widening: ref<array<T>> → ref<array<const<T>>>
            if (types_match_array_const_compatible(src_sub_nc, tgt_sub_nc)) {
                return CAST_WIDENING;
            }
            // ref<T[N]> → ref<T[]>: sized array to unsized array widening
            // Also handles ref<const T[N]> → ref<const T[]> (const element types match)
            if (auto src_sized = std::dynamic_pointer_cast<sized_array_type>(src_sub_nc)) {
                auto tgt_arr = std::dynamic_pointer_cast<array_type>(tgt_sub_nc);
                if (tgt_arr && !tgt_arr->is_sized()) {
                    // Element types must match (after stripping const)
                    auto src_elem = type::remove_const(src_sized->get_subtype());
                    auto tgt_elem = type::remove_const(tgt_arr->get_subtype());
                    if (src_elem == tgt_elem) {
                        return CAST_WIDENING;
                    }
                }
            }
            // Check struct upcast: ref<Derived> → ref<Base> (also handle const variants)
            auto src_st_type = std::dynamic_pointer_cast<struct_type>(src_sub_nc);
            auto tgt_st_type = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st_type && tgt_st_type) {
                auto src_st = src_st_type->get_struct();
                auto tgt_st = tgt_st_type->get_struct();
                if (src_st && tgt_st && src_st->is_derived_from(tgt_st)) {
                    return CAST_REF_CONV;
                }
            }
            return CAST_IMPOSSIBLE;
        }
        // ref -> value: need a load
        auto sub = type::remove_const(ref_src->get_subtype());
        if (sub == tgt_nc || type::are_equal(sub, tgt_nc)) {
            return CAST_REF_CONV;
        }
        // ref<T> → link<T>: passing an object by reference as a link parameter (implicit borrow)
        if (type::is_link(tgt_nc)) {
            auto tgt_sub_nc = type::remove_const(tgt_nc->get_subtype());
            if (sub == tgt_sub_nc) return CAST_REF_CONV;
            // Also check struct upcast: ref<Derived> → link<Base>
            auto src_st = std::dynamic_pointer_cast<struct_type>(sub);
            auto tgt_st = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct() &&
                src_st->get_struct()->is_derived_from(tgt_st->get_struct())) {
                return CAST_REF_CONV;
            }
        }
        // ref<T> → view<T>: passing an object as a view reference
        if (type::is_view(tgt_nc)) {
            auto tgt_sub_nc = type::remove_const(tgt_nc->get_subtype());
            if (sub == tgt_sub_nc) return CAST_REF_CONV;
            // Also check struct upcast: ref<Derived> → view<Base>
            auto src_st = std::dynamic_pointer_cast<struct_type>(sub);
            auto tgt_st = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc);
            if (src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct() &&
                src_st->get_struct()->is_derived_from(tgt_st->get_struct())) {
                return CAST_REF_CONV;
            }
        }
        // ref -> different primitive: load + cast
        auto prim_sub = std::dynamic_pointer_cast<primitive_type>(sub);
        auto prim_tgt = std::dynamic_pointer_cast<primitive_type>(tgt_nc);
        if (prim_sub && prim_tgt) {
            if (*prim_sub == *prim_tgt) return CAST_REF_CONV;
            // Widening: same category, target is larger or same
            if (prim_sub->is_integer() && prim_tgt->is_integer() &&
                prim_sub->is_unsigned() == prim_tgt->is_unsigned() &&
                prim_tgt->type_size() >= prim_sub->type_size()) {
                return CAST_WIDENING;
            }
            if (prim_sub->is_float() && prim_tgt->is_float() &&
                prim_tgt->type_size() >= prim_sub->type_size()) {
                return CAST_WIDENING;
            }
            // Everything else between primitives is narrowing
            return CAST_NARROWING;
        }
        // ref<enum> → value: load + convert
        auto enum_sub = std::dynamic_pointer_cast<enum_type>(sub);
        if (enum_sub) {
            auto enum_tgt = std::dynamic_pointer_cast<enum_type>(tgt_nc);
            if (enum_tgt) {
                if (enum_sub->get_enumeration() == enum_tgt->get_enumeration()) {
                    return CAST_REF_CONV;
                }
                // Upcast only: ref<Derived> → Base
                auto src_en = enum_sub->get_enumeration();
                auto tgt_en = enum_tgt->get_enumeration();
                if (src_en && tgt_en && src_en->is_derived_from(tgt_en)) {
                    return CAST_WIDENING;
                }
                return CAST_IMPOSSIBLE;
            }
            if (prim_tgt) return CAST_WIDENING;
        }
        // ref<Struct> -> T via user-defined cast operator
        if (auto src_st = std::dynamic_pointer_cast<struct_type>(sub)) {
            auto src_agg = src_st->get_struct();
            if (src_agg) {
                bool is_const_this = type::is_const(ref_src->get_referenced_type());
                if (resolve_cast_operator_overload(src_agg, tgt_nc, is_const_this)) {
                    return CAST_CONSTRUCT;
                }
            }
        }
        return CAST_IMPOSSIBLE;
    }

    // --- Enum implicit conversions ---
    auto eff_src_nc = type::remove_const(effective_src);
    auto enum_eff_src = std::dynamic_pointer_cast<enum_type>(eff_src_nc);
    auto enum_eff_tgt = std::dynamic_pointer_cast<enum_type>(tgt_nc);

    // enum → same enum: identity
    if (enum_eff_src && enum_eff_tgt && enum_eff_src->get_enumeration() == enum_eff_tgt->get_enumeration()) {
        return CAST_NONE;
    }
    // enum → different enum: only Derived → Base (upcast) is allowed
    if (enum_eff_src && enum_eff_tgt) {
        auto src_en = enum_eff_src->get_enumeration();
        auto tgt_en = enum_eff_tgt->get_enumeration();
        if (src_en && tgt_en && src_en->is_derived_from(tgt_en)) {
            return CAST_WIDENING; // upcast: Derived → Base
        }
        // Base → Derived (downcast) or unrelated enums: not allowed
        return CAST_IMPOSSIBLE;
    }
    // enum → primitive: widening (implicit)
    if (enum_eff_src && !enum_eff_tgt) {
        auto p_tgt = std::dynamic_pointer_cast<primitive_type>(tgt_nc);
        if (p_tgt) return CAST_WIDENING;
    }
    // primitive → enum: widening (implicit)
    if (!enum_eff_src && enum_eff_tgt) {
        auto p_src = std::dynamic_pointer_cast<primitive_type>(eff_src_nc);
        if (p_src) return CAST_WIDENING;

        if (enum_eff_tgt->is_object_backed()) {
            auto obj_tgt = enum_eff_tgt->get_object_type();
            auto src_st = std::dynamic_pointer_cast<struct_type>(eff_src_nc);
            if (!src_st && type::is_reference(effective_src)) {
                auto src_ref = std::dynamic_pointer_cast<reference_type>(effective_src);
                src_st = std::dynamic_pointer_cast<struct_type>(
                    type::remove_const(src_ref->get_subtype()));
            }
            if (obj_tgt && src_st && src_st == obj_tgt) return CAST_WIDENING;
        }
    }
    // ref<enum> cases: load + convert
    if (type::is_reference(effective_src)) {
        auto ref_sub = type::remove_const(std::dynamic_pointer_cast<reference_type>(effective_src)->get_subtype());
        auto ref_enum_src = std::dynamic_pointer_cast<enum_type>(ref_sub);
        if (ref_enum_src) {
            if (enum_eff_tgt) {
                if (ref_enum_src->get_enumeration() == enum_eff_tgt->get_enumeration()) {
                    return CAST_REF_CONV;
                }
                // Upcast only: ref<Derived> → Base
                auto src_en = ref_enum_src->get_enumeration();
                auto tgt_en = enum_eff_tgt->get_enumeration();
                if (src_en && tgt_en && src_en->is_derived_from(tgt_en)) {
                    return CAST_WIDENING;
                }
                return CAST_IMPOSSIBLE;
            }
            auto p_tgt = std::dynamic_pointer_cast<primitive_type>(tgt_nc);
            if (p_tgt) return CAST_WIDENING;
        }
    }

    // --- Both primitive ---
    auto prim_src = std::dynamic_pointer_cast<primitive_type>(eff_src_nc);
    auto prim_tgt = std::dynamic_pointer_cast<primitive_type>(tgt_nc);
    if (prim_src && prim_tgt) {
        if (*prim_src == *prim_tgt) return CAST_NONE;
        // Widening: integers same signedness, target wider or equal; or float widening
        if (prim_src->is_integer() && prim_tgt->is_integer() &&
            prim_src->is_unsigned() == prim_tgt->is_unsigned() &&
            prim_tgt->type_size() >= prim_src->type_size()) {
            return CAST_WIDENING;
        }
        if (prim_src->is_float() && prim_tgt->is_float() &&
            prim_tgt->type_size() >= prim_src->type_size()) {
            return CAST_WIDENING;
        }
        // All other primitive conversions (int<->float, narrowing int, bool<->int, etc.)
        return CAST_NARROWING;
    }

    // --- Struct value identity: bare struct S → S (same type) ---
    // This handles rvalues of struct type (e.g. from function return) being
    // passed as by-value struct parameters of the same type.
    if (auto st_src = std::dynamic_pointer_cast<struct_type>(eff_src_nc)) {
        auto st_tgt_val = std::dynamic_pointer_cast<struct_type>(tgt_nc);
        if (st_tgt_val && st_src == st_tgt_val) {
            return CAST_NONE;
        }
        // Struct value -> T via user-defined cast operator
        auto src_agg = st_src->get_struct();
        if (src_agg && resolve_cast_operator_overload(src_agg, tgt_nc, type::is_const(effective_src))) {
            return CAST_CONSTRUCT;
        }
    }

    // --- Struct construction via single-arg constructor ---
    if (auto st_tgt = std::dynamic_pointer_cast<struct_type>(tgt_nc)) {
        auto st = st_tgt->get_struct();
        if (st) {
            for (auto& ctor : st->constructors()) {
                if (ctor->parameters().size() == 1) {
                    auto param_type = ctor->parameters()[0]->get_type();
                    // Recursively check if expr can be passed to the constructor parameter
                    auto sub_weight = compute_cast_weight(expr, param_type);
                    if (sub_weight != CAST_IMPOSSIBLE) {
                        return CAST_CONSTRUCT;
                    }
                }
            }
        } else {
            // Union value construction: allow U(x) when x is convertible to one
            // union alternative type.
            if (auto union_def = find_union_by_struct_type(_unit.get_root_namespace(), st_tgt)) {
                for (const auto* alt : union_def->all_alternatives_ptrs()) {
                    if (!alt || !alt->resolved_type) continue;
                    auto w = compute_cast_weight(expr, alt->resolved_type);
                    if (w != CAST_IMPOSSIBLE) {
                        return CAST_CONSTRUCT;
                    }
                }
            }
        }
    }

    // Step 5: Reference cases: const widening, struct upcast, value load, primitive cast
    // --- Upcast: struct ref → base struct ref (implicit) ---
    if (type::is_reference(tgt_nc) && type::is_reference(effective_src)) {
        auto src_ref_sub = std::dynamic_pointer_cast<reference_type>(effective_src)->get_referenced_type();
        auto tgt_ref_sub = std::dynamic_pointer_cast<reference_type>(tgt_nc)->get_referenced_type();
        auto src_st_type = std::dynamic_pointer_cast<struct_type>(type::remove_const(src_ref_sub));
        auto tgt_st_type = std::dynamic_pointer_cast<struct_type>(type::remove_const(tgt_ref_sub));
        if (src_st_type && tgt_st_type && src_st_type != tgt_st_type) {
            if (type::is_const(src_ref_sub) && !type::is_const(tgt_ref_sub)) {
                return CAST_IMPOSSIBLE;
            }
            auto src_st = src_st_type->get_struct();
            auto tgt_st = tgt_st_type->get_struct();
            if (src_st && tgt_st && src_st->is_derived_from(tgt_st)) {
                return CAST_REF_CONV; // upcast is cheap (just a GEP offset)
            }
        }
    }
    // --- Upcast: struct value → base struct value ---
    if (auto src_st_type = std::dynamic_pointer_cast<struct_type>(effective_src)) {
        if (auto tgt_st_type = std::dynamic_pointer_cast<struct_type>(tgt_nc)) {
            if (src_st_type != tgt_st_type) {
                auto src_st = src_st_type->get_struct();
                auto tgt_st = tgt_st_type->get_struct();
                if (src_st && tgt_st && src_st->is_derived_from(tgt_st)) {
                    // Slicing: struct by value copy to base
                    return CAST_CONSTRUCT; // copy constructor
                }
            }
        }
    }

    // ── Generic erasure: addresser<ConcreteClass> ↔ addresser<byte*> ────────
    // When a generic is synthesized, type parameter T is mapped to byte*
    // (opaque pointer). At the call site, we have ConcreteType wrapped in
    // the same addresser kind. Since all pointers are `ptr` in LLVM IR
    // (opaque pointers), this is a no-op bitcast.
    {
        auto is_generic_opaque = [](const std::shared_ptr<k::model::type>& sub) -> bool {
            return type::is_erased_param(sub);
        };

        auto check_generic_erasure = [&](const std::shared_ptr<k::model::type>& src,
                                          const std::shared_ptr<k::model::type>& tgt_t) -> bool {
            auto src_sub = type::remove_const(src->get_subtype());
            auto tgt_sub = type::remove_const(tgt_t->get_subtype());
            // ConcreteClass → byte* (calling generic method)
            if (std::dynamic_pointer_cast<struct_type>(src_sub) && is_generic_opaque(tgt_sub))
                return true;
            // byte* → ConcreteClass (return from generic method)
            if (is_generic_opaque(src_sub) && std::dynamic_pointer_cast<struct_type>(tgt_sub))
                return true;
            return false;
        };

        // Same addresser kind on both sides
        if ((type::is_owner(type_src) && type::is_owner(tgt_nc)) ||
            (type::is_pointer(type_src) && type::is_pointer(tgt_nc)) ||
            (type::is_link(type_src) && type::is_link(tgt_nc)) ||
            (type::is_view(type_src) && type::is_view(tgt_nc))) {
            if (check_generic_erasure(type_src, tgt_nc)) {
                return CAST_WIDENING;
            }
        }
        // ref<owner<Concrete>> → owner<byte*> (owner move into generic method)
        if (type::is_reference(type_src) && type::is_owner(tgt_nc)) {
            auto ref_src = std::dynamic_pointer_cast<reference_type>(type_src);
            auto inner_nc = type::remove_const(ref_src->get_subtype());
            if (type::is_owner(inner_nc)) {
                auto own_sub_nc = type::remove_const(inner_nc->get_subtype());
                auto tgt_sub_nc = type::remove_const(tgt_nc->get_subtype());
                if (std::dynamic_pointer_cast<struct_type>(own_sub_nc) && is_generic_opaque(tgt_sub_nc))
                    return CAST_WIDENING;
            }
        }
        // pointer<byte*> → pointer<Concrete> (return value from generic)
        if (type::is_pointer(type_src) && type::is_pointer(tgt_nc)) {
            // Already handled above
        }
    }

    // Step 6: value T → ref<T>: rvalue-to-reference binding (materialize a temporary).
    // Enables passing primitive or struct values to reference parameters (like C++ const T&).
    if (!type::is_reference(effective_src) && type::is_reference(tgt_nc)) {
        auto tgt_ref = std::dynamic_pointer_cast<reference_type>(tgt_nc);
        auto tgt_sub_nc = type::remove_const(tgt_ref->get_subtype());
        auto eff_src_nc = type::remove_const(effective_src);
        // primitive value → ref<primitive>
        if (auto p_src = std::dynamic_pointer_cast<primitive_type>(eff_src_nc)) {
            if (auto p_tgt = std::dynamic_pointer_cast<primitive_type>(tgt_sub_nc)) {
                if (*p_src == *p_tgt) return CAST_REF_CONV;
                // Widening: same signedness/float category, target is wider
                if (p_src->is_integer() && p_tgt->is_integer() &&
                    p_src->is_unsigned() == p_tgt->is_unsigned() &&
                    p_tgt->type_size() >= p_src->type_size()) return CAST_WIDENING;
            }
        }
        // struct value → ref<same struct>: copy-materialize
        if (auto st_src = std::dynamic_pointer_cast<struct_type>(eff_src_nc)) {
            if (auto st_tgt = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc)) {
                if (st_src == st_tgt) return CAST_REF_CONV;
            }
        }
    }

    return CAST_IMPOSSIBLE;
}

std::vector<std::shared_ptr<expression>>
type_reference_resolver::bind_inner_constructor_arguments(
    const std::shared_ptr<aggregate>& owner,
    std::vector<std::shared_ptr<expression>> arguments, const element& scope) {
    if (!owner || !owner->is_inner()) return arguments;
    auto outer = owner->get_enclosing_aggregate();
    const auto value_type = [](std::shared_ptr<type> value) {
        value = type::canonical(type::remove_const(value));
        if (type::is_reference(value)) value = value->get_subtype();
        return type::canonical(type::remove_const(value));
    };
    if (arguments.size() == 1 && arguments.front()
        && type::are_equal(value_type(arguments.front()->get_type()), owner->get_struct_type()))
        return arguments;
    if (!arguments.empty() && arguments.front() && outer
        && type::are_equal(value_type(arguments.front()->get_type()), outer->get_struct_type())) {
        const bool accepts_explicit_parent = std::any_of(
            owner->constructors().begin(), owner->constructors().end(), [&](const auto& ctor) {
                const auto& params = ctor->parameters();
                return params.size() >= arguments.size()
                    && std::all_of(params.begin() + arguments.size(), params.end(),
                        [](const auto& parameter) { return parameter->has_default_expr(); });
            });
        if (accepts_explicit_parent) return arguments;
    }
    auto enclosing = scope.ancestor<function>();
    if (enclosing && enclosing->is_member() && !enclosing->is_static()
        && enclosing->get_owner() == outer && enclosing->get_this_parameter()) {
        auto receiver = symbol_expression::from_identifier(k::name("this"));
        receiver->set_target(std::const_pointer_cast<parameter>(enclosing->get_this_parameter()));
        receiver->set_type(enclosing->get_this_parameter()->get_type());
        _implicit_constructor_parent_arguments.insert(receiver);
        arguments.insert(arguments.begin(), receiver);
    }
    return arguments;
}

/**
 * Rank prepared candidates using caller-supplied conversion weights, without
 * resolving or adapting arguments here. Rank by conversion, defaults, then
 * non-template preference and template specificity.
 */
type_reference_resolver::constructor_rank_result
type_reference_resolver::rank_constructor_candidates(
    const std::vector<std::shared_ptr<constructor>>& candidates,
    const std::unordered_map<const constructor*, size_t>& template_specificity,
    size_t arg_count,
    const std::function<cast_weight(const constructor&, size_t)>& weigh_parameter) {
    constructor_rank_result result;
    result.candidates = candidates;

    auto ctor_is_callable = [&](const std::shared_ptr<constructor>& ctor) -> bool {
        const auto& params = ctor->parameters();
        const size_t offset = ctor->argument_parameter_offset(arg_count);
        if (params.size() == arg_count + offset) return true;
        if (params.size() < arg_count + offset) return false;
        for (size_t i = arg_count + offset; i < params.size(); ++i) {
            if (!params[i]->has_default_expr()) return false;
        }
        return true;
    };

    std::vector<std::shared_ptr<constructor>> arity_matched;
    for (const auto& ctor : candidates) {
        if (ctor_is_callable(ctor)) {
            arity_matched.push_back(ctor);
        }
    }

    if (arity_matched.empty()) {
        result.status = constructor_rank_result::outcome::no_arity_match;
        return result;
    }

    struct Candidate {
        std::shared_ptr<constructor> ctor;
        cast_weight score;
        size_t defaults_used;
        bool is_template_instantiation;
        size_t template_specificity;
    };

    std::vector<Candidate> valid_candidates;

    for (auto& ctor : arity_matched) {
        const auto& params = ctor->parameters();
        const size_t offset = ctor->argument_parameter_offset(arg_count);
        const size_t total_params = params.size() - offset;
        const size_t defaults_used = total_params - arg_count;

        cast_weight max_weight = CAST_NONE;
        bool has_impossible = false;
        std::vector<size_t> failed_indices;
        for (size_t i = 0; i < arg_count; ++i) {
            cast_weight w = weigh_parameter(*ctor, i + offset);
            if (w == CAST_IMPOSSIBLE) {
                has_impossible = true;
                failed_indices.push_back(i);
            } else {
                if (w > max_weight) max_weight = w;
            }
        }

        if (has_impossible) {
            result.rejected.push_back({ctor, std::move(failed_indices)});
        } else {
            auto specificity = template_specificity.find(ctor.get());
            const bool member_template_instance = ctor->is_instantiation() && ctor->has_tpl_args()
                && !std::dynamic_pointer_cast<imported_constructor>(ctor);
            valid_candidates.push_back({
                ctor,
                max_weight,
                defaults_used,
                specificity != template_specificity.end() || member_template_instance,
                specificity == template_specificity.end() ? 0 : specificity->second
            });
        }
    }

    if (valid_candidates.empty()) {
        result.status = constructor_rank_result::outcome::no_viable_candidate;
        return result;
    }

    cast_weight best_score = CAST_IMPOSSIBLE;
    size_t best_defaults = std::numeric_limits<size_t>::max();
    size_t best_specificity = 0;
    bool best_is_template_instantiation = true;
    bool have_best = false;
    for (auto& cand : valid_candidates) {
        if (cand.score < best_score ||
            (cand.score == best_score && cand.defaults_used < best_defaults)) {
            best_score = cand.score;
            best_defaults = cand.defaults_used;
            best_is_template_instantiation = cand.is_template_instantiation;
            best_specificity = cand.template_specificity;
            have_best = true;
        } else if (cand.score == best_score && cand.defaults_used == best_defaults &&
                   (!have_best ||
                    (best_is_template_instantiation && !cand.is_template_instantiation) ||
                    (best_is_template_instantiation == cand.is_template_instantiation &&
                     cand.template_specificity > best_specificity))) {
            best_is_template_instantiation = cand.is_template_instantiation;
            best_specificity = cand.template_specificity;
            have_best = true;
        }
    }

    std::vector<Candidate*> best_candidates;
    if (best_score == CAST_NONE && best_defaults == 0) {
        Candidate* exact_match = nullptr;
        for (auto& cand : valid_candidates) {
            if (cand.score == CAST_NONE && cand.defaults_used == 0 &&
                cand.is_template_instantiation == best_is_template_instantiation &&
                cand.template_specificity == best_specificity) {
                if (exact_match) {
                    exact_match = nullptr;
                    break;
                }
                exact_match = &cand;
            }
        }
        if (exact_match) {
            best_candidates.push_back(exact_match);
        }
    }

    if (best_candidates.empty()) {
        for (auto& cand : valid_candidates) {
            if (cand.score == best_score && cand.defaults_used == best_defaults &&
                cand.is_template_instantiation == best_is_template_instantiation &&
                cand.template_specificity == best_specificity) {
                best_candidates.push_back(&cand);
            }
        }
    }

    if (best_candidates.size() > 1) {
        result.status = constructor_rank_result::outcome::ambiguous;
        for (auto* cand : best_candidates) result.tied.push_back(cand->ctor);
        return result;
    }

    result.status = constructor_rank_result::outcome::selected;
    result.selected = best_candidates[0]->ctor;
    return result;
}

type_reference_resolver::materialized_constructor
type_reference_resolver::materialize_member_template_constructor(
    const std::shared_ptr<constructor>& recipe,
    const std::shared_ptr<aggregate>& owner,
    tpl_info& ti,
    const std::vector<template_argument>& deduced_args,
    const std::string& key) {
    materialized_constructor result;
    auto& concrete = result.concrete;
    bool newly_instantiated = false;
    if (auto it = ti.instantiations.find(key); it != ti.instantiations.end()) {
        if (auto* cached = std::get_if<std::shared_ptr<function>>(&it->second)) {
            concrete = std::dynamic_pointer_cast<constructor>(*cached);
        }
    }
    if (!concrete) {
        concrete = std::dynamic_pointer_cast<constructor>(
            owner->define_function(owner->get_short_name(), false));
        if (!concrete) return result;

        concrete->set_visibility(recipe->get_visibility());
        concrete->set_aliasing(recipe->get_aliasing());
        concrete->set_compiler_generated(recipe->is_compiler_generated());
        auto subst = template_instantiator::build_substitution_map_public(ti, deduced_args);
        auto val_subst = template_instantiator::build_value_substitution_map_public(ti, deduced_args);
        auto pack_subst = template_instantiator::build_pack_substitution_map_public(ti, deduced_args);
        template_instantiator::populate_constructor_from_template_public(
            concrete, *recipe, subst, val_subst, pack_subst, recipe->is_generic());
        concrete->set_tpl_instantiation_info(recipe->get_short_name(), deduced_args);
        concrete->mark_instantiation();
        ti.instantiations[key] = std::static_pointer_cast<function>(concrete);
        newly_instantiated = true;
    }

    if (newly_instantiated) {
        symbol_resolver sr(*this, _context, _unit);
        concrete->accept(sr);
        aggregate_type_resolver atr(*this, _context, _unit);
        concrete->accept(atr);
        signature_resolver sigr(*this, _context, _unit);
        concrete->accept(sigr);
        concrete->update_mangled_name();
        // A non-template constructor may already own this signature, either
        // locally or in the producer. Preserve it rather than emit a duplicate.
        std::shared_ptr<constructor> authoritative;
        for (const auto& existing : owner->constructors()) {
            if (existing != concrete && !existing->is_template()
                && (!existing->is_instantiation()
                    || std::dynamic_pointer_cast<imported_constructor>(existing))
                && existing->get_mangled_name() == concrete->get_mangled_name()
                && scope_lookup::same_parameter_signature(*existing, *concrete)) {
                authoritative = existing;
                break;
            }
        }
        if (authoritative) {
            owner->_constructors.erase(std::remove(owner->_constructors.begin(),
                owner->_constructors.end(), concrete), owner->_constructors.end());
            owner->_children.erase(std::remove(owner->_children.begin(),
                owner->_children.end(), concrete), owner->_children.end());
            concrete = authoritative;
            ti.instantiations[key] = std::static_pointer_cast<function>(concrete);
        } else {
            result.needs_body_resolution = true;
        }
    }
    return result;
}

std::shared_ptr<constructor> type_reference_resolver::probe_member_template_constructor(
    const std::shared_ptr<constructor>& recipe,
    const std::shared_ptr<aggregate>& owner,
    tpl_info& ti,
    const std::vector<template_argument>& deduced_args,
    const std::string& key) {
    const auto cache_key = std::make_pair(static_cast<const constructor*>(recipe.get()), key);
    if (auto cached = _constructor_probe_cache.find(cache_key); cached != _constructor_probe_cache.end())
        return cached->second;

    // A detached declaration: it is neither registered in the owner nor cached in the
    // template, and its body is never cloned or visited unless it wins the ranking.
    auto probe = constructor::make_shared(owner);
    probe->set_visibility(recipe->get_visibility());
    probe->set_aliasing(recipe->get_aliasing());
    probe->set_compiler_generated(recipe->is_compiler_generated());
    auto subst = template_instantiator::build_substitution_map_public(ti, deduced_args);
    auto val_subst = template_instantiator::build_value_substitution_map_public(ti, deduced_args);
    auto pack_subst = template_instantiator::build_pack_substitution_map_public(ti, deduced_args);
    template_instantiator::populate_function_from_template_public(
        probe, *recipe, subst, val_subst, pack_subst, true);
    probe->set_tpl_instantiation_info(recipe->get_short_name(), deduced_args);
    probe->mark_instantiation();
    // Mirror symbol_resolver::visit_constructor so the probe and the constructor it
    // promotes to share one arity, parent-argument offset and cast sequence.
    if (owner->is_inner() && !probe->get_parameter("__parent__")) {
        if (auto outer_st = owner->get_enclosing_structure())
            probe->insert_parameter("__parent__", outer_st->get_struct_type()->get_reference(), 0);
    }
    aggregate_type_resolver atr(*this, _context, _unit);
    probe->accept(atr);
    signature_resolver sigr(*this, _context, _unit);
    probe->accept(sigr);
    _constructor_probes[probe.get()] = {recipe, owner, &ti, deduced_args, key};
    _constructor_probe_cache[cache_key] = probe;
    return probe;
}

std::shared_ptr<constructor> type_reference_resolver::promote_constructor_probe(
    const std::shared_ptr<constructor>& selected) {
    if (!selected) return selected;
    auto probe = _constructor_probes.find(selected.get());
    if (probe == _constructor_probes.end()) return selected;
    const auto info = probe->second;
    auto materialized = materialize_member_template_constructor(
        info.recipe, info.owner, *info.ti, info.deduced_args, info.key);
    auto concrete = std::move(materialized.concrete);
    if (!concrete) return nullptr;
    if (materialized.needs_body_resolution) concrete->accept(*this);
    return concrete;
}

type_reference_resolver::constructor_rank_result
type_reference_resolver::rank_constructors_for_arguments(
    const std::vector<std::shared_ptr<constructor>>& available,
    const std::vector<std::shared_ptr<expression>>& args,
    bool copy_shaped_only) {
    const size_t arg_count = args.size();

    std::vector<std::shared_ptr<constructor>> candidates;
    std::vector<std::shared_ptr<constructor>> template_candidates;
    std::unordered_map<const constructor*, size_t> template_specificity;
    // A caller may pass only copy constructors, omitting the member-template
    // declarations that own cached specializations in that filtered set.
    // Retain their template ranking so a concrete copy overload still wins.
    if (!available.empty() && available.front()) {
        if (auto owner = available.front()->get_owner()) {
            for (const auto& declaration : owner->constructors()) {
                if (!declaration || !declaration->is_template()) continue;
                auto* ti = declaration->get_tpl_info();
                if (!ti) continue;
                size_t specificity = 0;
                for (const auto& param : ti->params) {
                    if (param.kind != template_param_kind::TYPENAME || param.constraint_type) ++specificity;
                }
                for (const auto& [key, instance] : ti->instantiations) {
                    if (const auto* fn = std::get_if<std::shared_ptr<function>>(&instance)) {
                        if (auto cached = std::dynamic_pointer_cast<constructor>(*fn);
                            cached && cached->is_instantiation()
                            && !std::dynamic_pointer_cast<imported_constructor>(cached)) {
                            template_specificity[cached.get()] = specificity;
                        }
                    }
                }
            }
        }
    }
    std::unordered_set<std::string> imported_symbols;
    std::unordered_set<const constructor*> seen_constructors;
    candidates.reserve(available.size());
    for (const auto& ctor : available) {
        if (ctor && !seen_constructors.insert(ctor.get()).second) continue;
        if (ctor && ctor->is_template()) template_candidates.push_back(ctor);
        else if (ctor) {
            // Repeated exported specializations can describe one ABI callable.
            if (std::dynamic_pointer_cast<imported_constructor>(ctor)
                && !ctor->get_mangled_name().empty()
                && !imported_symbols.insert(ctor->get_mangled_name()).second) continue;
            candidates.push_back(ctor);
        }
    }
    std::vector<std::shared_ptr<type>> arg_types;
    arg_types.reserve(arg_count);
    for (const auto& arg : args) {
        arg_types.push_back(arg ? arg->get_type() : nullptr);
    }
    for (const auto& ctor : template_candidates) {
        if (!ctor || !ctor->is_template()) continue;
        auto* ti = ctor->get_tpl_info();
        auto owner = ctor->get_owner();
        if (!ti || !owner) continue;
        size_t specificity = 0;
        for (const auto& param : ti->params) {
            if (param.kind != template_param_kind::TYPENAME || param.constraint_type) ++specificity;
        }
        for (const auto& [key, instance] : ti->instantiations) {
            if (const auto* fn = std::get_if<std::shared_ptr<function>>(&instance)) {
                if (auto cached = std::dynamic_pointer_cast<constructor>(*fn);
                    cached && cached->is_instantiation()
                    && !std::dynamic_pointer_cast<imported_constructor>(cached)) {
                    template_specificity[cached.get()] = specificity;
                }
            }
        }

        auto deduction_params = ctor->parameters();
        if (ctor->argument_parameter_offset(arg_count)) {
            deduction_params.erase(deduction_params.begin());
        } else if (arg_count == 1 && ctor->has_parent_parameter() && deduction_params.size() >= 2
                   && std::all_of(deduction_params.begin() + 2, deduction_params.end(), [](const auto& tail) {
                          return tail->has_default_expr() || tail->is_pack_expansion();
                      })
                   && arg_types[0]) {
            // A recipe is not copy-shaped before its deduction, so the hidden enclosing instance
            // is only dropped for a one-argument call whose source is the owner itself:
            // the specialization is then the copy, which binds its parent implicitly.
            auto source = type::canonical(type::remove_const(arg_types[0]));
            if (type::is_reference(source)) source = type::canonical(type::remove_const(source->get_subtype()));
            if (type::are_equal(source, owner->get_struct_type())) deduction_params.erase(deduction_params.begin());
        }
        auto deduction = deduce_template_arguments(*ti, deduction_params, arg_types);
        if (!deduction.success) continue;

        size_t constraint_error_index = 0;
        std::string constraint_error_reason;
        if (!validate_function_template_constraints(
                *ctor, deduction.deduced_args, constraint_error_index, constraint_error_reason)) {
            continue;
        }

        std::string key = build_instantiation_key(deduction.deduced_args);
        std::shared_ptr<constructor> concrete;
        if (auto it = ti->instantiations.find(key); it != ti->instantiations.end()) {
            if (auto* cached = std::get_if<std::shared_ptr<function>>(&it->second))
                concrete = std::dynamic_pointer_cast<constructor>(*cached);
        }
        // Only a detached signature joins the ranking: the instance, its body and its
        // diagnostics exist only if this candidate is finally selected.
        if (!concrete) concrete = probe_member_template_constructor(ctor, owner, *ti, deduction.deduced_args, key);
        if (!concrete) continue;
        if (copy_shaped_only && !owner->is_copy_constructor(*concrete)) continue;
        if (concrete->is_instantiation()
            && !std::dynamic_pointer_cast<imported_constructor>(concrete)) {
            template_specificity[concrete.get()] = specificity;
        }
        if (std::find(candidates.begin(), candidates.end(), concrete) == candidates.end()) {
            candidates.push_back(std::move(concrete));
        }
    }

    const auto weigh_parameter = [&](const constructor& ctor, size_t index) -> cast_weight {
        const auto& param = ctor.parameters()[index];
        resolve_parameter_type(*param);
        return compute_cast_weight(args[index - ctor.argument_parameter_offset(arg_count)], param->get_type());
    };
    return rank_constructor_candidates(candidates, template_specificity, arg_count, weigh_parameter);
}

std::pair<std::shared_ptr<constructor>/*best_constructor*/, std::vector<std::shared_ptr<expression>>/*adapted_args*/>
/**
 * Choose the best-matching constructor among candidates given a set of arguments.
 *
 * Scoring: max cast_weight across all parameters.
 * Handles arity mismatch, impossible casts, and ambiguity (same lowest score).
 *
 * @return {best_constructor, adapted_args} or {nullptr, {}} on failure.
 */
type_reference_resolver::get_best_matching_constructor(
    const std::vector<std::shared_ptr<constructor>>& constructors,
    const std::vector<std::shared_ptr<expression>>& args,
    bool throw_on_failure, const lex::opt_any_lexeme& failure_location,
    bool throw_on_deleted, const element* access_site) {
    auto available = constructors;
    bool complete_set = false;
    if (!constructors.empty() && constructors.front()) {
        if (auto owner = constructors.front()->get_owner()) {
            complete_set = available == owner->constructors();
            ensure_template_type_ready(owner->get_struct_type(), *owner);
            // A copy is bound against a settled plan: its availability and form are decided here.
            if (args.size() == 1) ensure_generated_copies_planned(*owner);
            if (complete_set) available = owner->constructors();
        }
    }
    for (const auto& arg : args) {
        if (arg) ensure_template_type_ready(arg->get_type(), *arg);
    }
    debug("[type_reference_resolver::get_best_matching_constructor] {} candidates, {} args", {std::to_string(available.size()), std::to_string(args.size())});
    const size_t arg_count = args.size();

    // A caller-filtered set of copy constructors cannot list member-template recipes.
    // Add them here so the outcome never depends on which specializations an earlier
    // expression happened to materialize.
    bool copy_shaped_only = false;
    if (!complete_set && arg_count == 1 && !available.empty()) {
        auto owner = available.front() ? available.front()->get_owner() : nullptr;
        const bool only_copies = owner && std::all_of(available.begin(), available.end(),
            [&](const auto& ctor) {
                return ctor && !ctor->is_template() && !ctor->is_member_template_instance()
                    && owner->is_copy_constructor(*ctor);
            });
        if (only_copies) {
            copy_shaped_only = true;
            for (const auto& recipe : copy_recipe_candidates(*owner)) {
                if (std::find(available.begin(), available.end(), recipe) == available.end())
                    available.push_back(recipe);
            }
        }
    }
    auto ranking = rank_constructors_for_arguments(available, args, copy_shaped_only);

    if (ranking.status == constructor_rank_result::outcome::no_arity_match) {
        std::string avail;
        if (!ranking.candidates.empty()) {
            bool first = true;
            for (auto& ctor : ranking.candidates) {
                if (!first) avail += ", ";
                avail += std::to_string(ctor->parameters().size()) + " parameter(s)";
                first = false;
            }
        }
        auto d = k::log::diagnostic::make_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_STATIC_CTOR_INIT_FAILED),
            "No constructor found with {} argument(s){}",
            {std::to_string(arg_count), avail.empty() ? "" : "; available constructors have: " + avail});
        if (failure_location) d.at(*failure_location);
        report(d);
        if (throw_on_failure) throw resolution_error(std::move(d));
        return {nullptr, {}};
    }

    if (ranking.status == constructor_rank_result::outcome::no_viable_candidate) {
        auto d = k::log::diagnostic::make_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_AMBIGUOUS),
            "No viable constructor found: none of the {} candidate(s) accept the provided argument types",
            {std::to_string(ranking.rejected.size())});
        if (failure_location) d.at(*failure_location);
        for (auto& fc : ranking.rejected) {
            std::string sig;
            bool first = true;
            for (auto& param : fc.ctor->parameters()) {
                if (!first) sig += ", ";
                sig += param->get_type() ? param->get_type()->to_string() : "?";
                first = false;
            }
            std::string failed_idxs;
            for (size_t idx : fc.failed_param_indices) {
                if (!failed_idxs.empty()) failed_idxs += ", ";
                failed_idxs += std::to_string(idx);
            }
            d.add_note("candidate constructor({}) — cannot implicitly cast argument(s) at position(s): {}", {sig, failed_idxs});
        }
        report(d);
        if (throw_on_failure) throw resolution_error(std::move(d));
        return {nullptr, {}};
    }

    if (ranking.status == constructor_rank_result::outcome::ambiguous) {
        auto d = k::log::diagnostic::make_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_AMBIGUOUS),
            "Ambiguous constructor call: {} equally viable overloads",
            {std::to_string(ranking.tied.size())});
        if (failure_location) {
            d.at(*failure_location);
        } else if (!args.empty() && args.front()) {
            if (auto lexeme = args.front()->first_lexeme()) d.at(*lexeme);
        }
        for (auto& c : ranking.tied) {
            std::string sig;
            bool first = true;
            for (auto& p : c->parameters()) {
                if (!first) sig += ", ";
                sig += p->get_type() ? p->get_type()->to_string() : "?";
                first = false;
            }
            d.add_note("candidate constructor({})", {sig});
        }
        logger_relay::report(d);
        throw resolution_error(std::move(d));
    }

    // Adapt only the selected overload: discarded adaptations otherwise reparent
    // shared argument nodes to temporary wrappers that disappear after selection.
    // A deleted selection is rejected from its declaration: its body is never typed.
    if (ranking.selected->is_deleted()) {
        const auto& reason = ranking.selected->get_copy_unavailable_reason();
        auto d = k::log::diagnostic::make_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_AMBIGUOUS),
            "Use of deleted constructor: the selected constructor has been explicitly deleted with '-> delete'{}",
            {reason.empty() ? std::string{} : "; the generated copy is unavailable: " + reason});
        if (failure_location) d.at(*failure_location);
        report(d);
        if (throw_on_failure || throw_on_deleted) throw resolution_error(std::move(d));
        return {nullptr, {}};
    }
    // The access decision comes from the detached declaration: an inaccessible selected
    // member-template constructor is rejected before its body is ever typed.
    if (_constructor_probes.contains(ranking.selected.get())) {
        check_constructor_visibility(*ranking.selected, access_site ? *access_site : static_cast<const element&>(_unit));
    }
    auto best_ctor = promote_constructor_probe(ranking.selected);
    if (!best_ctor) {
        auto d = k::log::diagnostic::make_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_AMBIGUOUS),
            "Cannot instantiate the selected member-template constructor", {});
        if (failure_location) d.at(*failure_location);
        report(d);
        if (throw_on_failure || throw_on_deleted) throw resolution_error(std::move(d));
        return {nullptr, {}};
    }
    const auto& params = best_ctor->parameters();
    const size_t parameter_offset = best_ctor->argument_parameter_offset(arg_count);
    std::vector<std::shared_ptr<expression>> adapted_args;
    for (size_t i = 0; i < arg_count; ++i) {
        auto adapted = adapt_type(args[i], params[i + parameter_offset]->get_type());
        adapted_args.push_back(adapted ? adapted : args[i]);
    }
    for (size_t i = arg_count + parameter_offset; i < params.size(); ++i) {
        adapted_args.push_back(params[i]->get_default_expr()->clone());
    }
    if (best_ctor->has_parent_parameter() && best_ctor->get_owner()->is_copy_constructor(*best_ctor)
        && !args.empty() && _implicit_constructor_parent_arguments.contains(args.front())) {
        adapted_args.erase(adapted_args.begin());
    }
    return {best_ctor, std::move(adapted_args)};
}


bool type_reference_resolver::flush_deferred_plan_work() {
    bool ran = false;
    while (_copy_plan_depth == 0 && !_deferred_plan_work.empty()) {
        auto work = std::move(_deferred_plan_work);
        _deferred_plan_work.clear();
        ran = true;
        for (const auto& step : work) step();
    }
    return ran;
}

void type_reference_resolver::ensure_generated_copy_inputs(const aggregate& owner) {
    // Classification of a sub-object needs its aggregate ready (a template instance only gets
    // its generated copy when resolved), so readiness cannot depend on an existing copy.
    const auto ready_aggregate_of = [&](std::shared_ptr<type> value_type) {
        value_type = type::canonical(type::remove_const(value_type));
        while (auto array = std::dynamic_pointer_cast<sized_array_type>(value_type)) {
            value_type = type::canonical(type::remove_const(array->get_subtype()));
        }
        if (auto member_type = std::dynamic_pointer_cast<struct_type>(value_type)) {
            ensure_template_type_ready(member_type, owner);
        }
    };
    for (const auto& bs : owner.get_bases()) {
        if (bs.base && bs.base->get_struct_type()) ensure_template_type_ready(bs.base->get_struct_type(), owner);
    }
    for (const auto& vbase : owner.get_all_virtual_base_structs()) {
        if (vbase && vbase->get_struct_type()) ensure_template_type_ready(vbase->get_struct_type(), owner);
    }
    for (const auto& [name, var] : owner.variables()) {
        if (name.rfind("__", 0) == 0 || !var || !var->get_type()) continue;
        if (std::dynamic_pointer_cast<member_variable_definition>(var)) ready_aggregate_of(var->get_type());
    }
}

type_reference_resolver::generated_copy_selection
type_reference_resolver::select_generated_copy_leaf(
    const std::shared_ptr<aggregate>& leaf, bool source_const,
    const std::shared_ptr<constructor>& generated) {
    generated_copy_selection result;
    auto leaf_type = leaf->get_struct_type();
    ensure_template_type_ready(leaf_type, *leaf);

    // Settle the leaf's own generated copies first: their source form decides what they accept.
    for (const auto& copy : ordinary_copy_constructors(*leaf)) {
        if (!copy->is_memberwise_copy()) continue;
        plan_generated_copy(copy);
        if (auto state = _copy_plans.find(copy.get());
            state != _copy_plans.end() && state->second == copy_plan_state::planning) {
            result.reason = "the copy of '" + leaf->get_short_name() + "' depends on itself";
            return result;
        }
    }

    const std::string source_name = std::string(source_const ? "a const" : "a mutable") + " source";
    auto available = ordinary_copy_constructors(*leaf);
    if (available.empty()) {
        result.reason = "'" + leaf->get_short_name() + "' has no copy constructor";
        return result;
    }
    // Member-template recipes compete with the ordinary copies, like at any copy site.
    for (const auto& recipe : copy_recipe_candidates(*leaf)) available.push_back(recipe);

    auto source = symbol_expression::from_identifier(k::name("__copy_source__"));
    source->set_type(source_const ? leaf_type->get_const()->get_reference() : leaf_type->get_reference());
    std::vector<std::shared_ptr<expression>> args{source};
    auto ranking = rank_constructors_for_arguments(available, args, true);

    if (ranking.status == constructor_rank_result::outcome::ambiguous) {
        result.reason = "the copy of '" + leaf->get_short_name() + "' from " + source_name + " is ambiguous";
        return result;
    }
    if (ranking.status != constructor_rank_result::outcome::selected) {
        result.reason = "no copy constructor of '" + leaf->get_short_name() + "' accepts " + source_name;
        return result;
    }

    // The selected candidate may still be a detached signature: deleted and access checks
    // use its declaration, and its body is only typed if the whole form is promoted.
    auto callee = ranking.selected;
    if (callee->is_deleted()) {
        const auto& nested = callee->get_copy_unavailable_reason();
        result.reason = "the copy constructor of '" + leaf->get_short_name() + "' selected for " + source_name
            + " is deleted" + (nested.empty() ? std::string{} : " (" + nested + ")");
        return result;
    }
    if (generated && callee->get_visibility() != PUBLIC) {
        // The generated constructor is a member of its aggregate: its lexical owner,
        // derived classes and friends decide what the leaf constructor grants.
        std::vector<std::shared_ptr<function>> access_stack;
        access_stack.push_back(generated);
        if (!scope_lookup::is_struct_member_accessible(callee->get_visibility(), *leaf, leaf, access_stack)
            && !scope_lookup::is_friend_of(*leaf, access_stack, _unit)) {
            result.reason = std::string("the ") + (callee->get_visibility() == PROTECTED ? "protected" : "private")
                + " copy constructor of '" + leaf->get_short_name() + "' is not accessible";
            return result;
        }
    }
    result.callee = std::move(callee);
    return result;
}

void type_reference_resolver::plan_generated_copy(const std::shared_ptr<constructor>& copy) {
    if (!copy || !copy->is_memberwise_copy()) return;
    if (!_copy_plans.try_emplace(copy.get(), copy_plan_state::planning).second) return;
    auto owner = copy->get_owner();
    if (!owner) {
        _copy_plans[copy.get()] = copy_plan_state::planned;
        return;
    }

    {
        // Planning is declaration-only: instance bodies and selected recipe bodies wait
        // until the outermost plan is complete, so no body ever sees a partial plan.
        struct depth_guard {
            unsigned& depth;
            explicit depth_guard(unsigned& d) : depth(d) { ++depth; }
            ~depth_guard() { --depth; }
        } guard(_copy_plan_depth);

        ensure_generated_copy_inputs(*owner);
        const auto steps = memberwise_copy_steps(*owner);

        bool declared_const = true;
        if (auto source = copy->copy_source_parameter()) {
            const auto declared = type::canonical(source->get_type());
            if (declared && type::is_reference(declared)) declared_const = type::is_const(declared->get_subtype());
        }

        using plan_map = std::map<generated_copy_step_key, context::generated_copy_leaf_plan>;
        const auto build = [&](bool form_const, plan_map& plan, std::string& why) {
            plan.clear();
            for (const auto& step : steps) {
                if (!step.construct) continue;
                auto leaf = memberwise_copy_leaf(step.value_type);
                if (!leaf) continue;
                // A const member is read through a const source whatever the source form is.
                const bool step_const = form_const || step.const_member;
                auto selection = select_generated_copy_leaf(leaf, step_const, copy);
                if (!selection.callee) {
                    why = "sub-object '" + step.field + "' of type '" + leaf->get_short_name() + "': " + selection.reason;
                    return false;
                }
                plan[step.key] = {std::move(selection.callee), step_const, step.field};
            }
            return true;
        };

        plan_map plan;
        std::string reason;
        bool form_const = declared_const;
        bool available = false;
        if (copy->is_copy_source_form_flexible()) {
            // One const-source form when every sub-object accepts it, else one mutable form.
            form_const = true;
            available = build(true, plan, reason);
            if (!available) {
                std::string mutable_reason;
                form_const = false;
                available = build(false, plan, mutable_reason);
                if (!available) reason += "; a mutable source form is not viable either (" + mutable_reason + ")";
            }
        } else {
            available = build(declared_const, plan, reason);
        }

        if (!available) {
            copy->set_aliasing(function::function_aliasing::DELETE);
            copy->set_copy_unavailable_reason(reason);
        } else {
            if (copy->is_copy_source_form_flexible() && !form_const) {
                if (auto source = copy->copy_source_parameter())
                    source->set_type(owner->get_struct_type()->get_reference());
                copy->update_mangled_name();
            }
            _context->_generated_copy_plans[copy.get()] = std::move(plan);
            // Only the chosen complete form is promoted: its selected recipe bodies are typed.
            _deferred_plan_work.push_back([this, copy] { promote_generated_copy_plan(copy); });
        }
        _copy_plans[copy.get()] = copy_plan_state::planned;

        const auto siblings = ordinary_copy_constructors(*owner);
        const bool owner_settled = std::all_of(siblings.begin(), siblings.end(),
            [&](const std::shared_ptr<constructor>& sibling) {
                if (!sibling->is_memberwise_copy()) return true;
                auto state = _copy_plans.find(sibling.get());
                return state != _copy_plans.end() && state->second == copy_plan_state::planned;
            });
        if (owner_settled) settle_generated_assignment(owner);
    }
    flush_deferred_plan_work();
}

void type_reference_resolver::settle_generated_assignment(const std::shared_ptr<aggregate>& owner) {
    std::shared_ptr<constructor> const_copy, mutable_copy;
    for (const auto& copy : ordinary_copy_constructors(*owner)) {
        auto source = copy->copy_source_parameter();
        if (!source) continue;
        const auto declared = type::canonical(source->get_type());
        if (!declared || !type::is_reference(declared)) continue;
        auto& slot = type::is_const(declared->get_subtype()) ? const_copy : mutable_copy;
        if (!slot) slot = copy;
    }
    // The generated assignment follows the copy of its own source form: it is only
    // unavailable when neither form can be copied.
    std::shared_ptr<constructor> chosen;
    if (const_copy && !const_copy->is_deleted()) chosen = const_copy;
    else if (mutable_copy && !mutable_copy->is_deleted()) chosen = mutable_copy;

    for (const auto& fn : owner->get_functions("__operator_aS_")) {
        if (!fn || !fn->is_compiler_generated() || fn->parameters().size() != 1) continue;
        if (!chosen) {
            fn->set_aliasing(function::function_aliasing::DELETE);
            continue;
        }
        const bool want_const = chosen == const_copy;
        auto struct_type = owner->get_struct_type();
        const auto current = type::canonical(fn->parameters().back()->get_type());
        const bool is_const_now = current && type::is_reference(current) && type::is_const(current->get_subtype());
        if (is_const_now == want_const) continue;
        fn->parameters().back()->set_type(
            want_const ? struct_type->get_const()->get_reference() : struct_type->get_reference());
        fn->update_mangled_name();
    }
}

void type_reference_resolver::promote_generated_copy_plan(const std::shared_ptr<constructor>& copy) {
    auto plan = _context->_generated_copy_plans.find(copy.get());
    if (plan == _context->_generated_copy_plans.end()) return;
    for (auto& [key, leaf] : plan->second) {
        auto concrete = promote_constructor_probe(leaf.callee);
        if (!concrete) {
            throw_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_AMBIGUOUS),
                copy->get_owner() ? copy->get_owner()->get_first_lexeme() : copy->get_first_lexeme(),
                "Cannot instantiate the selected member-template constructor for sub-object '{}' of '{}'",
                {leaf.label, copy->get_owner() ? copy->get_owner()->get_short_name() : std::string{"?"}});
        }
        leaf.callee = std::move(concrete);
    }
}

void type_reference_resolver::ensure_generated_copies_planned(const aggregate& agg) {
    if (agg.is_template() || agg.is_imported()) return;
    for (const auto& copy : ordinary_copy_constructors(agg)) {
        if (copy->is_memberwise_copy()) plan_generated_copy(copy);
    }
}

bool type_reference_resolver::plan_generated_copies(const std::shared_ptr<aggregate>& agg) {
    if (!agg || agg->is_template() || agg->is_imported()) return false;
    bool changed = false;
    const auto copies = ordinary_copy_constructors(*agg);
    for (const auto& copy : copies) {
        if (copy->is_memberwise_copy() && !_copy_plans.contains(copy.get())) {
            plan_generated_copy(copy);
            changed = true;
        }
    }
    if (!copies.empty() && std::all_of(copies.begin(), copies.end(), [&](const auto& copy) {
            if (!copy->is_memberwise_copy()) return true;
            auto state = _copy_plans.find(copy.get());
            return state != _copy_plans.end() && state->second == copy_plan_state::planned;
        })) {
        settle_generated_assignment(agg);
    }
    const auto children = agg->get_children();
    for (const auto& child : children) {
        if (auto nested = std::dynamic_pointer_cast<aggregate>(child)) {
            if (plan_generated_copies(nested)) changed = true;
        }
    }
    return changed;
}

bool type_reference_resolver::plan_unit_generated_copies() {
    bool changed = false;
    const auto walk_aggregate = [&](const auto& self, const std::shared_ptr<aggregate>& agg) -> void {
        if (!agg || agg->is_template()) return;
        if (plan_generated_copies(agg)) changed = true;
        if (plan_generated_union_copy_edges(agg)) changed = true;
        for (const auto& child : agg->get_children()) {
            if (auto nested = std::dynamic_pointer_cast<aggregate>(child)) self(self, nested);
        }
    };
    const auto walk = [&](const auto& self, const std::shared_ptr<ns>& scope) -> void {
        const auto children = scope->get_children();
        for (const auto& child : children) {
            if (auto nested_ns = std::dynamic_pointer_cast<ns>(child)) {
                self(self, nested_ns);
            } else if (auto agg = std::dynamic_pointer_cast<aggregate>(child)) {
                walk_aggregate(walk_aggregate, agg);
            }
        }
    };
    walk(walk, _unit.get_root_namespace());
    return changed;
}

const context::union_payload_copy_plan& type_reference_resolver::plan_union_payload_copy(
    const std::shared_ptr<aggregate>& agg, bool source_const) {
    const auto key = std::make_pair(static_cast<const aggregate*>(agg.get()), source_const);
    if (auto found = _context->_union_payload_copy_plans.find(key); found != _context->_union_payload_copy_plans.end())
        return found->second;
    // A template payload is ready before its constructors are counted: a missing copy is never
    // cached for an owner whose generated or declared copies are not synthesized yet.
    ensure_template_type_ready(agg->get_struct_type(), *agg);
    context::union_payload_copy_plan plan;
    plan.has_copy = !ordinary_copy_constructors(*agg).empty();
    if (plan.has_copy) plan.callee = select_generated_copy_leaf(agg, source_const, nullptr).callee;
    return _context->_union_payload_copy_plans.emplace(key, std::move(plan)).first->second;
}

void type_reference_resolver::promote_union_payload_copy(const std::shared_ptr<aggregate>& agg, bool source_const) {
    auto& entry = _context->_union_payload_copy_plans.at(
        std::make_pair(static_cast<const aggregate*>(agg.get()), source_const));
    if (entry.promoted || !entry.callee) return;
    entry.promoted = true;
    ++_union_copy_promotions;
    // Only a selected copy reached by an accessible edge is typed: unselected recipes never are.
    auto concrete = promote_constructor_probe(entry.callee);
    if (!concrete) {
        throw_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_AMBIGUOUS),
            agg->get_first_lexeme(),
            "Cannot instantiate the selected member-template constructor copying a union payload '{}'",
            {agg->get_short_name()});
    }
    entry.callee = std::move(concrete);
}

bool type_reference_resolver::plan_generated_union_copy_edges(const std::shared_ptr<aggregate>& agg) {
    if (!agg || agg->is_template() || agg->is_imported()) return false;
    auto wrapped = scalar_union_wrapper(agg, _unit.get_root_namespace());
    if (!wrapped) return false;
    const auto before = _union_copy_promotions;
    // A generated wrapper copy copies the active payload from its own source form; the lexical
    // context of the access is the generated function itself.
    for (const auto& copy : ordinary_copy_constructors(*agg)) {
        if (!copy->is_compiler_generated() || copy->is_deleted()) continue;
        auto source = copy->copy_source_parameter();
        if (!source) continue;
        const auto declared = type::canonical(source->get_type());
        if (!declared || !type::is_reference(declared)) continue;
        check_union_payload_copy_contract(wrapped->get_struct_type(), type::is_const(declared->get_subtype()),
                                          {}, copy, false);
    }
    for (const auto& assignment : agg->get_functions("__operator_aS_")) {
        if (!assignment || !assignment->is_compiler_generated() || assignment->is_deleted()) continue;
        check_union_payload_copy_contract(wrapped->get_struct_type(), true, {}, assignment, false);
    }
    return _union_copy_promotions != before;
}

void type_reference_resolver::synthesize_instantiated_memberwise_copy(aggregate& agg) {
    if (agg.is_template() || agg.is_imported()) return;
    const auto nested_children = agg.get_children();
    for (const auto& child : nested_children) {
        if (auto nested = std::dynamic_pointer_cast<aggregate>(child)) {
            synthesize_instantiated_memberwise_copy(*nested);
        }
    }
    auto agg_type = agg.get_struct_type();
    if (!agg_type || !(agg.is_struct() || agg.is_class())) return;

    // Member and base types are classified below: they must be fully declared first.
    for (const auto& bs : agg.get_bases()) {
        if (bs.base && bs.base->get_struct_type()) ensure_template_type_ready(bs.base->get_struct_type(), agg);
    }
    for (const auto& [name, var] : agg.variables()) {
        if (name.rfind("__", 0) == 0 || !var || !var->get_type()) continue;
        ensure_template_type_ready(var->get_type(), agg);
    }

    auto copies = ordinary_copy_constructors(agg);
    for (const auto& declared : copies) {
        if (declared->is_defaulted()) declared->set_copy_constructor(true);
    }
    if (copies.empty()) copies.push_back(nullptr);
    for (const auto& existing : copies) {
        if (existing && !existing->is_deleted() && !existing->is_memberwise_copy()
            && (existing->is_defaulted() || (agg.is_class() && existing->is_compiler_generated()))) {
            if (auto cls = find_subobject_class_without_copy(agg, _unit.get_root_namespace())) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                    agg.get_first_lexeme(),
                    "Type '{}' cannot have a generated copy constructor: it contains class '{}' by value, "
                    "which has no copy constructor; declare a defaulted copy constructor ('{}(other: const {}&) -> default;') "
                    "or annotate it with @CopyConstructor",
                    {agg.get_short_name(), cls->get_short_name(), cls->get_short_name(), cls->get_short_name()});
            }
        }
        if (generated_copy_duplicates_imported_state(agg, existing)) {
            if (existing->is_defaulted()) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                    agg.get_first_lexeme(),
                    "Type '{}' cannot have a generated copy constructor: an imported sub-object holds "
                    "private state that cannot be copied bytewise; declare a copy constructor",
                    {agg.get_short_name()});
            }
            forbid_generated_copy(agg, *existing);
            continue;
        }
        if (!aggregate_needs_memberwise_copy(agg, existing)) continue;

        if (existing) {
            // Upgrade in place: the instance already owns the declaration other code may reference.
            bool declared_clause = false;
            if (auto ast = existing->get_ast_function_decl()) declared_clause = ast->has_throws_clause;
            existing->set_memberwise_copy(true);
            existing->set_copy_constructor(true);
            existing->set_analyses_copy_throws(true);
            existing->set_copy_throws_declared(
                declared_clause || existing->has_throws_spec() || existing->is_throws_spec_unknown());
            existing->set_copy_source_form_flexible(agg.is_struct() && !existing->is_defaulted());
            continue;
        }

        auto copy_ctor = constructor::make_shared(agg.shared_as<aggregate>());
        copy_ctor->set_compiler_generated(true);
        copy_ctor->set_copy_constructor(true);
        copy_ctor->set_memberwise_copy(true);
        copy_ctor->set_copy_throws_declared(false);
        copy_ctor->set_analyses_copy_throws(true);
        copy_ctor->set_copy_source_form_flexible(agg.is_struct());
        copy_ctor->append_parameter("other", agg_type->get_const()->get_reference());
        agg._constructors.push_back(copy_ctor);
        agg._children.push_back(copy_ctor);
        symbol_resolver symbols(*this, _context, _unit);
        copy_ctor->accept(symbols);
        aggregate_type_resolver declarations(*this, _context, _unit);
        copy_ctor->accept(declarations);
        signature_resolver signatures(*this, _context, _unit);
        copy_ctor->accept(signatures);
        copy_ctor->update_mangled_name();
    }
}

std::string format_user_type(const std::shared_ptr<type>& t) {
    if (!t) return "<unknown>";
    if (auto ct = std::dynamic_pointer_cast<const_type>(t)) {
        return "const " + format_user_type(ct->get_subtype());
    }
    if (auto rt = std::dynamic_pointer_cast<reference_type>(t)) {
        return format_user_type(rt->get_subtype()) + "&";
    }
    if (auto lt = std::dynamic_pointer_cast<link_type>(t)) {
        return format_user_type(lt->get_subtype()) + "+";
    }
    if (auto pt = std::dynamic_pointer_cast<pointer_type>(t)) {
        return format_user_type(pt->get_subtype()) + "*";
    }
    if (auto vt = std::dynamic_pointer_cast<view_type>(t)) {
        return format_user_type(vt->get_subtype()) + "?";
    }
    if (auto ot = std::dynamic_pointer_cast<owner_type>(t)) {
        return format_user_type(ot->get_subtype()) + "!";
    }
    if (auto dt = std::dynamic_pointer_cast<drain_type>(t)) {
        return format_user_type(dt->get_subtype()) + "#";
    }
    if (auto sat = std::dynamic_pointer_cast<sized_array_type>(t)) {
        return format_user_type(sat->get_subtype()) + "[" + std::to_string(sat->get_size()) + "]";
    }
    if (auto at = std::dynamic_pointer_cast<array_type>(t)) {
        return format_user_type(at->get_subtype()) + "[]";
    }
    if (auto ut = std::dynamic_pointer_cast<unresolved_type>(t)) {
        if (ut->is_resolved()) {
            return format_user_type(ut->get_resolved());
        }
        std::string n = ut->type_id().to_string();
        if (n.rfind("::", 0) == 0) n = n.substr(2);
        return n;
    }
    if (auto uct = std::dynamic_pointer_cast<unresolved_callable_type>(t)) {
        if (uct->is_resolved()) {
            return format_user_type(uct->get_resolved());
        }
        std::ostringstream stm;
        switch (uct->get_addresser()) {
            case callable_type::addresser::none:      break;
            case callable_type::addresser::pointer:   stm << "*"; break;
            case callable_type::addresser::view:      stm << "?"; break;
            case callable_type::addresser::link:      stm << "+"; break;
            case callable_type::addresser::reference: stm << "&"; break;
            case callable_type::addresser::owner:     stm << "!"; break;
        }
        stm << "(";
        const auto& params = uct->parameter_types();
        for (size_t i = 0; i < params.size(); ++i) {
            if (i > 0) stm << ", ";
            stm << format_user_type(params[i]);
        }
        stm << ")";
        if (uct->get_return_type()) {
            stm << ":" << format_user_type(uct->get_return_type());
        }
        return stm.str();
    }
    if (auto callt = std::dynamic_pointer_cast<callable_type>(t)) {
        std::ostringstream stm;
        switch (callt->get_addresser()) {
            case callable_type::addresser::none:      break;
            case callable_type::addresser::pointer:   stm << "*"; break;
            case callable_type::addresser::view:      stm << "?"; break;
            case callable_type::addresser::link:      stm << "+"; break;
            case callable_type::addresser::reference: stm << "&"; break;
            case callable_type::addresser::owner:     stm << "!"; break;
        }
        stm << "(";
        const auto& params = callt->get_parameter_types();
        for (size_t i = 0; i < params.size(); ++i) {
            if (i > 0) stm << ", ";
            stm << format_user_type(params[i]);
        }
        stm << ")";
        if (callt->get_return_type()) {
            stm << ":" << format_user_type(callt->get_return_type());
        }
        return stm.str();
    }
    if (auto st = std::dynamic_pointer_cast<struct_type>(t)) {
        if (auto agg = st->get_struct()) {
            if (agg->has_tpl_args()) {
                std::string res = agg->get_tpl_base_name() + "<";
                const auto& targs = agg->get_tpl_args();
                for (size_t i = 0; i < targs.size(); ++i) {
                    if (i > 0) res += ", ";
                    if (targs[i].is_type()) {
                        res += format_user_type(targs[i].type_arg);
                    } else if (targs[i].is_pack()) {
                        for (size_t pi = 0; pi < targs[i].pack_types.size(); ++pi) {
                            if (pi > 0) res += ", ";
                            res += format_user_type(targs[i].pack_types[pi]);
                        }
                    } else if (targs[i].value_arg.has_value()) {
                        std::visit([&res](auto&& v) {
                            using T = std::decay_t<decltype(v)>;
                            if constexpr (std::is_same_v<T, std::monostate>) res += "void";
                            else if constexpr (std::is_same_v<T, std::nullptr_t>) res += "null";
                            else if constexpr (std::is_same_v<T, bool>) res += (v ? "true" : "false");
                            else if constexpr (std::is_same_v<T, std::string>) res += "\"" + v + "\"";
                            else if constexpr (std::is_same_v<T, char>) res += "'" + std::string(1, v) + "'";
                            else if constexpr (std::is_arithmetic_v<T>) res += k::numeric_to_string(v);
                            else res += "?";
                        }, *targs[i].value_arg);
                    }
                }
                res += ">";
                return res;
            }
            return agg->get_short_name();
        }
        std::string s = st->to_string();
        if (s.rfind("struct:", 0) == 0) s = s.substr(7);
        return s;
    }
    if (auto et = std::dynamic_pointer_cast<enum_type>(t)) {
        if (auto e = et->get_enumeration()) return e->get_short_name();
    }
    std::string raw = t->to_string();
    if (raw.rfind("struct:", 0) == 0) raw = raw.substr(7);
    return raw;
}

static std::string format_function_source_name(const function& fn) {
    auto name = fn.has_tpl_args() ? fn.get_tpl_base_name() : fn.get_short_name();
    if (fn.is_operator() && !k::op::is_cast_operator(name)) {
        return "operator" + k::op::get_operator_symbol(name);
    }
    return name;
}

std::string format_function_display_name(const std::shared_ptr<function>& fn) {
    if (!fn) return "<unknown>";
    std::string name = format_function_source_name(*fn);
    if (fn->has_tpl_args()) {
        name += "<";
        const auto& targs = fn->get_tpl_args();
        for (size_t i = 0; i < targs.size(); ++i) {
            if (i > 0) name += ", ";
            if (targs[i].is_type()) {
                name += format_user_type(targs[i].type_arg);
            } else if (targs[i].is_pack()) {
                for (size_t pi = 0; pi < targs[i].pack_types.size(); ++pi) {
                    if (pi > 0) name += ", ";
                    name += format_user_type(targs[i].pack_types[pi]);
                }
            } else if (targs[i].value_arg.has_value()) {
                std::visit([&name](auto&& v) {
                    using T = std::decay_t<decltype(v)>;
                    if constexpr (std::is_same_v<T, std::monostate>) name += "void";
                    else if constexpr (std::is_same_v<T, std::nullptr_t>) name += "null";
                    else if constexpr (std::is_same_v<T, bool>) name += (v ? "true" : "false");
                    else if constexpr (std::is_same_v<T, std::string>) name += "\"" + v + "\"";
                    else if constexpr (std::is_same_v<T, char>) name += "'" + std::string(1, v) + "'";
                    else if constexpr (std::is_arithmetic_v<T>) name += k::numeric_to_string(v);
                    else name += "?";
                }, *targs[i].value_arg);
            }
        }
        name += ">";
    }

    if (fn->is_member()) {
        if (auto agg = fn->parent<aggregate>()) {
            std::string agg_name;
            if (agg->get_struct_type()) {
                agg_name = format_user_type(agg->get_struct_type());
            } else if (agg->has_tpl_args()) {
                agg_name = agg->get_tpl_base_name() + "<";
                const auto& targs = agg->get_tpl_args();
                for (size_t i = 0; i < targs.size(); ++i) {
                    if (i > 0) agg_name += ", ";
                    if (targs[i].is_type()) agg_name += format_user_type(targs[i].type_arg);
                }
                agg_name += ">";
            } else {
                agg_name = agg->get_short_name();
            }
            return agg_name + "::" + name;
        }
    }
    return name;
}

std::string format_function_signature(const std::shared_ptr<function>& fn) {
    if (!fn) return "<unknown>";
    std::string sig = format_function_display_name(fn) + "(";
    const auto& params = fn->parameters();
    for (size_t i = 0; i < params.size(); ++i) {
        if (i > 0) sig += ", ";
        if (!params[i]->get_short_name().empty()) {
            sig += params[i]->get_short_name() + " : ";
        }
        sig += format_user_type(params[i]->get_type());
    }
    sig += ")";
    if (fn->has_return_type()) {
        sig += " : " + format_user_type(fn->get_return_type());
    }
    if (fn->is_const_member()) {
        sig += " const";
    }
    return sig;
}

std::string format_template_function_signature(const std::shared_ptr<function>& fn) {
    if (!fn) return "<unknown>";
    std::string name = format_function_source_name(*fn);
    if (auto* ti = fn->get_tpl_info()) {
        name += "<";
        for (size_t i = 0; i < ti->params.size(); ++i) {
            if (i > 0) name += ", ";
            name += ti->params[i].name;
        }
        name += ">";
    }
    if (fn->is_member()) {
        if (auto agg = fn->parent<aggregate>()) {
            std::string agg_name;
            if (agg->get_struct_type()) {
                agg_name = format_user_type(agg->get_struct_type());
            } else if (agg->has_tpl_args()) {
                agg_name = agg->get_tpl_base_name() + "<";
                const auto& targs = agg->get_tpl_args();
                for (size_t i = 0; i < targs.size(); ++i) {
                    if (i > 0) agg_name += ", ";
                    if (targs[i].is_type()) agg_name += format_user_type(targs[i].type_arg);
                }
                agg_name += ">";
            } else {
                agg_name = agg->get_short_name();
            }
            name = agg_name + "::" + name;
        }
    }
    std::string sig = name + "(";
    const auto& params = fn->parameters();
    for (size_t i = 0; i < params.size(); ++i) {
        if (i > 0) sig += ", ";
        if (!params[i]->get_short_name().empty()) {
            sig += params[i]->get_short_name() + " : ";
        }
        sig += format_user_type(params[i]->get_type());
    }
    sig += ")";
    if (fn->has_return_type()) {
        sig += " : " + format_user_type(fn->get_return_type());
    }
    if (fn->is_const_member()) {
        sig += " const";
    }
    return sig;
}

type_reference_resolver::FunctionCandidate
/**
 * Choose the best-matching function among candidates given arguments.
 */
type_reference_resolver::get_best_matching_function(
        const std::vector<std::shared_ptr<function>>& candidates,
        const std::vector<std::shared_ptr<expression>>& args,
        const std::shared_ptr<expression>& this_expr,
        const std::vector<std::shared_ptr<expression>>* direct_args,
        const std::string& callee_name,
        const lex::opt_any_lexeme& call_lexeme,
        const std::vector<std::pair<std::shared_ptr<function>, std::string>>& rejected_tpl_candidates,
        const tpl_info::generic_usage_descriptor* static_usage)
{
    struct CandInfo {
        std::shared_ptr<function> func;
        std::vector<std::shared_ptr<expression>> adapted_args;
        cast_weight score;
        bool is_unified;
        std::shared_ptr<expression> this_for_unified;
        int preference;
        size_t defaults_used;
        bool is_template;
    };

    std::vector<CandInfo> valid;

    const auto build_concrete_member_param_types = [&](const std::shared_ptr<function>& func)
            -> std::vector<std::shared_ptr<type>>
    {
        std::vector<std::shared_ptr<type>> result;
        if (!func) return result;

        const auto* usage = static_usage ? static_usage : find_generic_usage_for_receiver(this_expr);
        if (!usage || usage->type_bindings.empty()) return result;

        auto ast_decl = func->get_ast_function_decl();
        if (!ast_decl) {
            // Imported generic: the declared signature only exists in its KDI metadata.
            std::vector<std::shared_ptr<type>> imported_params;
            std::shared_ptr<type> imported_return;
            if (concrete_generic_signature(*func, *usage, imported_params, imported_return)) {
                return imported_params;
            }
            return result;
        }

        result.reserve(func->parameters().size());

        type_substitution_map subst;
        for (const auto& [name, bound] : usage->type_bindings) {
            if (bound) subst[name] = bound;
        }
        if (subst.empty()) return {};

        for (size_t i = 0; i < func->parameters().size(); ++i) {
            auto fallback = func->parameters()[i] ? func->parameters()[i]->get_type() : nullptr;
            std::shared_ptr<type> resolved = fallback;

            if (i < ast_decl->params.size() && ast_decl->params[i] && ast_decl->params[i]->type) {
                auto declared = _context->from_type_specifier(*ast_decl->params[i]->type);
                if (declared) {
                    auto specialized = substitute_type(declared, subst);
                    if (specialized) {
                        auto concrete = _context->resolve_type(specialized);
                        if (concrete && !type::contains_unresolved(concrete) && type::is_resolved(concrete)) {
                            resolved = concrete;
                        } else if (!type::contains_unresolved(specialized)) {
                            resolved = specialized;
                        }
                    }
                }
            }

            result.push_back(resolved);
        }

        return result;
    };

    auto score_with_defaults = [&](const std::vector<std::shared_ptr<expression>>& exprs,
                                   const std::vector<std::shared_ptr<parameter>>& params,
                                   const std::vector<std::shared_ptr<type>>* concrete_param_types,
                                   size_t offset = 0, bool adapt = false)
            -> std::pair<cast_weight, std::vector<std::shared_ptr<expression>>>
    {
        const auto get_param_type = [&](size_t index) -> std::shared_ptr<type> {
            if (concrete_param_types && index < concrete_param_types->size() && (*concrete_param_types)[index]) {
                return (*concrete_param_types)[index];
            }
            if (!params[index]) return nullptr;
            // Callable signatures are deferred by the signature pre-pass. Resolve
            // the declaration before scoring, without visiting its body/defaults.
            resolve_parameter_type(*params[index]);
            return params[index]->get_type();
        };

        const size_t n_params = params.size() - offset;
        const size_t n_exprs  = exprs.size();

        // Check if last param is varargs
        bool last_is_varargs = (n_params > 0) && params.back()->is_varargs();

        if (last_is_varargs) {
            // Fixed params = all except the last (varargs) param
            const size_t n_fixed = n_params - 1;
            // Must have at least enough args for fixed params
            if (n_exprs < n_fixed) {
                for (size_t i = n_exprs; i < n_fixed; ++i)
                    if (!params[offset + i]->has_default_expr()) return {CAST_IMPOSSIBLE, {}};
            }

            cast_weight max_w = CAST_NONE;
            std::vector<std::shared_ptr<expression>> adapted;

            // Score fixed params
            size_t fixed_provided = std::min(n_exprs, n_fixed);
            for (size_t i = 0; i < fixed_provided; ++i) {
                auto target_type = get_param_type(offset + i);
                auto w = compute_cast_weight(exprs[i], target_type);
                if (w == CAST_IMPOSSIBLE) return {CAST_IMPOSSIBLE, {}};
                if (w > max_w) max_w = w;
                auto a = adapt ? adapt_type(exprs[i], target_type) : nullptr;
                adapted.push_back(a ? a : exprs[i]);
            }
            // Fill defaults for missing fixed params
            for (size_t i = fixed_provided; i < n_fixed; ++i)
                if (adapt) adapted.push_back(params[offset + i]->get_default_expr()->clone());

            // Score varargs trailing arguments
            size_t n_varargs_exprs = (n_exprs > n_fixed) ? (n_exprs - n_fixed) : 0;
            auto varargs_param_type = get_param_type(params.size() - 1); // T[]& or T[] (array_type)
            // Unwrap reference if parameter type is ref<T[]>
            if (type::is_reference(varargs_param_type))
                varargs_param_type = varargs_param_type->get_subtype();
            auto varargs_elem_type = varargs_param_type ? varargs_param_type->get_subtype() : nullptr; // T

            if (!varargs_elem_type) return {CAST_IMPOSSIBLE, {}};

            if (n_varargs_exprs == 1) {
                // Check if passing a single array directly (exact match to T[] or ref<T[]>)
                // Try against the original (possibly ref-wrapped) param type first
                auto orig_param_type = get_param_type(params.size() - 1);
                auto w_direct = compute_cast_weight(exprs[n_fixed], orig_param_type);
                if (w_direct == CAST_IMPOSSIBLE) {
                    // Also try against the unwrapped array type
                    w_direct = compute_cast_weight(exprs[n_fixed], varargs_param_type);
                }
                if (w_direct != CAST_IMPOSSIBLE) {
                    if (w_direct > max_w) max_w = w_direct;
                    auto a = adapt ? adapt_type(exprs[n_fixed], orig_param_type) : nullptr;
                    if (adapt && !a) a = adapt_type(exprs[n_fixed], varargs_param_type);
                    adapted.push_back(a ? a : exprs[n_fixed]);
                    return {max_w, adapted};
                }
            }

            if (n_varargs_exprs == 0) {
                if (CAST_VARARGS_PACK > max_w) max_w = CAST_VARARGS_PACK;
            }

            // Score each trailing arg against the element type
            for (size_t i = n_fixed; i < n_exprs; ++i) {
                auto w = compute_cast_weight(exprs[i], varargs_elem_type);
                if (w == CAST_IMPOSSIBLE) return {CAST_IMPOSSIBLE, {}};
                if (w > max_w) max_w = w;
                auto a = adapt ? adapt_type(exprs[i], varargs_elem_type) : nullptr;
                adapted.push_back(a ? a : exprs[i]);
            }

            if (n_varargs_exprs > 0 && CAST_VARARGS_PACK > max_w) max_w = CAST_VARARGS_PACK;

            return {max_w, adapted};
        }

        // Non-varargs path (original logic)
        if (n_exprs > n_params) return {CAST_IMPOSSIBLE, {}};
        if (n_exprs < n_params) {
            for (size_t i = n_exprs; i < n_params; ++i)
                if (!params[offset + i]->has_default_expr()) return {CAST_IMPOSSIBLE, {}};
        }
        cast_weight max_w = CAST_NONE;
        std::vector<std::shared_ptr<expression>> adapted;
        for (size_t i = 0; i < n_exprs; ++i) {
            auto target_type = get_param_type(offset + i);
            auto w = compute_cast_weight(exprs[i], target_type);
            if (w == CAST_IMPOSSIBLE) return {CAST_IMPOSSIBLE, {}};
            if (w > max_w) max_w = w;
            auto a = adapt ? adapt_type(exprs[i], target_type) : nullptr;
            adapted.push_back(a ? a : exprs[i]);
        }
        for (size_t i = n_exprs; i < n_params; ++i)
            if (adapt) adapted.push_back(params[offset + i]->get_default_expr()->clone());
        return {max_w, adapted};
    };

    for (auto& func : candidates) {
        const auto& params = func->parameters();
        bool func_has_varargs = func->has_varargs();
        const auto concrete_member_param_types = build_concrete_member_param_types(func);
        const auto* member_param_types = concrete_member_param_types.empty() ? nullptr : &concrete_member_param_types;

        // ── Intrinsic magic: accept any arguments for intrinsic functions ────────
        // Intrinsic functions bypass normal parameter matching — they accept whatever
        // arguments the call site provides. The intrinsic codegen handler reads the
        // actual arguments directly.
        if (func->is_member() && !func->is_static() && this_expr && get_intrinsic_name(*func).has_value()) {
            // Dynamically add parameters matching the call-site argument types
            // so LLVM function signature matches.
            if (args.size() > params.size()) {
                for (size_t i = params.size(); i < args.size(); ++i) {
                    auto arg_type = args[i]->get_type();
                    if (arg_type) {
                        func->append_parameter("__intrinsic_arg_" + std::to_string(i), arg_type);
                    }
                }
            }
            // Re-read params after dynamic addition
            valid.push_back({func, args, CAST_NONE, false, nullptr, 0, 0, false});
            continue;
        }

        const bool func_is_tpl = func ? (func->is_instantiation() || func->has_tpl_args() || func->is_template()) : false;

        if (func->is_member() && !func->is_static() && this_expr) {
            auto owner_agg = func->parent<aggregate>();
            if (owner_agg && owner_agg->get_struct_type() && this_expr->get_type()) {
                auto st_type = owner_agg->get_struct_type();
                std::shared_ptr<type> owner_type = func->is_const_member() ? std::static_pointer_cast<type>(st_type->get_const()) : std::static_pointer_cast<type>(st_type);
                auto owner_ref = owner_type->get_reference();
                auto w_this = compute_cast_weight(this_expr, owner_ref);
                if (w_this == CAST_IMPOSSIBLE) {
                    continue;
                }
            }
            if (args.size() <= params.size() || func_has_varargs) {
                auto [w, adapted] = score_with_defaults(args, params, member_param_types, 0);
                if (w != CAST_IMPOSSIBLE) {
                    size_t def = (args.size() < params.size()) ? params.size() - args.size() : 0;
                    bool this_is_const = false;
                    if (this_expr && this_expr->get_type()) {
                        auto t = this_expr->get_type();
                        auto sub = type::is_reference(t) ? t->get_subtype() : t;
                        this_is_const = type::is_const(sub);
                    }
                    int pref = (!this_is_const && func->is_const_member()) ? 1 : 0;
                    valid.push_back({func, std::move(adapted), w, false, nullptr, pref, def, func_is_tpl});
                }
            }
        }

        // Plain free/static call form. Skipped for a pure member-of-object call
        // (this_expr set with no direct_args): there, a free function must consume
        // the receiver object via the unified-call path below — it cannot match as
        // a plain call that ignores the object (which would let an unrelated free
        // function of the same name spuriously compete, e.g. against an imported
        // template struct's member of identical name/arity).
        if ((!func->is_member() || func->is_static()) && (!this_expr || direct_args)) {
            const auto& b_args = direct_args ? *direct_args : args;
            if (b_args.size() <= params.size() || func_has_varargs) {
                auto [w, adapted] = score_with_defaults(b_args, params,
                    func->is_member() && static_usage ? member_param_types : nullptr, 0);
                if (w != CAST_IMPOSSIBLE) {
                    size_t def = (b_args.size() < params.size()) ? params.size() - b_args.size() : 0;
                    valid.push_back({func, std::move(adapted), w, false, nullptr, 1, def, func_is_tpl});
                }
            }
        }

        if ((!func->is_member() || func->is_static()) && this_expr && !params.empty()
            && (args.size() <= params.size() - 1 || func_has_varargs)) {
            resolve_parameter_type(*params[0]);
            auto first_param_type = params[0]->get_type();
            if (first_param_type) {
                auto w_this = compute_cast_weight(this_expr, first_param_type);
                if (w_this != CAST_IMPOSSIBLE) {
                    auto [w_rest, adapted_rest] = score_with_defaults(args, params, nullptr, 1);
                    if (w_rest != CAST_IMPOSSIBLE) {
                        cast_weight total = std::max(w_this, w_rest);
                        size_t def = (args.size() < params.size() - 1) ? (params.size() - 1) - args.size() : 0;
                        int pref = 3;
                        if (func->is_member() && func->is_static()) {
                            auto func_agg = func->parent<aggregate>();
                            auto recv_agg = [&]() -> std::shared_ptr<aggregate> {
                                if (!this_expr || !this_expr->get_type()) return nullptr;
                                auto t = this_expr->get_type();
                                auto sub = type::canonical(type::remove_const(
                                    (type::is_reference(t) || type::is_drain(t) || type::is_owner(t) ||
                                     type::is_pointer(t) || type::is_view(t) || type::is_link(t))
                                    ? t->get_subtype() : t));
                                while (sub && (type::is_reference(sub) || type::is_drain(sub) || type::is_owner(sub) ||
                                               type::is_pointer(sub) || type::is_view(sub) || type::is_link(sub))) {
                                    sub = type::canonical(type::remove_const(sub->get_subtype()));
                                }
                                if (auto st_t = std::dynamic_pointer_cast<struct_type>(sub)) {
                                    return st_t->get_struct();
                                }
                                return nullptr;
                            }();
                            if (recv_agg && func_agg) {
                                if (recv_agg.get() == func_agg.get() || recv_agg->is_derived_from(func_agg)) {
                                    pref = 2;
                                } else if (func_agg->is_template() || func_agg->has_tpl_args()) {
                                    std::string target_base = func_agg->has_tpl_args() ? func_agg->get_tpl_base_name() : func_agg->get_short_name();
                                    std::function<bool(const std::shared_ptr<aggregate>&)> match_base;
                                    match_base = [&](const std::shared_ptr<aggregate>& cur) -> bool {
                                        if (!cur) return false;
                                        std::string cur_base = cur->has_tpl_args() ? cur->get_tpl_base_name() : cur->get_short_name();
                                        if (cur_base == target_base) return true;
                                        for (const auto& bs : cur->get_bases()) {
                                            if (bs.base && match_base(bs.base)) return true;
                                        }
                                        return false;
                                    };
                                    if (match_base(recv_agg)) pref = 2;
                                }
                            }
                        }
                        valid.push_back({func, std::move(adapted_rest), total, true,
                                         this_expr, pref, def, func_is_tpl});
                    }
                }
            }
        }
    }

    if (valid.empty()) {
        if (candidates.size() == 1 && candidates.front()) {
            auto fn = candidates.front();
            const auto& params = fn->parameters();
            const auto& b_args = direct_args ? *direct_args : args;

            // Member-call shape-compatible fallback.
            if (fn->is_member() && !fn->is_static() && this_expr
                && (args.size() <= params.size() || fn->has_varargs())) {
                auto [w, ignored] = score_with_defaults(args, params, nullptr, 0);
                if (w != CAST_IMPOSSIBLE) {
                    return {fn, score_with_defaults(args, params, nullptr, 0, true).second, false, nullptr};
                }
            }

            // Direct/free/static shape-compatible fallback.
            if ((!fn->is_member() || fn->is_static())
                && (b_args.size() <= params.size() || fn->has_varargs())) {
                auto [w, ignored] = score_with_defaults(b_args, params, nullptr, 0);
                if (w != CAST_IMPOSSIBLE) {
                    return {fn, score_with_defaults(b_args, params, nullptr, 0, true).second, false, nullptr};
                }
            }
        }

        std::string fname;
        if (!callee_name.empty()) {
            fname = callee_name;
        } else if (!candidates.empty() && candidates.front()) {
            fname = format_function_display_name(candidates.front());
        } else {
            fname = "<unknown>";
        }

        lex::opt_any_lexeme fn_lexeme = call_lexeme;
        if (!fn_lexeme && !candidates.empty()) {
            if (auto ast_fd = candidates.front()->get_ast_function_decl()) fn_lexeme = lex::any_lexeme{ast_fd->name};
        }

        std::string args_str;
        for (size_t i = 0; i < args.size(); ++i) {
            if (i > 0) args_str += ", ";
            args_str += format_user_type(args[i] ? args[i]->get_type() : nullptr);
        }

        auto missing = std::find_if(rejected_tpl_candidates.begin(), rejected_tpl_candidates.end(),
            [](const auto& candidate) {
                return candidate.second.find("unresolved bound '") != std::string::npos;
            });
        auto diag = missing != rejected_tpl_candidates.end()
            ? k::log::diagnostic::make_error(
                static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_NO_MATCH),
                "No viable overload found for '{}': {}", {fname, missing->second})
            : k::log::diagnostic::make_error(
                static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_NO_MATCH),
                "No viable overload found for '{}' with argument(s) of type '({})': "
                "none of the {} candidate(s) can be called with the provided arguments",
                {fname, args_str, std::to_string(candidates.size())});

        if (fn_lexeme) {
            diag.at(*fn_lexeme);
        }

        for (const auto& cand : candidates) {
            if (!cand) continue;
            std::string cand_sig = format_function_signature(cand);
            const auto& params = cand->parameters();
            if (args.size() > params.size() && !cand->has_varargs()) {
                diag.add_note("candidate: {} — too many arguments provided (expected at most {}, got {})",
                              {cand_sig, std::to_string(params.size()), std::to_string(args.size())});
            } else if (args.size() < params.size()) {
                size_t min_required = 0;
                for (const auto& p : params) {
                    if (!p->has_default_expr()) ++min_required;
                }
                if (args.size() < min_required) {
                    diag.add_note("candidate: {} — too few arguments provided (expected at least {}, got {})",
                                  {cand_sig, std::to_string(min_required), std::to_string(args.size())});
                }
            } else {
                std::string mismatch_detail;
                for (size_t i = 0; i < args.size() && i < params.size(); ++i) {
                    auto ptype = params[i]->get_type();
                    auto w = compute_cast_weight(args[i], ptype);
                    if (w == CAST_IMPOSSIBLE) {
                        if (!mismatch_detail.empty()) mismatch_detail += "; ";
                        mismatch_detail += "argument " + std::to_string(i + 1) + " of type '" +
                                           format_user_type(args[i]->get_type()) +
                                           "' cannot be converted to expected parameter type '" +
                                           format_user_type(ptype) + "'";
                    }
                }
                if (!mismatch_detail.empty()) {
                    diag.add_note("candidate: {} — {}", {cand_sig, mismatch_detail});
                } else {
                    diag.add_note("candidate: {}", {cand_sig});
                }
            }
        }

        for (const auto& [tpl_cand, reason] : rejected_tpl_candidates) {
            if (!tpl_cand) continue;
            std::string tpl_sig = format_template_function_signature(tpl_cand);
            diag.add_note("candidate template: {} — {}", {tpl_sig, reason});
        }

        logger_relay::report(diag);
        throw resolution_error(std::move(diag));
    }

    cast_weight best_score = CAST_IMPOSSIBLE;
    size_t best_def = std::numeric_limits<size_t>::max();
    int best_pref = 999;
    bool best_is_tpl = true;
    for (auto& c : valid) {
        bool is_better = false;
        if (c.score < best_score) {
            is_better = true;
        } else if (c.score == best_score) {
            if (c.defaults_used < best_def) {
                is_better = true;
            } else if (c.defaults_used == best_def) {
                if (c.preference < best_pref) {
                    is_better = true;
                } else if (c.preference == best_pref) {
                    if (!c.is_template && best_is_tpl) {
                        is_better = true;
                    }
                }
            }
        }
        if (is_better) {
            best_score = c.score;
            best_def = c.defaults_used;
            best_pref = c.preference;
            best_is_tpl = c.is_template;
        }
    }

    std::vector<CandInfo*> best;
    for (auto& c : valid) {
        if (c.score == best_score && c.defaults_used == best_def && c.preference == best_pref && c.is_template == best_is_tpl)
            best.push_back(&c);
    }

    if (best.size() > 1) {
        std::string fname = best[0]->func ? format_function_display_name(best[0]->func) : "<unknown>";
        auto d = k::log::diagnostic::make_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_OVERLOAD_AMBIGUOUS),
            "Ambiguous call to '{}': {} equally viable overloads",
            {fname, std::to_string(best.size())});
        for (auto* c : best) {
            d.add_note("{} {}", {c->is_unified ? "[unified]" : "", format_function_signature(c->func)});
        }
        if (call_lexeme) d.at(*call_lexeme);
        logger_relay::report(d);
        throw resolution_error(std::move(d));
    }

    auto* b = best[0];
    const auto& selected_params = b->func->parameters();
    const auto concrete_param_types = build_concrete_member_param_types(b->func);
    const auto* param_types = b->func->is_member() && (!b->func->is_static() || static_usage)
        && !concrete_param_types.empty() ? &concrete_param_types : nullptr;
    const auto& selected_args = !b->is_unified && (!b->func->is_member() || b->func->is_static()) && direct_args
        ? *direct_args : args;
    if (b->func->is_member() && !b->func->is_static() && this_expr
        && get_intrinsic_name(*b->func).has_value()) {
        b->adapted_args.clear();
        for (size_t i = 0; i < selected_args.size(); ++i) {
            auto adapted = i < selected_params.size() && selected_params[i]->get_type()
                ? adapt_type(selected_args[i], selected_params[i]->get_type()) : nullptr;
            b->adapted_args.push_back(adapted ? adapted : selected_args[i]);
        }
    } else {
        auto [score, adapted] = score_with_defaults(selected_args, selected_params, param_types,
                                                     b->is_unified ? 1 : 0, true);
        b->adapted_args = std::move(adapted);
        if (b->is_unified) {
            auto receiver = adapt_type(this_expr, selected_params[0]->get_type());
            b->this_for_unified = receiver ? receiver : this_expr;
        }
    }
    for (auto& arg : b->adapted_args) {
        if (auto unary = std::dynamic_pointer_cast<unary_expression>(arg)) {
            if (unary->sub_expr()) {
                unary->sub_expr()->set_parent_expression(unary);
            }
        }
    }
    if (b->this_for_unified) {
        if (auto unary = std::dynamic_pointer_cast<unary_expression>(b->this_for_unified)) {
            if (unary->sub_expr()) {
                unary->sub_expr()->set_parent_expression(unary);
            }
        }
    }
    debug("[type_reference_resolver::get_best_matching_function] selected '{}' (score={}, unified={})",
          {b->func->get_fq_name(), std::to_string(b->score), b->is_unified ? "yes" : "no"});
    return {b->func, b->adapted_args, b->is_unified, b->this_for_unified};
}

std::shared_ptr<expression> type_reference_resolver::adapt_union_value_copy(
    const std::shared_ptr<expression>& source, const std::shared_ptr<type>& target, bool const_source) {
    auto parent = source->parent<element>();
    std::shared_ptr<type> referred = target;
    if (const_source) referred = target->get_const();
    auto reference_cast = cast_expression::make_shared(source, referred->get_reference(), true);
    reference_cast->set_parent(parent);
    auto adapted = adapt_reference_load_value(reference_cast);
    if (auto load = std::dynamic_pointer_cast<load_value_expression>(adapted)) {
        if (auto selected = load->get_value_constructor())
            check_union_lifecycle_constructor_contract(*selected, source->first_lexeme());
    }
    return adapted;
}

/**
 * True when @p expr names a by-value local variable directly returned by a return statement.
 * Parameters and static or thread-local variables are not local statements. That the local is
 * really elided (NRVO) is verified once the whole function body is resolved
 * (find_class_return_needing_copy).
 */
static bool is_returned_local_value(const std::shared_ptr<expression>& expr) {
    auto sym = std::dynamic_pointer_cast<symbol_expression>(expr);
    if (!sym || !sym->is_variable_def()) return false;
    if (!std::dynamic_pointer_cast<return_statement>(expr->parent<element>())) return false;
    auto local = std::dynamic_pointer_cast<variable_statement>(sym->get_variable_def());
    return local && local->get_type() && !type::is_reference(local->get_type());
}

std::shared_ptr<expression> type_reference_resolver::adapt_reference_load_value(const std::shared_ptr<expression>& expr) {
    if (!expr) return nullptr;
    auto type = expr->get_type();

    if (!expr || !type || (!type::is_resolved(type) && type::contains_unresolved(type))) {
        // Match adapt_type: semantic resolution can precede LLVM layout.
        return nullptr;
    }

    if(type::is_reference(type)) {
        auto source = expr;
        std::shared_ptr<constructor> copy_ctor;
        auto value_type = type::canonical(type::remove_const(type->get_subtype()));
        auto st = std::dynamic_pointer_cast<struct_type>(value_type);
        auto agg = st ? st->get_struct() : nullptr;
        if (st && !agg && !std::dynamic_pointer_cast<temporary_construction_expression>(expr)
            && find_union_by_struct_type(_unit.get_root_namespace(), st)) {
            check_union_payload_copy_contract(st, type::is_const(type->get_subtype()), expr->first_lexeme());
        }
        auto first_copy = agg ? agg->get_copy_constructor() : nullptr;
        if (!std::dynamic_pointer_cast<temporary_construction_expression>(expr)
            && !is_returned_local_value(expr)
            && find_class_without_copy(value_type, _unit.get_root_namespace())) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                expr->first_lexeme(),
                "Type '{}' is not copyable: a copy requires a copy constructor{}",
                {value_type->to_string(), class_copy_opt_in_advice(value_type, _unit.get_root_namespace())});
        }
        // Without a copy constructor this load is bytewise: it must not duplicate imported state.
        auto element_type = value_type;
        while (auto array = std::dynamic_pointer_cast<sized_array_type>(element_type))
            element_type = type::canonical(type::remove_const(array->get_subtype()));
        auto element_st = std::dynamic_pointer_cast<struct_type>(element_type);
        auto element_agg = element_st ? element_st->get_struct() : nullptr;
        if (element_agg && !element_agg->get_copy_constructor()
            && !std::dynamic_pointer_cast<temporary_construction_expression>(expr)
            && !is_returned_local_value(expr)
            && holds_opaque_imported_state(element_type)) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                expr->first_lexeme(),
                "Type '{}' is not copyable: private state of an imported aggregate cannot be copied bytewise",
                {value_type->to_string()});
        }
        if (agg && (!first_copy || first_copy->is_compiler_generated())
            && !std::dynamic_pointer_cast<temporary_construction_expression>(expr)
            && scalar_union_wrapper(agg, _unit.get_root_namespace())) {
            check_union_payload_copy_contract(st, type::is_const(type->get_subtype()),
                                              expr->first_lexeme());
        }
        if (agg && copy_constructors_require_binding_checks(*agg)
            && !std::dynamic_pointer_cast<temporary_construction_expression>(expr)) {
            auto access_site = expr->parent<element>();
            auto [selected, adapted] = get_best_matching_constructor(
                copy_constructors_of(*agg), {expr}, true, expr->first_lexeme());
            check_constructor_visibility(*selected, access_site ? *access_site : *expr);
            check_call_contract(*selected, expr->first_lexeme());
            copy_ctor = selected;
            source = adapted.front();
        }
        auto deref = load_value_expression::make_shared(source);
        std::dynamic_pointer_cast<load_value_expression>(deref)->set_value_constructor(copy_ctor);
        // Strip const when loading a value: const is compile-time only.
        deref->set_type(k::model::type::remove_const(type->get_subtype()));
        if (expr->is_constant()) {
            deref->set_constant_value(expr->get_constant_value());
        }
        return deref;
    } else if(type::is_drain(type)) {
        auto source = expr;
        std::shared_ptr<constructor> value_ctor;
        auto value_type = type::canonical(type::remove_const(type->get_subtype()));
        auto st = std::dynamic_pointer_cast<struct_type>(value_type);
        auto agg = st ? st->get_struct() : nullptr;
        if (agg) {
            std::vector<std::shared_ptr<constructor>> candidates;
            for (const auto& ctor : agg->constructors()) {
                if (!ctor) continue;
                if (agg->is_copy_constructor(*ctor)) {
                    candidates.push_back(ctor);
                    continue;
                }
                if (!ctor->copy_source_parameter()) continue;
                auto param = type::canonical(type::remove_const(ctor->copy_source_parameter()->get_type()));
                if (!type::is_drain(param)) continue;
                auto drained = type::canonical(type::remove_const(param->get_subtype()));
                if (type::are_equal(drained, value_type)) candidates.push_back(ctor);
            }
            if (!candidates.empty()) {
                auto access_site = expr->parent<element>();
                auto [selected, adapted] = get_best_matching_constructor(
                    candidates, {expr}, true, expr->first_lexeme());
                check_constructor_visibility(*selected, access_site ? *access_site : *expr);
                check_call_contract(*selected, expr->first_lexeme());
                value_ctor = selected;
                source = adapted.front();
            } else if (aggregate_type_has_resource_field(value_type)) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                    expr->first_lexeme(),
                    "Type '{}' is not copyable from a drain: a copy or drain constructor is required",
                    {value_type->to_string()});
            }
        }
        auto deref = load_value_expression::make_shared(source);
        std::dynamic_pointer_cast<load_value_expression>(deref)->set_value_constructor(value_ctor);
        deref->set_type(k::model::type::remove_const(type->get_subtype()));
        if (expr->is_constant()) {
            deref->set_constant_value(expr->get_constant_value());
        }
        return deref;
    } else {
        return expr;
    }
}

/**
 * Adapt an expression to match a target type by applying implicit casts.
 *
 * Dispatches to per-category helpers: function_ref, pointer, link, view, owner, drain,
 * ref<owner>, double-reference, reference, enum, primitive/struct.
 *
 * @return The expression if compatible, a cast expression, or nullptr if impossible.
 */
namespace {

/** Innermost type under any indirection / const / array wrapper. */
std::shared_ptr<type> innermost_type(std::shared_ptr<type> t) {
    while (t) {
        if (std::dynamic_pointer_cast<alias_type>(t)) return t;
        auto sub = t->get_subtype();
        if (!sub) return t;
        t = sub;
    }
    return t;
}

/** The strong alias denoted by a type, if any (looking through indirections). */
std::shared_ptr<alias_definition> denoted_strong_alias(const std::shared_ptr<type>& t) {
    auto at = std::dynamic_pointer_cast<alias_type>(innermost_type(t));
    if (!at) return {};
    auto al = at->get_alias();
    return (al && al->is_strong()) ? al : nullptr;
}

/**
 * True when the expression derives from an operand of the given strong alias
 * through type-preserving operations. Explicit casts and constructions break
 * the chain, since they already state the intended type.
 */
bool carries_alias(const std::shared_ptr<expression>& e, const alias_definition* alias, unsigned int depth = 0) {
    if (!e || depth > 32) return false;
    if (auto al = denoted_strong_alias(e->get_type())) {
        if (al.get() == alias) return true;
    }
    if (e->get_alias_taint().get() == alias) return true;
    if (auto cast = std::dynamic_pointer_cast<cast_expression>(e)) {
        if (!cast->is_implicit_promotion()) return false;
    }
    if (auto bin = std::dynamic_pointer_cast<binary_expression>(e)) {
        return carries_alias(bin->left(), alias, depth + 1)
            || carries_alias(bin->right(), alias, depth + 1);
    }
    if (auto un = std::dynamic_pointer_cast<unary_expression>(e)) {
        return carries_alias(un->sub_expr(), alias, depth + 1);
    }
    return false;
}

/** True when the expression is a compile-time literal (possibly negated). */
bool is_literal_expression(const std::shared_ptr<expression>& e, unsigned int depth = 0) {
    if (!e || depth > 8) return false;
    if (auto ve = std::dynamic_pointer_cast<value_expression>(e)) {
        return ve->is_literal();
    }
    if (auto un = std::dynamic_pointer_cast<arithmetic_unary_expression>(e)) {
        return is_literal_expression(un->sub_expr(), depth + 1);
    }
    return false;
}

} // anonymous namespace

void type_reference_resolver::check_strong_alias_conversion(
        const std::shared_ptr<expression>& expr,
        const std::shared_ptr<type>& target,
        alias_conv_site site,
        const lex::opt_any_lexeme& lexeme)
{
    if (!expr || !target) return;

    auto alias = denoted_strong_alias(target);
    if (!alias) return;

    // Same alias on both sides: nothing to convert.
    auto src_alias = denoted_strong_alias(expr->get_type());
    if (src_alias == alias) return;

    // The expression is a compile-time constant, or it is tainted by the alias
    // somewhere in its operand tree: no explicit cast is required.
    if (is_literal_expression(expr)) return;
    if (carries_alias(expr, alias.get())) return;

    const std::string alias_name = alias->get_short_name();
    const std::string src_name = expr->get_type() ? expr->get_type()->to_string() : "?";

    if (site == alias_conv_site::ASSIGNMENT) {
        throw_error(static_cast<unsigned int>(k::diag::alias_diag::ERR_TYPEDEF_REQUIRES_EXPLICIT_CAST), lexeme,
            "Cannot implicitly convert '{}' to the typedef '{}'; "
            "a typedef is a distinct type: write an explicit cast '({}) expr'",
            {src_name, alias_name, alias_name});
    }

    warn(static_cast<unsigned int>(k::diag::alias_diag::WARN_TYPEDEF_BASE_TYPE_ARGUMENT), lexeme,
        "Passing '{}' where the typedef '{}' is expected; "
        "the symbol is mangled with the underlying type so this cannot be enforced at link time. "
        "Either cast explicitly to '{}', or declare the {} with the underlying type '{}'",
        {src_name, alias_name, alias_name,
         site == alias_conv_site::RETURN ? "return type" : "parameter",
         type::canonical(target) ? type::canonical(target)->to_string() : "?"});
}

void type_reference_resolver::materialize_aliases(const alias_holder& holder, element& scope) {
    for (const auto& al : holder.get_aliases()) {
        if (!al || al->is_resolved()) continue;
        // A parameterised alias has no type of its own: its target still holds
        // the template parameter placeholders and is only resolved at a use
        // site, once the arguments are known.
        if (al->is_template()) continue;
        bool cycle = false;
        scope_lookup::materialize_alias_type(
            al, _context,
            [this](const k::name& n, const element& e) { return resolve_type_by_name(n, e); },
            cycle,
            [this](const std::shared_ptr<type>& t, const element& e) { return resolve_type_chain(t, &e); });
        if (cycle) {
            throw_error(static_cast<unsigned int>(k::diag::alias_diag::ERR_ALIAS_CYCLE),
                        al->get_decl_lexeme(),
                        "Alias '{}' is defined in terms of itself", {al->get_fq_name()});
        }
    }
}

void type_reference_resolver::ensure_callee_return_type(function& fn) {
    if (fn.is_template() || !fn.get_return_type() || type::is_resolved(fn.get_return_type())) return;
    auto resolved = resolve_type_chain(fn.get_return_type(), &fn);
    if (resolved && !type::contains_unresolved(resolved)) {
        fn.set_return_type(_context->collapse_callable_addresser(resolved));
    }
}

void type_reference_resolver::check_typedef_arguments(
        function& fn,
        const std::vector<std::shared_ptr<expression>>& args,
        const lex::opt_any_lexeme& lexeme)
{
    const auto& params = fn.parameters();
    for (size_t n = 0; n < args.size() && n < params.size(); ++n) {
        if (!params[n]) continue;
        check_strong_alias_conversion(args[n], params[n]->get_type(),
                                      alias_conv_site::ARGUMENT, lexeme);
    }
}

std::shared_ptr<expression> type_reference_resolver::adapt_type(std::shared_ptr<expression> expr, const std::shared_ptr<type>& type) {    // Accept types that are either fully resolved (LLVM type present) or
    // semantically complete (no unresolved_type nodes remain).  struct_type
    // objects created during template instantiation may not have an LLVM type
    // yet — that is materialized later by context::resolve_types().
    auto type_is_usable = [](const std::shared_ptr<k::model::type>& t) {
        if (!t) return false;
        if (k::model::type::is_resolved(t)) return true;
        return !k::model::type::contains_unresolved(t);
    };
    if(!expr || !type_is_usable(type) || !type_is_usable(expr->get_type())) {
        // Arguments must not be null, expr must have a type and types (expr and target) must be resolved.
        return nullptr;
    }
    if (is_struct_owner_upcast(expr->get_type(), type)) return nullptr;

    // ── Context-driven element type for an unprefixed string literal ─────────────
    // If the literal has no encoding prefix and the target is an array of
    // `unsigned byte` or `unsigned short`, adapt a *clone* re-typed to the
    // matching encoding (UTF-8 / UTF-16). The original literal is left untouched
    // so that overload resolution can score it against several candidates.
    // A `char` target keeps the default (UTF-32) path.
    if (auto ve = std::dynamic_pointer_cast<value_expression>(expr)) {
        if (ve->is_literal() && std::holds_alternative<lex::string>(ve->any_literal())
            && ve->any_literal().get<lex::string>().enc == lex::literal_encoding::unspecified) {
            auto tgt = type::remove_const(type);
            if (auto ref = std::dynamic_pointer_cast<reference_type>(tgt)) {
                tgt = type::remove_const(ref->get_subtype());
            }
            if (auto arr = std::dynamic_pointer_cast<array_type>(tgt)) {
                auto elem = type::remove_const(arr->get_subtype());
                if (auto prim = std::dynamic_pointer_cast<primitive_type>(elem)) {
                    std::optional<lex::literal_encoding> new_enc;
                    if (prim->get_type() == primitive_type::UNSIGNED_BYTE) {
                        new_enc = lex::literal_encoding::utf8;
                    } else if (prim->get_type() == primitive_type::UNSIGNED_SHORT) {
                        new_enc = lex::literal_encoding::utf16;
                    }
                    if (new_enc) {
                        auto cloned = std::dynamic_pointer_cast<value_expression>(ve->clone());
                        cloned->set_literal_encoding(*new_enc);
                        cloned->set_type(_context->from_literal(cloned->any_literal()));
                        expr = cloned;
                    }
                }
            }
        }
    }

    auto type_src = expr->get_type();
    // For value-level adaptation, strip const from both sides.
    auto type_nc = type::remove_const(type);

    // ── Alias / typedef transparency ────────────────────────────────────────────
    // An alias layer is a pure renaming: it never changes the representation.
    // Adaptation is therefore always performed on the canonical (alias-free)
    // types, and the result is re-tagged with the requested type. The cast nodes
    // introduced here are bitwise identity at IR level — they only carry the type
    // annotation, exactly like the const-widening casts below.
    //
    // Whether an implicit base → typedef conversion is *allowed* is decided by
    // check_strong_alias_conversion() at the few syntactic positions where it
    // matters; adaptation itself stays purely mechanical.
    {
        auto canon_src = type::canonical(type_src);
        auto canon_tgt = type::canonical(type_nc);
        if (canon_src != type_src || canon_tgt != type_nc) {
            auto src_expr = expr;
            if (canon_src != type_src) {
                auto strip = cast_expression::make_shared(expr, canon_src);
                strip->set_type(canon_src);
                // Stripping the alias layer is not an explicit cast: the alias
                // identity is kept as a taint so the expression can still flow
                // back into a destination of the same alias type.
                if (auto al = std::dynamic_pointer_cast<alias_type>(innermost_type(type_src))) {
                    strip->set_alias_taint(al->get_alias());
                } else {
                    strip->set_alias_taint(expr->get_alias_taint());
                }
                src_expr = strip;
            }
            auto adapted = adapt_type(src_expr, canon_tgt);
            if (!adapted) return {};
            if (canon_tgt != type_nc) {
                // The cast node itself must stay alias-free: code generation only
                // ever sees the canonical type, while the expression carries the
                // aliased type for the remaining K-level checks.
                auto retag = cast_expression::make_shared(adapted, canon_tgt);
                retag->set_type(type_nc);
                return retag;
            }
            return adapted;
        }
    }

    // ── Null literal → any nullable indirection type ────────────────────────────
    // The `null` literal has no intrinsic pointed-to type: it is valid wherever a
    // nullable indirection (pointer, link, view or owner) is expected, regardless
    // of context (variable init, array literal element, argument, ...).
    if (type::is_null(type_src)) {
        if (type::is_pointer(type_nc) || type::is_link(type_nc) ||
            type::is_view(type_nc) || type::is_owner(type_nc)) {
            auto cast = cast_expression::make_shared(expr, type_nc);
            cast->set_type(type_nc);
            return cast;
        }
    }

    // ── Function reference types ────────────────────────────────────────────────
    if (std::dynamic_pointer_cast<callable_type>(type_nc) ||
        std::dynamic_pointer_cast<callable_type>(type_src)) {
        auto result = adapt_callable_type(expr, type_src, type_nc);
        if (result) return result;
        if (std::dynamic_pointer_cast<callable_type>(type_nc)) return {};
    }
    if (type::is_reference(type_nc)) {
        auto tgt_sub_nc = type::remove_const(std::dynamic_pointer_cast<reference_type>(type_nc)->get_subtype());
        if (std::dynamic_pointer_cast<callable_type>(tgt_sub_nc)) {
            auto result = adapt_callable_type(expr, type_src, type_nc);
            if (result) return result;
        }
    }
    if (type::is_reference(type_src)) {
        auto src_inner = type::remove_const(std::dynamic_pointer_cast<reference_type>(type_src)->get_subtype());
        if (std::dynamic_pointer_cast<callable_type>(src_inner)) {
            auto result = adapt_callable_type(expr, type_src, type_nc);
            if (result) return result;
        }
    }
    // ── End function reference types ────────────────────────────────────────────

    if(type::is_pointer(type_src)) {
        return adapt_from_pointer(expr, type_src, type_nc);
    }

    if(type::is_link(type_src)) {
        return adapt_from_link(expr, type_src, type_nc);
    }

    if(type::is_view(type_src)) {
        return adapt_from_view(expr, type_src, type_nc);
    }

    if (type::is_owner(type_src)) {
        return adapt_from_owner(expr, type_src, type_nc);
    }

    if (type::is_drain(type_src)) {
        return adapt_from_drain(expr, type_src, type_nc);
    }

    // ref<owner<T>> → various target types (owner move, borrow as ptr/lnk/view/ref)
    if (type::is_reference(type_src) && !type::is_double_reference(type_src)) {
        auto ref_src = std::dynamic_pointer_cast<reference_type>(type_src);
        auto inner_nc = type::remove_const(ref_src->get_subtype());
        if (type::is_owner(inner_nc)) {
            auto result = adapt_from_ref_owner(expr, type_src, type_nc);
            if (result) return result;
            // Fall through to general reference handling if ref<owner> did not match
        }
    }

    // A readonly reference field is ref<const(ref<T>)>. Loading its binding
    // removes only binding const, never const on the referenced value.
    if (type::is_reference(type_src)
        && type::is_reference(type::remove_const(type_src->get_subtype()))) {
        expr = adapt_reference_load_value(expr);
        if (!expr) return {};
        type_src = expr->get_type();
    }

    if(type::is_reference(type_src)) {
        return adapt_from_reference(expr, type_src, type_nc, type);
    }

    // ── Indirection/null → bool: implicit null check ─────────────────────────
    if (type::is_prim_bool(type_nc)) {
        if (type::is_pointer(type_src) || type::is_link(type_src) ||
            type::is_view(type_src) || type::is_owner(type_src) ||
            type::is_null(type_src)) {
            auto bool_type = _context->from_type(primitive_type::BOOL);
            auto cast = cast_expression::make_shared(expr, bool_type);
            cast->set_type(bool_type);
            return cast;
        }
    }

    // ── Enum implicit conversions ──────────────────────────────────────────────
    auto enum_result = adapt_enum_type(expr, type_nc);
    if (enum_result) return enum_result;

    // ── value T → ref<T>: rvalue-to-reference binding (materialize a stack temporary) ──
    // Allows passing a primitive/struct value to a reference parameter.
    // Equivalent to C++ const T& binding to an rvalue.
    if (type::is_reference(type_nc) && !type::is_reference(type_src)) {
        auto tgt_ref = std::dynamic_pointer_cast<reference_type>(type_nc);
        auto tgt_sub_nc = type::remove_const(tgt_ref->get_subtype());
        auto src_nc = type::remove_const(type_src);
        // Primitive → ref<primitive>
        if (auto p_src = std::dynamic_pointer_cast<primitive_type>(src_nc)) {
            if (auto p_tgt = std::dynamic_pointer_cast<primitive_type>(tgt_sub_nc)) {
                std::shared_ptr<expression> converted = expr;
                // Widen the primitive if necessary (e.g. int → ref<long>)
                if (*p_src != *p_tgt) {
                    auto cast_expr = cast_expression::make_shared(expr, p_tgt);
                    cast_expr->set_type(p_tgt);
                    converted = cast_expr;
                }
                auto temp = temporary_construction_expression::make_shared(p_tgt, {converted});
                temp->set_type(p_tgt->get_reference());
                return temp;
            }
        }
        // Struct value → ref<same struct>: materialize a copy
        if (auto st_src = std::dynamic_pointer_cast<struct_type>(src_nc)) {
            if (auto st_tgt = std::dynamic_pointer_cast<struct_type>(tgt_sub_nc)) {
                if (st_src == st_tgt) {
                    auto temp = temporary_construction_expression::make_shared(st_tgt, {expr});
                    temp->set_type(st_tgt->get_reference());
                    return temp;
                }
            }
        }
    }

    // ── Primitive / struct fallback ─────────────────────────────────────────────
    return adapt_primitive_or_struct_type(expr, type_nc);
}




} // namespace k::model::gen
