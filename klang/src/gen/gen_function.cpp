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
// gen_function.cpp — Code generation for K language functions (including constructor/destructors).
//
// This file contains all visitor method overrides and helper functions
// related to the 'function' and derivated feature:

#include "resolvers.hpp"
#include "generators.hpp"
#include "gen_helpers.hpp"
#include "gen_redirect.hpp"
#include "gen_intrinsics.hpp"
#include "ffi_validation.hpp"

#include "../model/expressions.hpp"
#include "../model/statements.hpp"
#include "../model/imported.hpp"
#include "../model/mangler.hpp"
#include "../common/operator_names.hpp"
#include "../parse/ast.hpp"

#include <llvm/IR/Verifier.h>
#include "../common/llvm_scope_exit.hpp"
#include <llvm/Transforms/Utils/ModuleUtils.h>

#include <algorithm>
#include <cctype>
#include <queue>
#include <unordered_set>
#include <utility>
#include "../errors.hpp"


namespace k::model::gen {

void validate_ffi_cstring_parameter(k::log::logger& logger, const function& fn,
                                   const parameter& param,
                                   const std::shared_ptr<type>& parameter_type) {
    lex::opt_any_lexeme location;
    if (auto ast = param.get_ast_parameter_spec(); ast && ast->name)
        location = lex::any_lexeme{*ast->name};
    const auto fail = [&](unsigned code, const std::string& message,
                          const std::vector<std::string>& args) {
        auto diag = k::log::diagnostic::make_error(code, message, args);
        if (location) diag.at(*location);
        logger.report(diag);
        throw resolution_error(std::move(diag));
    };
    if (!fn.is_extern()) {
        fail(static_cast<unsigned int>(k::diag::function_diag::ERR_PARAM_TYPE_UNRESOLVED),
             "@ffi::CString on parameter '{}' of function '{}': "
             "@ffi::CString is only valid on parameters of @ffi::Extern(\"C\") functions",
             {param.get_short_name(), fn.get_short_name()});
    }
    if (!parameter_type || type::contains_unresolved(parameter_type)) {
        fail(static_cast<unsigned int>(k::diag::function_diag::ERR_PARAM_TYPE_UNRESOLVED),
             "@ffi::CString on parameter '{}': cannot resolve parameter type",
             {param.get_short_name()});
    }
    auto inner = type::canonical(parameter_type);
    while (type::is_const(inner)) inner = type::canonical(inner->get_subtype());
    if (type::is_drain(inner)) {
        logger.warn(static_cast<unsigned int>(k::diag::function_diag::WARN_PARAM_DRAIN_NON_STRUCT), location,
            "@ffi::CString on parameter '{}': drain indirection (#) is not meaningful "
            "for C FFI; treating as reference", {param.get_short_name()});
        inner = type::canonical(inner->get_subtype());
    } else if (type::is_reference(inner) || type::is_pointer(inner)
            || type::is_view(inner) || type::is_link(inner) || type::is_owner(inner)) {
        inner = type::canonical(inner->get_subtype());
    } else {
        fail(static_cast<unsigned int>(k::diag::function_diag::ERR_PARAM_DRAIN_MUST_BE_LAST),
             "@ffi::CString on parameter '{}': the parameter type must be an addresser "
             "(reference, pointer, view, link or owner) to char, but got '{}'",
             {param.get_short_name(), parameter_type->to_string()});
    }
    while (type::is_const(inner)) inner = type::canonical(inner->get_subtype());
    // The erased synthesis of a generic only carries the placeholder; the contract is
    // checked against the original signature at each concrete use.
    if (type::is_erased_param(inner)) return;
    auto prim = std::dynamic_pointer_cast<primitive_type>(inner);
    if (!prim || (prim->get_type() != primitive_type::CHAR
                  && prim->get_type() != primitive_type::BYTE
                  && prim->get_type() != primitive_type::UNSIGNED_BYTE)) {
        fail(static_cast<unsigned int>(k::diag::function_diag::ERR_PARAM_DEFAULT_TYPE_MISMATCH),
             "@ffi::CString on parameter '{}': the addressed type must be char, but got '{}'",
             {param.get_short_name(), inner ? inner->to_string() : "<unavailable>"});
    }
    if (prim->get_type() == primitive_type::BYTE) {
        logger.warn(static_cast<unsigned int>(k::diag::function_diag::WARN_PARAM_DEFAULT_NARROWING), location,
            "@ffi::CString on parameter '{}': byte will be treated as char for C FFI",
            {param.get_short_name()});
    }
}



void emit_vptr_store(llvm::IRBuilder<>& builder,
                     klass& st,
                     llvm::Value* this_ptr,
                     std::shared_ptr<context> ctx,
                     vptr_store_scope scope) {
    if (!st.has_vtable()) return;

    auto vt = st.get_vtable();
    if (!vt->llvm_global) return;

    auto struct_llvm_type = st.get_struct_type()->get_llvm_type();
    if (!struct_llvm_type) return;

    llvm::LLVMContext& llvm_ctx = **ctx;
    llvm::Type* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);

    // Set the primary vptr (field 0) of the current object to point to this class's vtable.
    if (scope != vptr_store_scope::virtual_bases) {
        llvm::Value* vptr_addr = builder.CreateStructGEP(struct_llvm_type, this_ptr, 0, "__vptr_addr__");
        builder.CreateStore(vt->llvm_global, vptr_addr);
    }

    // For classes with base sub-objects that have vtables, also update the base sub-object's
    // vptr to point to this class's vtable (K uses single virtual inheritance: one vtable per
    // complete object).  We walk all direct base sub-objects recursively.
    // Note: interfaces are class-like (they have vtables) even though is_class() returns false.
    // imported_aggregate variants are covered via is_class() overrides.
    auto is_class_like = [](const aggregate& a) {
        return a.is_class() || std::dynamic_pointer_cast<const interface>(a.shared_as<const element>()) != nullptr;
    };

    // Helper: look up the secondary vtable for `target` in `st`'s secondary vtable list.
    // Also searches the LLVM module for secondary vtable globals for imported bases
    // (named "__vtable_<ConcreteClass>_for_<Base>__" by the declaration pass).
    auto find_secondary_vtable = [&](const aggregate& target) -> llvm::GlobalVariable* {
        // First: check local secondary vtables (for local klass/interface bases)
        for (auto& [base_agg, sec_vt] : st.get_secondary_vtables()) {
            if (base_agg.get() == &target && sec_vt && sec_vt->llvm_global) {
                return sec_vt->llvm_global;
            }
        }
        // Second: check the LLVM module for secondary vtable globals created by the
        // declaration pass for imported bases.
        std::string sec_name =
            mangler::mangle_secondary_vtable(st.get_name(), target.get_name());
        return ctx->module().getNamedGlobal(sec_name);
    };

    std::function<void(aggregate& base_st, llvm::Value* base_ptr)> update_base_vptrs;
    update_base_vptrs = [&](aggregate& base_st, llvm::Value* base_ptr) {
        if (!is_class_like(base_st) || !base_st.has_vtable()) return;
        auto base_llvm_type = base_st.get_struct_type()->get_llvm_type();
        if (!base_llvm_type) return;

        // Determine which vtable to write: prefer the secondary vtable for this
        // base type as registered in the most-derived class (`st`).  Fall back to
        // the primary vtable only if no secondary spec exists.
        llvm::GlobalVariable* vtable_to_write = find_secondary_vtable(base_st);
        if (!vtable_to_write) vtable_to_write = vt->llvm_global;

        // Overwrite the base's vptr (field 0)
        llvm::Value* base_vptr_addr = builder.CreateStructGEP(base_llvm_type, base_ptr, 0,
                                                               base_st.get_short_name() + "_vptr_addr");
        builder.CreateStore(vtable_to_write, base_vptr_addr);

        // Recurse into base's embedded non-virtual sub-objects
        for (auto& bs : base_st.get_bases()) {
            if (!bs.base || !is_class_like(*bs.base)) continue;

            std::string subobj_name;
            if (bs.is_virtual) {
                // A virtual base is normally updated once through the
                // most-derived class's collector field below. If this class
                // inherits the live virtual-base storage inside an imported
                // or template-instantiated base, update that embedded copy
                // instead; intermediate duplicate copies are not live when
                // the most-derived class owns a collector field.
                std::string collector_field =
                    "__vbase_" + bs.base->get_short_name() + "__";
                if (st.get_struct_type()->get_member(collector_field)) continue;
                subobj_name = collector_field;
            } else {
                subobj_name = "__base_" + bs.sanitised_name() + "__";
            }

            auto field_opt = bs.is_virtual
                ? find_construction_field_for_codegen(base_st.shared_as<aggregate>(), bs.base,
                                                      "__vbase_", "", false)
                : find_construction_field_for_codegen(base_st.shared_as<aggregate>(), bs.base,
                                                      "__base_", bs.raw_name, false);
            if (!field_opt) field_opt = base_st.get_struct_type()->get_member(subobj_name);
            if (!field_opt) continue;
            llvm::Value* sub_ptr = builder.CreateStructGEP(base_llvm_type, base_ptr,
                (unsigned)field_opt->index, subobj_name + "_ptr");
            update_base_vptrs(*bs.base, sub_ptr);
        }
    };

    for (auto& bs : st.get_bases()) {
        if (scope == vptr_store_scope::virtual_bases) break;
        if (!bs.base || !is_class_like(*bs.base)) continue;
        // Virtual bases are patched once, through the complete-object copy below.
        if (bs.is_virtual) continue;
        std::string subobj_name = "__base_" + bs.sanitised_name() + "__";
        auto field_opt = find_construction_field_for_codegen(st.shared_as<aggregate>(), bs.base,
                                                              "__base_", bs.raw_name, false);
        if (!field_opt) field_opt = st.get_struct_type()->get_member(subobj_name);
        if (!field_opt) continue;
        llvm::Value* sub_ptr = builder.CreateStructGEP(struct_llvm_type, this_ptr,
            (unsigned)field_opt->index, subobj_name + "_ptr");
        update_base_vptrs(*bs.base, sub_ptr);
    }

    // ── Update vptrs of the live virtual bases (complete object only) ────────
    if (scope != vptr_store_scope::base_object) {
        auto kl_ptr = dynamic_cast<klass*>(&st);
        if (kl_ptr) {
            auto vbases = st.get_all_virtual_base_structs();
            for (auto& vbase : vbases) {
                if (!is_class_like(*vbase)) continue;
                std::string vbase_field_name = "__vbase_" + vbase->get_short_name() + "__";
                auto vbase_field = find_construction_field_for_codegen(st.shared_as<aggregate>(),
                    vbase, "__vbase_", "", false);
                if (!vbase_field) vbase_field = st.get_struct_type()->get_member(vbase_field_name);
                if (!vbase_field) continue;  // This class is not the collector

                llvm::Value* vbase_ptr = builder.CreateStructGEP(
                    struct_llvm_type, this_ptr,
                    (unsigned)vbase_field->index,
                    "vbase_" + vbase->get_short_name() + "_for_vptr");
                update_base_vptrs(*vbase, vbase_ptr);
            }
        }
    }
}

//
// Function parameter
//
void symbol_resolver::visit_parameter(parameter& param) {
    visit_named_element(param);
    param.set_type(resolve_enum_reference_type(param.get_type(), param));

    if(auto expr = param.get_init_expr()) {
        expr->accept(*this);
    }
    if(auto expr = param.get_default_expr()) {
        expr->accept(*this);
    }

    // ── Resolve annotation instances and validate @Target for parameters ──
    if (!param.get_annotations().empty()) {
        lex::opt_any_lexeme param_lexeme;
        if (auto ast_ps = param.get_ast_parameter_spec()) {
            if (ast_ps->name) param_lexeme = lex::any_lexeme{*ast_ps->name};
        }
        resolve_and_validate_annotations(param, param, param.get_short_name(), param_lexeme, "PARAMETER");
    }
}

void signature_resolver::visit_parameter(parameter& param) {
    if (!param.get_type()) return;

    if (auto var_type = param.get_type(); !type::is_resolved(var_type)) {
        // Handle unresolved_callable_type (function pointer/pin/link type)
        if (auto ufrt = std::dynamic_pointer_cast<unresolved_callable_type>(var_type)) {
            // Function ref type resolution requires scope lookup and function matching.
            // Leave it for the full type_reference_resolver pass.
            return;
        }

        // Peel wrappers
        enum class WrapKind { Ref, Ptr, Link, View, Const, Owner, Drain, Array };
        std::vector<WrapKind> wrappers;
        auto inner = var_type;
        while (inner && !std::dynamic_pointer_cast<unresolved_type>(inner)) {
            if      (type::is_reference(inner))  wrappers.push_back(WrapKind::Ref);
            else if (type::is_pointer(inner))    wrappers.push_back(WrapKind::Ptr);
            else if (type::is_link(inner))       wrappers.push_back(WrapKind::Link);
            else if (type::is_view(inner))     wrappers.push_back(WrapKind::View);
            else if (type::is_const(inner))      wrappers.push_back(WrapKind::Const);
            else if (type::is_owner(inner))      wrappers.push_back(WrapKind::Owner);
            else if (type::is_drain(inner))      wrappers.push_back(WrapKind::Drain);
            else if (type::is_array(inner))      wrappers.push_back(WrapKind::Array);
            else break;
            inner = inner->get_subtype();
        }

        std::shared_ptr<type> res_type;
        if (auto unres = std::dynamic_pointer_cast<unresolved_type>(inner);
            unres && !unres->has_template_args() && unres->type_id().size() == 1)
        {
            auto fn = param.ancestor<function>();
            if (fn && fn->is_member() && fn->get_owner()) {
                const auto& short_name = unres->type_id().front();
                std::shared_ptr<struct_type> matched_st;
                if (short_name == fn->get_owner()->get_short_name()) {
                    matched_st = fn->get_owner()->get_struct_type();
                } else if (auto sh = dynamic_cast<aggregate_holder*>(fn->get_owner()->parent<element>().get())) {
                    if (auto sib = sh->get_aggregate(short_name)) {
                        matched_st = sib->get_struct_type();
                    }
                }
                if (matched_st) {
                    res_type = matched_st;
                    for (auto it = wrappers.rbegin(); it != wrappers.rend(); ++it) {
                        switch (*it) {
                            case WrapKind::Ref:   res_type = res_type->get_reference(); break;
                            case WrapKind::Ptr:   res_type = res_type->get_pointer();   break;
                            case WrapKind::Link:  res_type = res_type->get_link();      break;
                            case WrapKind::View:   res_type = res_type->get_view();    break;
                            case WrapKind::Const: res_type = res_type->get_const();     break;
                            case WrapKind::Owner: res_type = res_type->get_owner();     break;
                            case WrapKind::Drain: res_type = res_type->get_drain();     break;
                            case WrapKind::Array: res_type = res_type->get_array();     break;
                        }
                    }
                }
            }
        }

        if (!res_type) {
            res_type = _context->resolve_type(var_type);
        }
        if (!type::is_resolved(res_type)) {
            // Fallback for composite types wrapping an imported aggregate
            // (e.g. reference_type(unresolved("ns::Type"))).
            if (auto unres = std::dynamic_pointer_cast<unresolved_type>(inner);
                unres && !unres->type_id().empty())
            {
                if (auto imp_agg = _unit.get_or_create_imported_aggregate(unres->type_id(), _context)) {
                    res_type = imp_agg->get_struct_type();
                    for (auto it = wrappers.rbegin(); it != wrappers.rend(); ++it) {
                        switch (*it) {
                            case WrapKind::Ref:   res_type = res_type->get_reference(); break;
                            case WrapKind::Ptr:   res_type = res_type->get_pointer();   break;
                            case WrapKind::Link:  res_type = res_type->get_link();      break;
                            case WrapKind::View:   res_type = res_type->get_view();    break;
                            case WrapKind::Const: res_type = res_type->get_const();     break;
                            case WrapKind::Owner: res_type = res_type->get_owner();     break;
                            case WrapKind::Drain: res_type = res_type->get_drain();     break;
                            case WrapKind::Array: res_type = res_type->get_array();     break;
                        }
                    }
                }
            }
        }
        if (type::is_resolved(res_type)) {
            param.set_type(_context->collapse_callable_addresser(res_type));
        }
        // If still unresolved, silently leave it — the full type_reference_resolver
        // pass will either resolve it or emit the proper error.
    }
    param.set_type(_context->collapse_callable_addresser(param.get_type()));
    // Do NOT process init/default expressions — those need expression visitors
    // which are only available in the full type_reference_resolver pass.
}

void type_reference_resolver::resolve_parameter_type(parameter& param) {
    if (!param.get_type()) return;
    ensure_template_type_ready(param.get_type(), param);

    if (auto var_type = param.get_type(); !type::is_resolved(var_type)) {
        // Extract lexeme from AST parameter_spec for error reporting
        lex::opt_any_lexeme param_lexeme;
        if (auto ast_ps = param.get_ast_parameter_spec(); ast_ps && ast_ps->name) {
            param_lexeme = lex::any_lexeme{*ast_ps->name};
        }
        auto function_owner = param.ancestor<function>();
        if (!param_lexeme && function_owner) param_lexeme = function_owner->get_first_lexeme();
        const auto owner_name = function_owner ? function_owner->get_fq_name() : std::string{"<unknown>"};
        // Handle unresolved_callable_type (function pointer/pin/link type)
        if (auto ufrt = std::dynamic_pointer_cast<unresolved_callable_type>(var_type)) {
            auto resolved = resolve_callable_type(ufrt, param);
            if (resolved && type::is_resolved(resolved)) {
                param.set_type(resolved);
            } else {
                throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_PARAM_VOID_NOT_ALLOWED), param_lexeme,
                    "Cannot resolve function reference type '{}' for parameter '{}' of '{}'",
                    {var_type->to_string(), param.get_short_name(), owner_name});
            }
        } else {
        std::shared_ptr<type> res_type = resolve_type_chain(var_type, &param);
        if (!res_type || type::contains_unresolved(res_type)) {
            // Fallback for composite types wrapping an imported aggregate
            // (e.g. reference_type(unresolved("ns::Type"))).
            // Peel wrappers, resolve the inner aggregate from imports, then re-wrap.
            enum class WrapKind { Ref, Ptr, Link, View, Const, Owner, Drain, Array };
            std::vector<WrapKind> wrappers;
            auto inner = var_type;
            while (inner && !std::dynamic_pointer_cast<unresolved_type>(inner)) {
                if      (type::is_reference(inner))  wrappers.push_back(WrapKind::Ref);
                else if (type::is_pointer(inner))    wrappers.push_back(WrapKind::Ptr);
                else if (type::is_link(inner))       wrappers.push_back(WrapKind::Link);
                else if (type::is_view(inner))     wrappers.push_back(WrapKind::View);
                else if (type::is_const(inner))      wrappers.push_back(WrapKind::Const);
                else if (type::is_owner(inner))      wrappers.push_back(WrapKind::Owner);
                else if (type::is_drain(inner))      wrappers.push_back(WrapKind::Drain);
                else if (type::is_array(inner))      wrappers.push_back(WrapKind::Array);
                else break;
                inner = inner->get_subtype();
            }
            if (auto unres = std::dynamic_pointer_cast<unresolved_type>(inner);
                unres && !unres->type_id().empty())
            {
                // Try template instantiation first (e.g. Opt<int>&).
                // A struct_type returned by resolve_inner_type may not yet have an LLVM type
                // (that is materialized later by context::resolve_types()), but it is
                // semantically complete — accept it as long as it is a struct_type or fully resolved.
                const element* scope_elem = &param;
                auto resolved_inner = resolve_inner_type(inner, scope_elem);
                if (resolved_inner && (type::is_resolved(resolved_inner)
                        || std::dynamic_pointer_cast<struct_type>(resolved_inner))) {
                    res_type = resolved_inner;
                } else if (auto imp_agg = _unit.get_or_create_imported_aggregate(unres->type_id(), _context)) {
                    res_type = imp_agg->get_struct_type();
                }
                // Re-apply the wrapper layers.  Accept res_type even when its LLVM type is
                // not yet materialized (indicated by !type::is_resolved but no unresolved_type
                // nodes remaining, i.e. !type::contains_unresolved).
                if (res_type && (type::is_resolved(res_type) || !type::contains_unresolved(res_type))) {
                    for (auto it = wrappers.rbegin(); it != wrappers.rend(); ++it) {
                        switch (*it) {
                            case WrapKind::Ref:   res_type = type::make_pinned_reference(res_type); break;
                            case WrapKind::Ptr:   res_type = type::make_pinned_pointer(res_type);   break;
                            case WrapKind::Link:  res_type = type::make_pinned_link(res_type);      break;
                            case WrapKind::View:  res_type = type::make_pinned_view(res_type);      break;
                            case WrapKind::Const: res_type = type::make_pinned_const(res_type);     break;
                            case WrapKind::Owner: res_type = type::make_pinned_owner(res_type);     break;
                            case WrapKind::Drain: res_type = type::make_pinned_drain(res_type);     break;
                            case WrapKind::Array: res_type = type::make_pinned_array(res_type);     break;
                        }
                    }
                }
            }
        }
        // Accept the resolved type even if its LLVM type is not yet materialized
        // (struct_type without LLVM type), as long as no unresolved_type nodes remain.
        if (!res_type || type::contains_unresolved(res_type)) {
            throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_PARAM_VOID_NOT_ALLOWED), param_lexeme,
                "Cannot resolve type '{}' for parameter '{}' of '{}': the type name is unknown",
                {var_type->to_string(), param.get_short_name(), owner_name});
        }
        param.set_type(_context->collapse_callable_addresser(res_type));
        } // end else (not unresolved_callable_type)
    }
    param.set_type(_context->collapse_callable_addresser(param.get_type()));
}

void type_reference_resolver::visit_parameter(parameter& param) {
    if (!param.get_type()) return;
    resolve_parameter_type(param);

    if(auto expr = param.get_init_expr()) {
        expr->accept(*this);
    }

    if(auto expr = param.get_default_expr()) {
        expr->accept(*this);
        // Adapt type of default expression to parameter type
        auto cast = adapt_type(expr, param.get_type());
        if(cast && cast != expr) {
            param.set_default_expr(cast);
        }
    }
}

//
// Function
//

void symbol_resolver::visit_function(function& fn) {
    // Skip template definitions — they are not instantiated yet.
    if (fn.is_template()) {
        trace("[symbol_resolver::visit_function] skipping template '{}'", {fn.get_short_name()});
        return;
    }
    if (auto owner = fn.get_owner(); owner && owner->is_template()) {
        return;
    }
    trace("[symbol_resolver::visit_function] '{}'", {fn.get_short_name()});
    visit_named_element(fn);

    if (fn.is_member() && !fn.is_static()) {
        fn.create_this_parameter();
    }

    for(auto param : fn.parameters()) {
        param->accept(*this);
    }

    if (fn.get_return_type()) {
        fn.set_return_type(resolve_enum_reference_type(fn.get_return_type(), fn));
    }

    resolve_function_annotations(fn);

    // Resolve redirect target if this is a redirected function
    if (fn.is_redirected()) {
        auto target_name = fn.get_redirect_target_name();
        auto result = resolve_symbol(fn, target_name);
        if (auto* target_fn = std::get_if<std::shared_ptr<function>>(&result)) {
            fn.set_redirect_target(*target_fn);
        } else {
            lex::opt_any_lexeme fn_lexeme;
            if (auto ast_fd = fn.get_ast_function_decl()) fn_lexeme = lex::any_lexeme{ast_fd->name};
            throw_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_REDIRECT_TARGET_NOT_FOUND), fn_lexeme,
                "Function redirector '{}' targets '{}', which could not be resolved to a function",
                {fn.get_short_name(), target_name.to_string()});
        }
        // No body to visit for a redirect
        return;
    }

    _function_stack.push_back(fn.shared_as<function>());
    if (fn._block) {
        visit_block(*fn._block);
    }
    _function_stack.pop_back();
}

void symbol_resolver::resolve_function_annotations(function& fn) {
    // ── Resolve annotation instances and validate @Target ─────────────────
    if (!fn.get_annotations().empty()) {
        lex::opt_any_lexeme fn_lexeme;
        if (auto ast_fd = fn.get_ast_function_decl()) fn_lexeme = lex::any_lexeme{ast_fd->name};

        // Constructors use "CONSTRUCTOR" element kind; all other functions use "FUNCTION".
        std::string element_kind = "FUNCTION";
        if (std::dynamic_pointer_cast<constructor>(fn.shared_as<function>())) {
            element_kind = "CONSTRUCTOR";
        }
        resolve_and_validate_annotations(fn, fn, fn.get_short_name(), fn_lexeme, element_kind);

        // ── Warn about RUNTIME annotations on non-public functions ────────
        // Non-public functions have no RTTI, so RUNTIME annotations won't be
        // accessible at runtime.  Public constructors now have Constructor RTTI,
        // so they are included in the has_rtti check.
        bool has_rtti = (fn.get_visibility() == PUBLIC)
                        && !std::dynamic_pointer_cast<destructor>(fn.shared_as<function>())
                        && !std::dynamic_pointer_cast<static_constructor>(fn.shared_as<function>())
                        && !std::dynamic_pointer_cast<static_destructor>(fn.shared_as<function>());
        if (!has_rtti) {
            for (auto& ann_inst : fn.get_annotations()) {
                if (!ann_inst.resolved_type) continue;
                if (!ann_inst.resolved_type->is_source_retention()) {
                    std::string reason;
                    if (fn.get_visibility() != PUBLIC) {
                        reason = "non-public functions have no RTTI";
                    } else {
                        reason = "destructors have no RTTI";
                    }
                    warn(static_cast<unsigned int>(k::diag::symbol_diag::WARN_UNUSED_PRIVATE_CTOR), fn_lexeme,
                        "RUNTIME annotation '@{}' on '{}' will not be accessible at runtime; {}",
                        {ann_inst.raw_name, fn.get_short_name(), reason});
                }
            }
        }

        // ── Process @k::ffi::Extern annotation ───────────────────────────
        for (auto& ann_inst : fn.get_annotations()) {
            if (!ann_inst.resolved_type) continue;
            std::string fq = ann_inst.resolved_type->get_fq_name();
            if (fq != "k::ffi::Extern" && fq != "::k::ffi::Extern") continue;

            // Helper: extract a string literal from an AST expression.
            // Returns empty optional if the expression is null/null literal/not a string literal.
            auto extract_string = [](const std::shared_ptr<k::parse::ast::expression>& expr)
                    -> std::optional<std::string> {
                if (!expr) return std::nullopt;
                if (auto lit = std::dynamic_pointer_cast<k::parse::ast::literal_expr>(expr)) {
                    // null literal → nullopt
                    if (std::holds_alternative<lex::null>(lit->literal)) return std::nullopt;
                    if (auto* s = lit->literal.get_if<lex::string>()) {
                        return std::get<std::string>(s->value());
                    }
                }
                return std::nullopt;
            };

            // Extract parameters from the annotation AST node
            std::optional<std::string> language;
            std::optional<std::string> library;
            std::optional<std::string> symbol;

            if (ann_inst.ast_node->has_parens) {
                // Positional form: @Extern("C") or @Extern("C", "lib", "sym")
                auto& args = ann_inst.ast_node->args;
                if (args.size() >= 1) language = extract_string(args[0]);
                if (args.size() >= 2) library  = extract_string(args[1]);
                if (args.size() >= 3) symbol   = extract_string(args[2]);
            } else if (ann_inst.ast_node->brace_init && ann_inst.ast_node->brace_init->is_designated) {
                // Designated form: @Extern{.language="C", .symbol="custom"}
                for (auto& elem : ann_inst.ast_node->brace_init->elements) {
                    auto des = std::dynamic_pointer_cast<k::parse::ast::designated_init_element>(elem);
                    if (!des) continue;
                    std::string member{des->member_name.content};
                    if (member == "language") language = extract_string(des->value);
                    else if (member == "library") library = extract_string(des->value);
                    else if (member == "symbol") symbol = extract_string(des->value);
                }
            }

            // Validate language parameter (mandatory, case-insensitive, only "C" supported)
            if (!language.has_value() || language->empty()) {
                throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_FUNC_ANNOTATION_MISMATCH), fn_lexeme,
                    "@ffi::Extern on '{}': 'language' parameter is required and must not be empty",
                    {fn.get_short_name()});
            }
            std::string lang_lower = language.value();
            std::transform(lang_lower.begin(), lang_lower.end(), lang_lower.begin(),
                [](unsigned char c) { return std::tolower(c); });
            if (lang_lower != "c") {
                throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_FUNC_ANNOTATION_MISMATCH), fn_lexeme,
                    "@ffi::Extern on '{}': unsupported language '{}'; only \"C\" is currently supported",
                    {fn.get_short_name(), language.value()});
            }

            // Warn if 'library' is specified (not yet used for C FFI)
            if (library.has_value()) {
                warn(static_cast<unsigned int>(k::diag::function_diag::WARN_FUNC_BODY_IGNORED), fn_lexeme,
                    "@ffi::Extern on '{}': 'library' parameter is not yet used for language \"C\" and will be ignored",
                    {fn.get_short_name()});
            }

            // Validate: non-static member methods cannot be @Extern
            if (fn.is_member() && !fn.is_static()) {
                throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_FUNC_ABSTRACT_HAS_BODY), fn_lexeme,
                    "@ffi::Extern on '{}': only global or static functions can be declared as FFI extern; "
                    "non-static member functions are not supported",
                    {fn.get_short_name()});
            }

            // Validate: @Extern function must not have a body
            if (fn.get_ast_function_decl() && fn.get_ast_function_decl()->content) {
                throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_FUNC_ANNOTATION_MISMATCH), fn_lexeme,
                    "@ffi::Extern function '{}' must not have a body; "
                    "remove the body or the @ffi::Extern annotation",
                    {fn.get_short_name()});
            }

            // Validate: @Extern + abstract is not allowed
            if (fn.is_abstract_func()) {
                throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_FUNC_ANNOTATION_MISMATCH), fn_lexeme,
                    "Function '{}' cannot be both @ffi::Extern and abstract",
                    {fn.get_short_name()});
            }

            // Determine the C symbol name
            std::string c_symbol = symbol.value_or(
                fn.has_tpl_args() ? fn.get_tpl_base_name() : fn.get_short_name());
            fn.set_extern_c_symbol(c_symbol);
            // Re-compute the mangled name now that _is_extern and _extern_c_symbol are set.
            fn.update_mangled_name();

            // Only one @Extern annotation makes sense — stop after the first one
            break;
        }
    }

    // ── Process @k::ffi::CString on parameters ───────────────────────────
    // Validate that each @CString-annotated parameter belongs to an @Extern("C")
    // function and that its K type is an addresser (ref, ptr, view, link or owner)
    // to char.  Drain (#) triggers a warning and is treated as reference.
    // byte triggers a warning. Any other non-character addressed type is rejected.
    for (auto& param : fn.parameters()) {
        for (auto& ann_inst : param->get_annotations()) {
            if (!ann_inst.resolved_type) continue;
            std::string fq = ann_inst.resolved_type->get_fq_name();
            if (fq != "k::ffi::CString" && fq != "::k::ffi::CString") continue;

            if (!fn.is_extern()) {
                validate_ffi_cstring_parameter(*this, fn, *param, param->get_type());
            }
            param->set_ffi_cstring(true);
            if (type::is_resolved(param->get_type()) && !param->is_ffi_cstring_type_validated()) {
                validate_ffi_cstring_parameter(*this, fn, *param, param->get_type());
                param->set_ffi_cstring_type_validated();
            }
            // Only process the first @CString occurrence per parameter
            break;
        }
    }
}

/**
 * Reject two overloads that differ only by a strong alias (typedef).
 *
 * A typedef is a nominal layer over an identical representation and mangles to
 * its underlying type, so 'f(identifier)' and 'f(int)' would produce the same
 * symbol. Rather than let them collide at link time, report a dedicated error.
 */
void signature_resolver::check_typedef_overload(function& fn) {
    auto holder = std::dynamic_pointer_cast<function_holder>(fn.parent<element>());
    if (!holder) return;

    auto params_of = [](const function& f) {
        std::vector<std::shared_ptr<type>> types;
        for (const auto& p : const_cast<function&>(f).parameters()) {
            types.push_back(p ? p->get_type() : nullptr);
        }
        return types;
    };

    const auto mine = params_of(fn);

    for (const auto& other : holder->get_functions(fn.get_short_name())) {
        if (!other || other.get() == &fn || other->is_template()) continue;
        const auto theirs = params_of(*other);
        if (theirs.size() != mine.size()) continue;

        bool all_layout_equal = true;
        bool any_nominal_diff = false;
        for (size_t i = 0; i < mine.size(); ++i) {
            if (!type::are_layout_equal(mine[i], theirs[i])) { all_layout_equal = false; break; }
            if (!type::are_equal(mine[i], theirs[i])) any_nominal_diff = true;
        }
        if (all_layout_equal && any_nominal_diff) {
            throw_error(static_cast<unsigned int>(k::diag::alias_diag::ERR_TYPEDEF_OVERLOAD_FORBIDDEN),
                        fn.get_ast_function_decl() ? lex::opt_any_lexeme{lex::any_lexeme{fn.get_ast_function_decl()->name}} : lex::opt_any_lexeme{},
                        "Overloads of '{}' differ only by a typedef: a typedef never distinguishes "
                        "a signature, both declarations mangle to the same symbol",
                        {fn.get_short_name()});
        }
    }
}

void signature_resolver::visit_function(function& fn) {
    // Skip template definitions — they are not instantiated yet.
    if (fn.is_template()) return;
    if (auto owner = fn.get_owner(); owner && owner->is_template()) return;

    // Resolve this-parameter type
    if (fn.is_member() && !fn.is_static()) {
        if (auto this_param = fn.get_this_parameter()) {
            this_param->accept(*this);
        }
    }

    // Resolve regular parameter types
    for (auto param : fn.parameters()) {
        param->accept(*this);
    }

    // Resolve return type if still unresolved
    if (fn.get_return_type() && !type::is_resolved(fn.get_return_type())) {
        // Explicit "void" return type: normalize to null (same as omitting the return type)
        if (auto unres = std::dynamic_pointer_cast<unresolved_type>(fn.get_return_type())) {
            if (unres->type_id().to_string() == "void") {
                fn.set_return_type(nullptr);
            } else if (!unres->has_template_args() && fn.is_member() && fn.get_owner() && unres->type_id().size() == 1) {
                const auto& short_name = unres->type_id().front();
                if (short_name == fn.get_owner()->get_short_name()) {
                    fn.set_return_type(fn.get_owner()->get_struct_type());
                } else if (auto sh = dynamic_cast<aggregate_holder*>(fn.get_owner()->parent<element>().get())) {
                    if (auto sib = sh->get_aggregate(short_name)) {
                        fn.set_return_type(sib->get_struct_type());
                    }
                }
                if (!fn.get_return_type() || !type::is_resolved(fn.get_return_type())) {
                    if (auto uh = dynamic_cast<union_holder*>(fn.get_owner()->parent<element>().get())) {
                        if (auto un_sib = uh->get_union(short_name)) {
                            fn.set_return_type(un_sib->get_struct_type());
                        }
                    }
                }
                if ((!fn.get_return_type() || !type::is_resolved(fn.get_return_type()))
                    && !unres->type_id().has_root_prefix()
                    && !unres->get_definition_namespace()
                    && !scope_lookup::lookup_alias(fn.shared_as<const element>(), unres->type_id())) {
                    if (auto en = scope_lookup::lookup_enumeration(fn.shared_as<element>(), short_name)) {
                        fn.set_return_type(en->get_enum_type());
                    }
                }
                if (!fn.get_return_type() || !type::is_resolved(fn.get_return_type())) {
                    auto resolved = _context->resolve_type(fn.get_return_type());
                    if (resolved && type::is_resolved(resolved)) {
                        fn.set_return_type(_context->collapse_callable_addresser(resolved));
                    }
                }
            } else {
                auto resolved = _context->resolve_type(fn.get_return_type());
                if (resolved && type::is_resolved(resolved)) {
                    fn.set_return_type(_context->collapse_callable_addresser(resolved));
                }
            }
        } else {
            auto resolved = _context->resolve_type(fn.get_return_type());
            if (resolved && type::is_resolved(resolved)) {
                fn.set_return_type(_context->collapse_callable_addresser(resolved));
            }
        }
    }

    if (fn.get_return_type()) {
        fn.set_return_type(_context->collapse_callable_addresser(fn.get_return_type()));
    }

    // Recompute the mangled name now that parameter and return types are resolved.
    // The name is first cached at name-assignment time (named_element::update_names),
    // before parameter types are resolved. At that point an addresser-to-class type
    // (e.g. 'const String&', a reference whose pointee is an as-yet-unresolved
    // struct_type) mangles to an empty pointee. Two overloads that differ only by such
    // a parameter would then collide — e.g. String(const String&) vs
    // String(const StringBuilder&), both mangling to '...C1ERK'. Recomputing here, once
    // the referenced aggregates are resolved, yields the fully-qualified pointee and a
    // distinct symbol for each overload.
    if (!fn.is_extern()) {
        fn.update_mangled_name();
    }

    check_typedef_overload(fn);

    // Do NOT visit the function body — that is the job of type_reference_resolver.
}

namespace {

std::vector<std::shared_ptr<return_statement>> collect_return_statements(const std::shared_ptr<statement>& root) {
    std::vector<std::shared_ptr<return_statement>> returns;
    std::function<void(const std::shared_ptr<statement>&)> scan;
    scan = [&](const std::shared_ptr<statement>& stmt) {
        if (!stmt) return;
        if (auto ret = std::dynamic_pointer_cast<return_statement>(stmt)) {
            returns.push_back(ret);
            return;
        }
        // Every nested statement kind must be visited: a return hidden in an
        // unvisited body would write into the sret slot aliased by the candidate,
        // which the candidate's cleanup would then destroy.
        if (auto sub_block = std::dynamic_pointer_cast<k::model::block>(stmt)) {
            for (auto& nested : sub_block->get_statements()) scan(nested);
        } else if (auto if_stmt = std::dynamic_pointer_cast<if_else_statement>(stmt)) {
            scan(if_stmt->get_then_stmt());
            scan(if_stmt->get_else_stmt());
        } else if (auto while_stmt = std::dynamic_pointer_cast<while_statement>(stmt)) {
            scan(while_stmt->get_nested_stmt());
        } else if (auto switch_stmt = std::dynamic_pointer_cast<switch_statement>(stmt)) {
            scan(switch_stmt->get_body_stmt());
        } else if (auto case_stmt = std::dynamic_pointer_cast<case_statement>(stmt)) {
            scan(case_stmt->get_nested_stmt());
        } else if (auto default_stmt = std::dynamic_pointer_cast<default_statement>(stmt)) {
            scan(default_stmt->get_nested_stmt());
        } else if (auto for_stmt = std::dynamic_pointer_cast<for_statement>(stmt)) {
            scan(for_stmt->get_nested_stmt());
        } else if (auto foreach_stmt = std::dynamic_pointer_cast<foreach_statement>(stmt)) {
            scan(foreach_stmt->get_nested_stmt());
        } else if (auto try_stmt = std::dynamic_pointer_cast<try_catch_statement>(stmt)) {
            scan(try_stmt->get_try_body());
            for (auto& clause : try_stmt->get_catch_clauses()) {
                if (clause) scan(clause->get_body());
            }
            scan(try_stmt->get_finally_body());
        }
    };
    scan(root);
    return returns;
}

std::shared_ptr<symbol_expression> returned_variable_symbol(const std::shared_ptr<expression>& expr) {
    auto sym = std::dynamic_pointer_cast<symbol_expression>(expr);
    if (!sym) {
        // Could be wrapped in a load_value_expression
        if (auto lv = std::dynamic_pointer_cast<load_value_expression>(expr))
            sym = std::dynamic_pointer_cast<symbol_expression>(lv->sub_expr());
    }
    return sym;
}

std::shared_ptr<variable_statement> find_nrvo_candidate(function& fn) {
    // Named return variable: guaranteed NRVO.
    if (fn.has_named_return_var()) return fn.get_named_return_var();
    // Otherwise scan all return statements: when every one returns the same named local
    // variable, it is the candidate.
    auto blk = fn.get_block();
    if (!blk) return nullptr;
    std::shared_ptr<variable_statement> nrvo_var;
    bool nrvo_eligible = true;
    for (auto& ret : collect_return_statements(blk)) {
        auto expr = ret->get_expression();
        if (!expr) continue;
        auto sym = returned_variable_symbol(expr);
        auto var_stmt = sym && sym->is_variable_def()
            ? std::dynamic_pointer_cast<variable_statement>(sym->get_variable_def()) : nullptr;
        if (!var_stmt || !type::is_struct(var_stmt->get_type())) {
            nrvo_eligible = false;
        } else if (!nrvo_var) {
            nrvo_var = var_stmt;
        } else if (nrvo_var != var_stmt) {
            nrvo_eligible = false; // different variables in different returns
        }
    }
    return nrvo_eligible ? nrvo_var : nullptr;
}

/**
 * A returned local of a class without copy constructor that is not the NRVO candidate:
 * codegen would copy it into the return slot, and a class is never copied implicitly.
 */
std::shared_ptr<return_statement> find_class_return_needing_copy(function& fn, const std::shared_ptr<ns>& root) {
    auto blk = fn.get_block();
    if (!blk || !type::is_struct(fn.get_return_type()) || fn.has_named_return_var()) return nullptr;
    const auto candidate = find_nrvo_candidate(fn);
    for (auto& ret : collect_return_statements(blk)) {
        auto expr = ret->get_expression();
        auto sym = expr ? returned_variable_symbol(expr) : nullptr;
        auto var_stmt = sym && sym->is_variable_def()
            ? std::dynamic_pointer_cast<variable_statement>(sym->get_variable_def()) : nullptr;
        if (var_stmt && var_stmt != candidate && type::is_struct(var_stmt->get_type())
            && find_class_without_copy(var_stmt->get_type(), root)) {
            return ret;
        }
    }
    return nullptr;
}

} // namespace

namespace {

// Catch up bodies cloned after Pass A without repeating declaration, layout,
// or constructor-initializer synthesis. Keep concrete targets installed by cloning.
class instantiated_body_symbol_resolver : public symbol_resolver {
public:
    using symbol_resolver::symbol_resolver;

    void resolve_body(function& fn) {
        // On-demand clones can still lack the declaration of a nested union's Kind.
        // Finish that declaration before binding symbols, using the existing pass.
        for (auto owner = fn.get_owner(); owner; owner = owner->ancestor<aggregate>()) {
            for (auto& child : owner->get_children()) {
                if (auto un = std::dynamic_pointer_cast<union_type_def>(child);
                    un && !un->get_kind_enum()) {
                    aggregate_type_resolver declarations(*this, _context, _unit);
                    un->accept(declarations);
                }
            }
        }
        _function_stack.push_back(fn.shared_as<function>());
        auto pop_function = k::make_scope_exit([this] { _function_stack.pop_back(); });
        for (auto& param : fn.parameters()) {
            if (auto expr = param->get_init_expr()) expr->accept(*this);
            if (auto expr = param->get_default_expr()) expr->accept(*this);
        }
        if (auto body = fn.get_existing_block()) body->accept(*this);
    }

protected:
    void visit_symbol_expression(symbol_expression& symbol) override {
        if (symbol.is_variable_def()) {
            auto variable = symbol.get_variable_def();
            auto variable_element = std::dynamic_pointer_cast<element>(variable);
            for (auto owner = variable_element ? variable_element->parent<element>() : nullptr; owner;
                 owner = owner->parent<element>()) {
                auto aggregate_owner = std::dynamic_pointer_cast<aggregate>(owner);
                auto function_owner = std::dynamic_pointer_cast<function>(owner);
                if ((aggregate_owner && aggregate_owner->is_template())
                    || (function_owner && function_owner->is_template())) {
                    // Model-built capture arguments can still point to the
                    // template's parameter/local rather than its concrete clone.
                    auto target = resolve_symbol(symbol, name(variable->get_short_name()));
                    if (auto var = std::get_if<std::shared_ptr<variable_definition>>(&target)) {
                        symbol.set_target(*var);
                        check_variable_visibility(**var, symbol);
                        return;
                    }
                    throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F003),
                        symbol.first_lexeme(),
                        "Internal error: cloned variable '{}' has no binding in its instantiated scope",
                        {variable->get_short_name()});
                }
            }
        }
        if (!symbol.is_resolved()) {
            symbol_resolver::visit_symbol_expression(symbol);
        }
    }
};

} // namespace

void type_reference_resolver::resolve_redirect(function& fn) {
    lex::opt_any_lexeme location;
    auto ast = fn.get_ast_function_decl();
    if (ast) location = lex::any_lexeme{ast->name};
    auto fail = [&](const std::string& reason) {
        throw_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_REDIRECT_INCOMPATIBLE_SIG),
            location, "Function redirector '{}' has an incompatible signature with target '{}': {}",
            {fn.get_fq_name(), fn.get_redirect_target_name().to_string(), reason});
    };
    auto effective_parameters = [](function& function) {
        std::vector<std::shared_ptr<parameter>> result;
        if (function.is_member() && !function.is_static()) {
            function.create_this_parameter();
            result.push_back(function.get_this_parameter());
        }
        for (const auto& parameter : function.parameters()) result.push_back(parameter);
        return result;
    };
    auto compatible_parameters = [&](function& target) {
        auto source_parameters = effective_parameters(fn);
        auto target_parameters = effective_parameters(target);
        if (source_parameters.size() != target_parameters.size()) return false;
        for (size_t i = 0; i < source_parameters.size(); ++i) {
            auto source_type = source_parameters[i]->get_type();
            auto target_type = target_parameters[i]->get_type();
            if (type::are_equal(source_type, target_type)) continue;
            // A documented member re-export may use an ancestor implementation.
            // Only its implicit receiver is projected; explicit arguments remain exact.
            if (i == 0 && fn.is_member() && !fn.is_static()
                && target.is_member() && !target.is_static()
                && can_project_redirect_receiver(source_type, target_type)) continue;
            return false;
        }
        return true;
    };

    auto target = fn.get_redirect_target();
    if (!target) {
        symbol_resolver symbols(*this, _context, _unit);
        fn.accept(symbols);
        target = fn.get_redirect_target();
    }
    if (!target) {
        fail("no resolved target");
        return;
    }

    std::vector<std::shared_ptr<function>> candidates{target};
    if (std::dynamic_pointer_cast<imported_function>(target)) {
        // Imported free functions are parented to the consumer root, not their
        // source namespace. Consumer homonyms are not source overloads.
        for (const auto* imported : _unit.find_imported_functions(target->get_name().without_root_prefix())) {
            auto candidate = _unit.get_or_create_imported_function(imported, _context);
            if (std::find(candidates.begin(), candidates.end(), candidate) == candidates.end())
                candidates.push_back(std::move(candidate));
        }
    } else if (auto holder = std::dynamic_pointer_cast<function_holder>(target->parent<element>())) {
        candidates = holder->get_functions(target->get_short_name());
    }
    std::vector<std::shared_ptr<type>> disambiguation;
    if (ast && ast->redirect_has_param_types) {
        for (const auto& spec : ast->redirect_param_types) {
            disambiguation.push_back(resolve_type_chain(_context->from_type_specifier(*spec), &fn));
        }
    }
    std::vector<std::shared_ptr<function>> matching;
    size_t best_receiver_score = 3;
    const auto source_parameters = effective_parameters(fn);
    for (auto& candidate : candidates) {
        if (candidate->is_template()) continue;
        for (auto& parameter : effective_parameters(*candidate)) resolve_parameter_type(*parameter);
        bool matches = true;
        if (ast && ast->redirect_has_param_types) {
            matches = candidate->parameters().size() == disambiguation.size();
            for (size_t i = 0; matches && i < disambiguation.size(); ++i) {
                matches = type::are_equal(candidate->parameters()[i]->get_type(), disambiguation[i]);
            }
        } else {
            matches = compatible_parameters(*candidate);
        }
        if (matches) {
            const auto target_parameters = effective_parameters(*candidate);
            size_t score = 0;
            if (!source_parameters.empty() && !target_parameters.empty()
                && !type::are_equal(source_parameters.front()->get_type(),
                                    target_parameters.front()->get_type())) {
                score = 1;
                auto source_type = source_parameters.front()->get_type();
                auto target_type = target_parameters.front()->get_type();
                if (type::is_reference(source_type) && type::is_reference(target_type)
                    && type::is_const(source_type->get_subtype()) != type::is_const(target_type->get_subtype()))
                    score = 2;
            }
            if (score < best_receiver_score) {
                matching.clear();
                best_receiver_score = score;
            }
            if (score == best_receiver_score) matching.push_back(candidate);
        }
    }
    if (matching.size() > 1) {
        throw_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_REDIRECT_AMBIGUOUS),
            location, "Function redirector '{}' has several matching targets named '{}'",
            {fn.get_fq_name(), fn.get_redirect_target_name().to_string()});
    }
    if (matching.size() == 1) target = matching.front();
    else if (ast && ast->redirect_has_param_types) {
        fail("no overload matches the target parameter type list");
    }
    fn.set_redirect_target(target);
    if (target->is_redirected() && _resolving_functions.contains(target.get())) {
        throw_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_REDIRECT_CHAIN_CYCLE),
            location, "Circular redirect chain detected involving function '{}'", {fn.get_short_name()});
    }
    if (target->is_abstract_func())
        throw_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_REDIRECT_SELF_REF), location,
            "Function redirector '{}' targets abstract function '{}', which has no implementation",
            {fn.get_short_name(), target->get_short_name()});
    if (target->is_deleted())
        throw_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_REDIRECT_INCOMPATIBLE_SIG), location,
            "Function redirector '{}' targets deleted function '{}'",
            {fn.get_short_name(), target->get_short_name()});
    target->accept(*this);
    if (!compatible_parameters(*target)) fail("parameter types or arity differ");
    auto target_parameters = effective_parameters(*target);
    if (!type::are_equal(fn.get_return_type(), target->get_return_type()))
        fail("return types differ");
    auto receiver = implementation_receiver_type(*target);
    if (!receiver && fn.is_member() && !fn.is_static() && !target_parameters.empty())
        receiver = target_parameters.front()->get_type();
    fn.set_redirect_receiver_type(receiver);
    for (const auto& thrown : target->get_throws_spec()) {
        bool covered = std::any_of(fn.get_throws_spec().begin(), fn.get_throws_spec().end(),
            [&](const auto& allowed) {
                if (type::are_equal(thrown, allowed)) return true;
                auto thrown_struct = std::dynamic_pointer_cast<struct_type>(thrown);
                auto allowed_struct = std::dynamic_pointer_cast<struct_type>(allowed);
                return thrown_struct && allowed_struct && thrown_struct->get_struct()
                    && allowed_struct->get_struct()
                    && thrown_struct->get_struct()->is_derived_from(allowed_struct->get_struct());
            });
        if (!covered) fail("the target throws an exception not covered by the redirector");
    }
    // Validate every edge before flattening: a chain cannot hide an invalid
    // intermediate declaration behind a compatible final implementation.
    if (target->is_redirected()) fn.set_redirect_target(target->get_redirect_target());
}

void type_reference_resolver::ensure_function_this_parameter(function& fn) {
    if (fn.is_member() && !fn.is_static()) {
        if (!fn.get_this_parameter()) {
            // Ensure the owning aggregate has a resolved struct_type (needed for 'this' type).
            // This can happen for template-instantiated base interfaces whose struct_type
            // was not yet created or resolved (e.g. Collection<int> instantiated as base of LinkedList<int>).
            auto owner = fn.get_owner();
            if (owner) {
                if (!owner->get_struct_type()) {
                    auto st = std::make_shared<struct_type>(
                        owner->get_short_name(), owner->shared_as<aggregate>());
                    _context->add_struct(st);
                    owner->set_struct_type(st);
                }
                if (!owner->get_struct_type()->is_resolved()) {
                    _context->resolve_types();
                }
            }
            fn.create_this_parameter();
        }
        fn.get_this_parameter()->accept(*this);
    }
}

void type_reference_resolver::catch_up_instantiated_body_symbols(function& fn) {
    // Both free-function and aggregate instantiations reach this entry point.
    // Nested non-template members also inherit the skipped Pass A from their owner.
    // The catch-up covers parameter initializers/defaults and the block, and must
    // precede parameter typing: it is not a body-isolated step.
    bool instantiated_body = fn.is_instantiation();
    for (auto owner = fn.get_owner(); owner; owner = owner->ancestor<aggregate>()) {
        if (owner->is_instantiation()) {
            instantiated_body = true;
            break;
        }
    }
    if (instantiated_body) {
        instantiated_body_symbol_resolver symbols(*this, _context, _unit);
        symbols.resolve_body(fn);
    }
}

void type_reference_resolver::resolve_function_signature(function& fn) {
    for(auto param : fn.parameters()) {
        param->accept(*this);
    }

    // Cloned template declarations missed the initial symbol-resolution pass.
    const auto unresolved_annotation = [](const auto& ann) { return !ann.resolved_type; };
    if (std::any_of(fn.get_annotations().begin(), fn.get_annotations().end(), unresolved_annotation)
        || std::any_of(fn.parameters().begin(), fn.parameters().end(), [&](const auto& param) {
               return std::any_of(param->get_annotations().begin(), param->get_annotations().end(),
                                  unresolved_annotation);
           })) {
        symbol_resolver annotation_resolver(*this, _context, _unit);
        for (const auto& param : fn.parameters()) {
            if (std::any_of(param->get_annotations().begin(), param->get_annotations().end(),
                            unresolved_annotation))
                param->accept(annotation_resolver);
        }
        annotation_resolver.resolve_function_annotations(fn);
    }
    for (const auto& param : fn.parameters()) {
        if (param->is_ffi_cstring() && !param->is_ffi_cstring_type_validated()) {
            validate_ffi_cstring_parameter(*this, fn, *param, param->get_type());
            param->set_ffi_cstring_type_validated();
        }
    }

    // Resolve return type if still unresolved (e.g. member functions returning StructType&)
    if (fn.get_return_type() && !type::is_resolved(fn.get_return_type())) {
        auto resolved = resolve_type_chain(fn.get_return_type(), &fn);
        if (resolved && !type::contains_unresolved(resolved)) {
            fn.set_return_type(_context->collapse_callable_addresser(resolved));
        }
    }
    if (fn.get_return_type() && !type::is_resolved(fn.get_return_type())) {
        // Explicit "void" return type: normalize to null (same as omitting the return type)
        if (auto unres = std::dynamic_pointer_cast<unresolved_type>(fn.get_return_type())) {
            if (unres->type_id().to_string() == "void") {
                fn.set_return_type(nullptr);
            } else {
                if (!unres->has_template_args() && fn.is_member() && fn.get_owner() && unres->type_id().size() == 1) {
                    const auto& short_name = unres->type_id().front();
                    if (short_name == fn.get_owner()->get_short_name()) {
                        fn.set_return_type(fn.get_owner()->get_struct_type());
                    } else if (auto sh = dynamic_cast<aggregate_holder*>(fn.get_owner()->parent<element>().get())) {
                        if (auto sib = sh->get_aggregate(short_name)) {
                            fn.set_return_type(sib->get_struct_type());
                        }
                    }
                }
                auto resolved = _context->resolve_type(fn.get_return_type());
                if (resolved && type::is_resolved(resolved)) {
                    fn.set_return_type(_context->collapse_callable_addresser(resolved));
                } else if (unres->has_template_args()) {
                    // Template type (e.g. Expected<R,E>) — try to instantiate using the
                    // function's stored substitution map (set when this is a concrete
                    // template instantiation, e.g. expected__int_int).
                    auto tpl_resolved = try_instantiate_template_type(unres, fn);
                    // Accept even if the struct_type's LLVM type is not yet materialized.
                    if (tpl_resolved && (type::is_resolved(tpl_resolved)
                            || std::dynamic_pointer_cast<struct_type>(tpl_resolved))) {
                        fn.set_return_type(_context->collapse_callable_addresser(tpl_resolved));
                    }
                }
            }
        } else {
            auto resolved = _context->resolve_type(fn.get_return_type());
            if (resolved && type::is_resolved(resolved)) {
                fn.set_return_type(_context->collapse_callable_addresser(resolved));
            } else {
                // Try full chain resolution for wrapper types around unresolved templates.
                // Accept the result even if its LLVM type is not yet materialized (struct_type
                // without LLVM type), as long as no unresolved_type nodes remain.
                auto resolved2 = resolve_type_chain(fn.get_return_type(), &fn);
                if (resolved2 && !type::contains_unresolved(resolved2)) {
                    fn.set_return_type(_context->collapse_callable_addresser(resolved2));
                }
            }
        }
    }

    if (fn.get_return_type()) {
        fn.set_return_type(_context->collapse_callable_addresser(fn.get_return_type()));
    }

    if (auto imported = fn.get_imported_redirect_contract()) {
        auto fail = [&](const std::string& reason) {
            throw_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_REDIRECT_INCOMPATIBLE_SIG),
                fn.get_interest_lexeme(), "Imported redirect '{}' has an invalid implementation contract: {}",
                {fn.get_fq_name(), reason});
        };
        if (imported->symbol.empty()) fail("the provider symbol is empty");
        const bool source_member = fn.is_member() && !fn.is_static();
        if (imported->receiver_type) {
            imported->receiver_type = resolve_type_chain(imported->receiver_type, &fn);
            if (!imported->receiver_type || type::contains_unresolved(imported->receiver_type))
                fail("the provider receiver type is unresolved");
            auto source_receiver = source_receiver_type(fn);
            if (!can_project_redirect_receiver(source_receiver, imported->receiver_type))
                fail("the provider receiver is incompatible with the source signature");
        } else if (source_member || imported->is_member) {
            fail("the provider receiver type is missing");
        }
        fn.set_imported_redirect_contract(std::move(*imported));
    }

    // Resolve throws spec types from raw names
    if (!fn.get_throws_spec_raw().empty()
        && fn.get_throws_spec_raw().size() != fn.get_throws_spec().size()) {
        lex::opt_any_lexeme throws_lexeme;
        if (auto ast_fd = fn.get_ast_function_decl()) throws_lexeme = lex::any_lexeme{ast_fd->name};

        auto exceptions = resolve_raw_function_throws(fn, throws_lexeme);
        const auto& existing = fn.get_throws_spec();
        exceptions.insert(exceptions.end(), existing.begin(), existing.end());
        fn.set_throws_spec(std::move(exceptions));
    }

    // Recompute the mangled name now that parameter and return types are fully resolved.
    // signature_resolver already recomputes it once, but some type kinds (notably
    // enumerations) are only resolved by this pass, and a parameter still carrying an
    // unresolved_type mangles to a placeholder. Two overloads differing only by such a
    // parameter would then keep provisional — and possibly colliding — symbols.
    if (!fn.is_extern()) {
        fn.update_mangled_name();
    }
}

void type_reference_resolver::resolve_function_implementation(function& fn) {
    // Redirected functions have no body to visit
    if (fn.is_redirected()) {
        resolve_redirect(fn);
        if (auto target = fn.get_redirect_target()) {
            auto owner = scope_lookup::enclosing_namespace(*target);
            if (owner && owner->get_short_name().starts_with("__kdi_private_"))
                check_function_visibility(*target, fn);
        }
    } else {
        _function_stack.push_back(fn.shared_as<function>());
        auto pop_function = k::make_scope_exit([this] { _function_stack.pop_back(); });
        if (fn._block) {
            visit_block(*fn._block);
            if (auto ret = find_class_return_needing_copy(fn, _unit.get_root_namespace())) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_TYPE_NOT_COPYABLE),
                    ret->get_first_lexeme(),
                    "Type '{}' is not copyable: returning a local here needs a copy because it is not the "
                    "only value returned by '{}'{}",
                    {fn.get_return_type()->to_string(), fn.get_short_name(),
                     class_copy_opt_in_advice(fn.get_return_type(), _unit.get_root_namespace())});
            }
        }
    }

    // Recipes retain dependent signatures until instantiated; check each concrete
    // operator once, after both lexical return typing and body return deduction.
    const auto operator_name = fn.has_tpl_args() ? fn.get_tpl_base_name() : fn.get_short_name();
    if (fn.is_operator() && k::op::is_assignment_operator(operator_name) && !fn.is_deleted()) {
        auto owner = fn.get_owner();
        auto owner_type = owner ? owner->get_struct_type() : nullptr;
        if (owner_type) {
            lex::opt_any_lexeme location;
            if (auto ast = fn.get_ast_function_decl()) {
                location = ast->operator_symbol ? ast->operator_symbol : ast->operator_;
                if (!location) location = lex::any_lexeme{ast->name};
            }
            const auto display_name = "operator" + k::op::get_operator_symbol(operator_name);
            const auto owner_name = format_user_type(owner_type);
            const auto expected_name = format_user_type(owner_type->get_reference());
            if (!fn.has_return_type()) {
                warn(static_cast<unsigned int>(k::diag::structure_diag::WARN_CONST_STRUCT_NON_CONST_BASE),
                    location,
                    "Assignment operator '{}' in '{}' has no return type; "
                    "conventionally it should return '{}' to allow chaining (e.g. a = b = c)",
                    {display_name, owner_name, expected_name});
            } else if (!type::contains_unresolved(fn.get_return_type())) {
                auto ret = type::canonical(fn.get_return_type());
                auto reference = std::dynamic_pointer_cast<reference_type>(ret);
                if (!reference ||
                    !type::are_equal(type::remove_const(reference->get_subtype()),
                                     type::remove_const(owner_type))) {
                    warn(static_cast<unsigned int>(k::diag::structure_diag::WARN_CONST_STRUCT_NON_CONST_MEMBER),
                        location,
                        "Assignment operator '{}' in '{}' returns '{}' instead of '{}'; "
                        "returning a reference to the owning type is recommended for chaining",
                        {display_name, owner_name, format_user_type(fn.get_return_type()), expected_name});
                }
            }
        }
    }
}

void type_reference_resolver::visit_function(function& fn) {
    // Skip template definitions — they are not instantiated yet.
    if (fn.is_template()) {
        trace("[type_reference_resolver::visit_function] skipping template '{}'", {fn.get_short_name()});
        return;
    }
    if (auto owner = fn.get_owner(); owner && owner->is_template()) {
        return;
    }
    if (_resolved_functions.contains(&fn) || !_resolving_functions.insert(&fn).second) return;
    auto finish_resolution = k::make_scope_exit([this, &fn] {
        _resolving_functions.erase(&fn);
    });
    trace("[type_reference_resolver::visit_function] '{}'", {fn.get_short_name()});

    ensure_function_this_parameter(fn);
    catch_up_instantiated_body_symbols(fn);
    resolve_function_signature(fn);
    infer_generated_copy_throws(fn);
    resolve_function_implementation(fn);
    _resolved_functions.insert(&fn);
}

void declaration_generator::visit_function(function &function) {
    // Skip template definitions — they are not instantiated yet.
    if (function.is_template()) {
        trace("[declaration_generator::visit_function] skipping template '{}'", {function.get_short_name()});
        return;
    }
    // Methods that still belong to a template definition are not concrete call targets.
    if (auto owner = function.get_owner(); owner && owner->is_template()) {
        return;
    }
    // Generic-function facades are never emitted: calls go to the erased synthesis.
    if (function.get_erased_target()) {
        return;
    }
    trace("[declaration_generator::visit_function] '{}'", {function.get_short_name()});
    // Deleted constructors must never be called; do not emit any LLVM declaration for them.
    if (function.is_deleted()) {
        return;
    }
    // Abstract functions have no body and must not be materialized (similar to deleted).
    if (function.is_abstract_func()) {
        return;
    }

    // Redirected functions: skip normal declaration, alias is created after all declarations
    if (function.is_redirected()) {
        return;
    }

    // Extern functions: emit a bare LLVM declaration with C linkage (no K mangling).
    // The symbol name is determined by the @k::ffi::Extern annotation, resolved
    // at link time from an external library.
    if (function.is_extern()) {
        std::vector<llvm::Type*> param_types;
        for (const auto& param : function.parameters()) {
            auto ptype = _context->get_llvm_type(param->get_type());
            if (!ptype || !llvm::FunctionType::isValidArgumentType(ptype)) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B),
                    param->get_first_lexeme(),
                    "Cannot declare native symbol '{}' for '{}': parameter '{}' of type '{}' has no valid LLVM ABI type",
                    {function.get_mangled_name(), function.get_fq_name(), param->get_short_name(),
                     param->get_type() ? param->get_type()->to_string() : "<null>"});
            }
            param_types.push_back(ptype);
        }
        llvm::Type* ret_type = nullptr;
        if (const auto& ret = function.get_return_type()) {
            ret_type = _context->get_llvm_type(ret);
        } else {
            ret_type = llvm::Type::getVoidTy(**_context);
        }
        if (!ret_type || !llvm::FunctionType::isValidReturnType(ret_type)) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B),
                function.get_first_lexeme(),
                "Cannot declare native symbol '{}' for '{}': return type '{}' has no valid LLVM ABI type",
                {function.get_mangled_name(), function.get_fq_name(),
                 function.get_return_type() ? function.get_return_type()->to_string() : "void"});
        }
        llvm::FunctionType* func_type = llvm::FunctionType::get(ret_type, param_types, false);
        // Use the mangled name — for extern functions this is the C symbol name.
        llvm::Function* func = nullptr;
        if (auto existing = _context->_module->getNamedValue(function.get_mangled_name())) {
            func = llvm::dyn_cast<llvm::Function>(existing);
            if (!func || func->getFunctionType() != func_type
                || func->getCallingConv() != llvm::CallingConv::C) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_DUPLICATE_MANGLED_NAME),
                    function.get_first_lexeme(),
                    "Native symbol '{0}' has an incompatible declaration for '{1}'",
                    {function.get_mangled_name(), function.get_fq_name()});
            }
        } else {
            func = llvm::Function::Create(func_type, llvm::Function::ExternalLinkage,
                function.get_mangled_name(), *_context->_module);
        }
        _context->_functions.insert({function.shared_as<k::model::function>(), func});
        return;
    }

    // Deferred body-check: if the function has no body and is not abstract, extern,
    // deleted, redirected, defaulted, or intrinsic, it is an error. This catches functions that
    // bypassed the model_builder body check because they carried annotations but those
    // annotations did not mark the function as extern.
    if (function.get_ast_function_decl() && !function.get_ast_function_decl()->content
        && !function.is_abstract_func() && !function.is_extern()
        && !function.is_deleted() && !function.is_redirected()
        && !function.is_defaulted()
        && !get_intrinsic_name(function).has_value()) {
        lex::opt_any_lexeme fn_lexeme;
        if (auto ast_fd = function.get_ast_function_decl()) fn_lexeme = lex::any_lexeme{ast_fd->name};
        throw_error(static_cast<unsigned int>(k::diag::function_diag::ERR_FUNC_INTERFACE_NOT_IMPLEMENTED), fn_lexeme,
            "Function '{}' has no body; a function body is required unless the function is abstract, "
            "declared inside an interface, or annotated with @ffi::Extern",
            {function.get_fq_name()});
    }

    // Parameter types:
    std::vector<llvm::Type*> param_types;
    if (function.is_member()  && !function.is_static()) {
        // Some synthesized/imported methods may bypass symbol_resolver.
        if (!function.get_this_parameter()) {
            if (auto owner = function.get_owner(); owner && owner->get_struct_type()) {
                function.create_this_parameter();
            }
        }
        // First parameter is the 'this' pointer
        auto this_param = function.get_this_parameter();
        if (!this_param || !this_param->get_type()) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B),
                function.get_first_lexeme(),
                "Cannot declare function '{}': missing this-parameter type",
                {function.get_fq_name()});
        }
        auto this_type = _context->get_llvm_type(this_param->get_type());
        if (!this_type || !llvm::FunctionType::isValidArgumentType(this_type)) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B),
                function.get_first_lexeme(),
                "Cannot declare function '{}': this-parameter type '{}' has no valid LLVM ABI type",
                {function.get_fq_name(), this_param->get_type()->to_string()});
        }
        param_types.push_back(this_type);
    }
    for(const auto& param : function.parameters()) {
        auto ptype = _context->get_llvm_type(param->get_type());
        if (!ptype || !llvm::FunctionType::isValidArgumentType(ptype)) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B),
                param->get_first_lexeme(),
                "Cannot declare function '{}': parameter '{}' of type '{}' has no valid LLVM ABI type",
                {function.get_fq_name(), param->get_short_name(),
                 param->get_type() ? param->get_type()->to_string() : "<null>"});
        }
        param_types.push_back(ptype);
    }

    // Return type, if any:
    llvm::Type* ret_type = nullptr;
    bool use_sret = false;
    if (dynamic_cast<destructor*>(&function) &&
        (function.is_virtual() || (function.get_owner() && function.get_owner()->has_vtable()))) {
        ret_type = llvm::PointerType::get(**_context, 0);
    } else if(const auto& ret = function.get_return_type()) {
        // Check for unresolved "void" — treat as void (no LLVM type)
        if (auto unres = std::dynamic_pointer_cast<unresolved_type>(ret)) {
            if (unres->type_id().to_string() == "void") {
                ret_type = llvm::Type::getVoidTy(**_context);
            }
        }
        if (!ret_type) {
            if (needs_sret_return(ret)) {
                // sret ABI: prepend a pointer parameter for the return value, actual return is void
                param_types.insert(param_types.begin(), llvm::PointerType::get(**_context, 0));
                ret_type = llvm::Type::getVoidTy(**_context);
                use_sret = true;
            } else {
                ret_type = _context->get_llvm_type(ret);
            }
        }
    } else {
        ret_type = llvm::Type::getVoidTy(**_context);
    }
    if (!ret_type || !llvm::FunctionType::isValidReturnType(ret_type)
        || (use_sret && !_context->get_llvm_type(function.get_return_type()))) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B),
            function.get_first_lexeme(),
            "Cannot declare function '{}': return type '{}' has no valid LLVM ABI type",
            {function.get_fq_name(),
             function.get_return_type() ? function.get_return_type()->to_string() : "void"});
    }

    if (function.get_mangled_name().empty()) {
        if (function.get_fq_name().empty()) {
            if (auto anc = function.ancestor<named_element>()) {
                function.assign_name(anc->get_name().with_back(function.get_short_name()));
            }
        }
        if (auto owner = function.get_owner()) {
            if (owner->get_mangled_name().empty()) {
                if (owner->get_fq_name().empty()) {
                    if (auto anc = owner->ancestor<named_element>()) {
                        owner->assign_name(anc->get_name().with_back(owner->get_short_name()));
                    }
                }
                owner->update_mangled_name();
            }
        }
        function.update_mangled_name();
    }

    // create the function:
    llvm::FunctionType *func_type = llvm::FunctionType::get(ret_type, param_types, false);
    llvm::Function *func = llvm::Function::Create(func_type, llvm::Function::ExternalLinkage, function.get_mangled_name(), *_context->_module);

    // Template instantiations use linkonce_odr + COMDAT so identical
    // instantiations are merged across translation units / modules (C++ ODR model).
    if (function.is_instantiation() ||
        (function.get_owner() && function.get_owner()->is_instantiation())) {
        apply_instantiation_linkage(*_context->_module, func, function.get_mangled_name());
    }

    if (use_sret) {
        // Mark the first parameter with the StructRet attribute
        func->addParamAttr(0, llvm::Attribute::get(**_context, llvm::Attribute::StructRet,
            _context->get_llvm_type(function.get_return_type())));
    }

    _context->_functions.insert({function.shared_as<k::model::function>(), func});

    // Declare content only when an explicit body already exists.
    // Do not call get_block() here, it would synthesize empty bodies for
    // signature-only imported templates.
    if (function._block) {
        function._block->accept(*this);
    }
}

/**
 * Generate LLVM IR for a function body.
 *
 * Steps:
 *   1. Resolve the LLVM Function from the context.
 *   2. Create entry basic block and reset per-function state.
 *   3. Handle sret (structure-return) ABI: add sret parameter.
 *   4. Perform NRVO analysis (Named Return Value Optimization).
 *   5. Allocate parameters and store incoming values.
 *   6. For constructors: emit pre-block IR (zero-init, parent ptr, copy ctor).
 *   7. Visit the function body block.
 *   8. For constructors: emit post-block IR (vptr stores, virtual base init).
 *   9. For destructors: emit cleanup (member/base destructor calls).
 *   10. Emit function epilogue (return, cleanup, dead instruction elimination).
 */
llvm::Function* implementation_generator::ensure_function_declared(k::model::function& function) {
    auto func_it = _context->_functions.find(function.shared_as<k::model::function>());
    if (func_it != _context->_functions.end()) return func_it->second;

    if (function.is_extern()) {
        if (function.is_external()) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_KDI_NATIVE_ABI_UNPROVEN),
                function.get_first_lexeme(),
                "Cannot establish native ABI for imported function '{}' (symbol '{}'): "
                "its validated LLVM declaration is unavailable",
                {function.get_fq_name(), function.get_mangled_name()});
        }
        if (function.get_mangled_name().empty()) function.update_mangled_name();
        declaration_generator declarations(*this, _compiler, _context, _unit);
        declarations.visit_function(function);
        func_it = _context->_functions.find(function.shared_as<k::model::function>());
        if (func_it != _context->_functions.end()) return func_it->second;
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B),
            function.get_first_lexeme(),
            "Cannot declare native symbol '{}' for '{}'",
            {function.get_mangled_name(), function.get_fq_name()});
    }

    if (function.get_mangled_name().empty()) {
        if (function.get_fq_name().empty()) {
            if (auto anc = function.ancestor<named_element>()) {
                function.assign_name(anc->get_name().with_back(function.get_short_name()));
            }
        }
        if (auto owner = function.get_owner()) {
            if (owner->get_mangled_name().empty()) {
                if (owner->get_fq_name().empty()) {
                    if (auto anc = owner->ancestor<named_element>()) {
                        owner->assign_name(anc->get_name().with_back(owner->get_short_name()));
                    }
                }
                owner->update_mangled_name();
            }
        }
        function.update_mangled_name();
    }

    // Late materialization path: template-instantiated functions (and their
    // transitively-instantiated base constructors) can appear after the main
    // declaration walk. Build their LLVM declaration on-demand.
    std::vector<llvm::Type*> late_param_types;
    if (function.is_member() && !function.is_static()) {
        if (!function.get_this_parameter()) {
            if (auto owner = function.get_owner(); owner && owner->get_struct_type()) {
                function.create_this_parameter();
            }
        }
        auto this_param = function.get_this_parameter();
        if (!this_param || !this_param->get_type()) {
            lex::opt_any_lexeme fn_lexeme;
            if (auto ast_fd = function.get_ast_function_decl()) fn_lexeme = lex::any_lexeme{ast_fd->name};
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B), fn_lexeme,
                "Internal error: LLVM function declaration not found for '{}' (missing this-parameter type)",
                {function.get_fq_name()});
        }
        auto* this_ty = _context->get_llvm_type(this_param->get_type());
        if (!this_ty || !llvm::FunctionType::isValidArgumentType(this_ty)) {
            lex::opt_any_lexeme fn_lexeme;
            if (auto ast_fd = function.get_ast_function_decl()) fn_lexeme = lex::any_lexeme{ast_fd->name};
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B), fn_lexeme,
                "Internal error: LLVM function declaration not found for '{}' (unresolved this-parameter LLVM type)",
                {function.get_fq_name()});
        }
        late_param_types.push_back(this_ty);
    }
    for (const auto& param : function.parameters()) {
        auto* ptype = _context->get_llvm_type(param->get_type());
        if (!ptype || !llvm::FunctionType::isValidArgumentType(ptype)) {
            lex::opt_any_lexeme fn_lexeme;
            if (auto ast_fd = function.get_ast_function_decl()) fn_lexeme = lex::any_lexeme{ast_fd->name};
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B), fn_lexeme,
                "Internal error: LLVM function declaration not found for '{}' (unresolved parameter type)",
                {function.get_fq_name()});
        }
        late_param_types.push_back(ptype);
    }

    llvm::Type* late_ret_type = nullptr;
    bool late_use_sret = false;
    if (dynamic_cast<destructor*>(&function) &&
        (function.is_virtual() || (function.get_owner() && function.get_owner()->has_vtable()))) {
        late_ret_type = llvm::PointerType::get(**_context, 0);
    } else if (const auto& ret = function.get_return_type()) {
        if (needs_sret_return(ret)) {
            late_param_types.insert(late_param_types.begin(), llvm::PointerType::get(**_context, 0));
            late_ret_type = llvm::Type::getVoidTy(**_context);
            late_use_sret = true;
        } else {
            late_ret_type = _context->get_llvm_type(ret);
        }
    } else {
        late_ret_type = llvm::Type::getVoidTy(**_context);
    }
    if (!late_ret_type || !llvm::FunctionType::isValidReturnType(late_ret_type)
        || (late_use_sret && !_context->get_llvm_type(function.get_return_type()))) {
        lex::opt_any_lexeme fn_lexeme;
        if (auto ast_fd = function.get_ast_function_decl()) fn_lexeme = lex::any_lexeme{ast_fd->name};
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B), fn_lexeme,
            "Internal error: LLVM function declaration not found for '{}' (unresolved return type)",
            {function.get_fq_name()});
    }

    llvm::FunctionType* late_ft = llvm::FunctionType::get(late_ret_type, late_param_types, false);
    llvm::Function* late_fn = nullptr;
    if (auto existing = _context->_module->getNamedValue(function.get_mangled_name())) {
        late_fn = llvm::dyn_cast<llvm::Function>(existing);
        if (!late_fn || late_fn->getFunctionType() != late_ft
            || late_fn->getCallingConv() != llvm::CallingConv::C) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_DUPLICATE_MANGLED_NAME),
                function.get_first_lexeme(),
                "Symbol '{}' has an incompatible LLVM ABI declaration for '{}'",
                {function.get_mangled_name(), function.get_fq_name()});
        }
    } else {
        late_fn = llvm::Function::Create(
            late_ft, llvm::Function::ExternalLinkage,
            function.get_mangled_name(), *_context->_module);
    }
    if (late_use_sret) {
        late_fn->addParamAttr(0, llvm::Attribute::get(**_context, llvm::Attribute::StructRet,
            _context->get_llvm_type(function.get_return_type())));
    }
    _context->_functions.insert({function.shared_as<k::model::function>(), late_fn});
    return late_fn;
}

void implementation_generator::visit_function(function &function) {
    // Skip template definitions — they are not instantiated yet.
    if (function.is_template()) {
        trace("[implementation_generator::visit_function] skipping template '{}'", {function.get_short_name()});
        return;
    }
    // Methods that still belong to a template definition are not concrete call targets.
    if (auto owner = function.get_owner(); owner && owner->is_template()) {
        return;
    }
    if (function.get_erased_target()) {
        return;
    }
    trace("[implementation_generator::visit_function] '{}'", {function.get_short_name()});
    // Deleted functions have no LLVM declaration and must never be implemented.
    if (function.is_deleted()) {
        return;
    }
    // Abstract functions have no body and must not be materialized.
    if (function.is_abstract_func()) {
        return;
    }
    // Extern functions have no body in this module (resolved at link time).
    if (function.is_extern()) {
        return;
    }
    // Redirected functions are handled via GlobalAlias in declaration pass.
    if (function.is_redirected()) {
        return;
    }
    // Declaration-only functions (e.g. imported signature-only methods) have no body.
    // They must not go through implementation generation.
    // Exception: intrinsic functions have their body generated by the compiler.
    if (!function._block && !function.is_compiler_generated()) {
        if (!get_intrinsic_name(function).has_value()) {
            return;
        }
    }

    // Constructors and destructors of a class that owns shared virtual bases exist as a
    // complete-object wrapper (C1/D1) and a canonical base-object body (C2/D2).
    if (_variant_target != &function && !get_intrinsic_name(function).has_value()) {
        std::shared_ptr<aggregate> variant_owner;
        if (auto ctor = function.shared_as<constructor>()) variant_owner = ctor->get_owner();
        else if (auto dtor = function.shared_as<destructor>()) variant_owner = dtor->get_owner();
        if (variant_owner && needs_base_object_variants(*variant_owner)) {
            const auto* outer_target = std::exchange(_variant_target, &function);
            const auto outer_mode = _variant_mode;
            auto variant_guard = k::make_scope_exit([&]() {
                _variant_target = outer_target;
                _variant_mode = outer_mode;
            });
            _variant_mode = ctor_variant_mode::complete;
            visit_function(function);
            forget_function_bindings(function);
            _variant_mode = ctor_variant_mode::base_object;
            visit_function(function);
            return;
        }
    }

    // Step 1: Resolve the LLVM Function from the context, materialising a late
    // declaration on-demand for template instantiations reachable only now.
    llvm::Function* func = ensure_function_declared(function);
    const bool variant_target = _variant_target == &function;
    const auto variant = variant_target ? _variant_mode : ctor_variant_mode::single;
    if (variant == ctor_variant_mode::base_object) {
        func = ensure_base_object_function(*_context, function.shared_as<model::function>());
        if (!func) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031),
                function.get_first_lexeme(),
                "Cannot declare the base-object variant of '{}'", {function.get_fq_name()});
        }
    }
    auto ctor_for_variant = function.shared_as<constructor>();
    const bool generated_copy_ctor = ctor_for_variant && ctor_for_variant->is_copy_constructor()
                                     && ctor_for_variant->is_compiler_generated();
    // The complete-object wrapper of a constructor builds the virtual bases and delegates the rest.
    const bool complete_wrapper = variant == ctor_variant_mode::complete && ctor_for_variant && !generated_copy_ctor;

    auto previous_function = std::exchange(_current_function, function.shared_as<model::function>());
    auto current_function_guard = k::make_scope_exit([&]() {
        _current_function = std::move(previous_function);
    });
    begin_function_debug_scope(function, func);
    auto debug_scope_guard = k::make_scope_exit([&]() {
        end_function_debug_scope();
    });
    auto previous_caught_metadata = std::exchange(_caught_exception_metadata, {});
    auto caught_metadata_guard = k::make_scope_exit([&]() {
        _caught_exception_metadata = std::move(previous_caught_metadata);
    });

    // Step 2: Create entry basic block and reset per-function state
    // create the function content:
    llvm::BasicBlock *block = llvm::BasicBlock::Create(**_context, "entry", func);
    _builder->SetInsertPoint(block);

    // Reset per-function state
    _retval_alloca = nullptr;
    _sret_ptr = nullptr;
    _nrvo_candidate = nullptr;
    _sret_destination = nullptr;
    _expression_temporaries.clear();
    _statement_guard.reset();
    _active_argument_cleanup = nullptr;
    _exc_ptr_slot = nullptr;
    _exc_sel_slot = nullptr;
    _dtor_flags.clear();
    _struct_param_dtor_flags.clear();
    _constructor_member_dtor_flags.clear();
    _constructor_initialized_members.clear();
    _vptr_reinstall_after = nullptr;
    _lpad_depth_counter = 0;
    _function_cleanup_depth = 0;
    _pending_return_result.reset();
    while (!_cleanup_blocks.empty()) _cleanup_blocks.pop();
    while (!_cleanup_vars_stack.empty()) _cleanup_vars_stack.pop();
    while (!_cleanup_scope_depth_stack.empty()) _cleanup_scope_depth_stack.pop();
    while (!_owner_params_stack.empty()) _owner_params_stack.pop();
    while (!_struct_params_stack.empty()) _struct_params_stack.pop();
    while (!_cleanup_lpad_stack.empty()) _cleanup_lpad_stack.pop();

    // Step 3: Handle sret (structure-return) ABI: add sret parameter
    // Determine if this function uses sret ABI
    const bool use_sret = function.has_return_type() && needs_sret_return(function.get_return_type());

    if (use_sret) {
        debug("[implementation_generator::visit_function] '{}' uses sret ABI", {function.get_short_name()});
        // Capture the sret argument (first LLVM argument, before 'this' or explicit params)
        auto arg_it_sret = func->arg_begin();
        llvm::Argument* sret_arg = &*(arg_it_sret);
        sret_arg->setName("sret");
        _sret_ptr = sret_arg;

        // Step 4: Perform NRVO analysis (Named Return Value Optimization)
        _nrvo_candidate = find_nrvo_candidate(function);
    }

    if (_nrvo_candidate) {
        debug("[implementation_generator::visit_function] '{}' NRVO candidate selected", {function.get_short_name()});
    }

    // If function has a non-void return type AND is NOT sret, pre-create an alloca for
    // the return value so that destructor calls can happen before the actual ret instruction.
    if (function.has_return_type() && !use_sret) {
        llvm::IRBuilder<> alloca_builder(&func->getEntryBlock(), func->getEntryBlock().begin());
        _retval_alloca = alloca_builder.CreateAlloca(
            _context->get_llvm_type(function.get_return_type()), nullptr, "retval");
    }

    // Capture arguments — for sret functions, first LLVM arg is sret, so skip it
    unsigned int debug_arg_index = 1;
    auto arg_it = func->arg_begin();
    if (use_sret) ++arg_it; // skip sret argument
    if (function.is_member() && !function.is_static()) {
        // First parameter is the 'this' pointer
        llvm::Argument *arg = &*(arg_it++);
        arg->setName("this");
        // Create dedicated local storage for "this" argument
        llvm::AllocaInst* alloca = _builder->CreateAlloca(llvm::PointerType::get(_context->llvm_context(), 0), nullptr, "this");
        _context->_function_this_variables.insert({function.shared_as<model::function>(), alloca});
        _context->_parameter_variables.insert({function.get_this_parameter(), alloca});
        // Read "this" param value and store it in dedicated local var
        _builder->CreateStore(arg, alloca);
        if (_debug_info && _current_debug_scope) {
            if (auto this_param = function.get_this_parameter()) {
                _debug_info->declare_parameter(*_builder, *this_param, alloca, debug_arg_index, _current_debug_scope);
                ++debug_arg_index;
            }
        }
    }
    for(const auto& param : function.parameters()) {
        // Iterate to get all explicit parameters
        llvm::Argument *arg = &*(arg_it++);
        arg->setName(param->get_short_name());
        // Create dedicated local storage for argument
        llvm::AllocaInst* alloca = _builder->CreateAlloca(_context->get_llvm_type(param->get_type()), nullptr, param->get_short_name());
        _context->_parameter_variables.insert({param, alloca});
        // Read param value and store it in dedicated local var
        _builder->CreateStore(arg, alloca);
        if (_debug_info && _current_debug_scope) {
            _debug_info->declare_parameter(*_builder, *param, alloca, debug_arg_index, _current_debug_scope);
        }
        ++debug_arg_index;
    }

    // Step 5: Allocate parameters and store incoming values
    // Collect owner-typed parameters for end-of-function cleanup (destroy + free on scope exit).
    // This enables RAII semantics for owner parameters: when a function receives an owner,
    // it takes ownership, and the object is destroyed when the function returns.
    {
        std::vector<std::shared_ptr<parameter>> owner_params;
        for (const auto& param : function.parameters()) {
            if (callee_cleans_owner_parameter(param->get_type())) owner_params.push_back(param);
        }
        // The complete-object wrapper owns its parameters until it hands them to the
        // base-object constructor, so a failing virtual-base initializer releases them.
        if (!owner_params.empty()) {
            _owner_params_stack.push(owner_params);
        }
    }

    // Collect struct-typed by-value parameters that have destructors.
    // These need destructor calls at function exit (they are copies owned by the callee).
    {
        std::vector<std::shared_ptr<parameter>> struct_params;
        for (const auto& param : function.parameters()) {
            auto pt = type::remove_const(type::canonical(param->get_type()));
            // Skip reference, pointer, link, view, owner types — only plain struct by value
            if (type::is_reference(pt) || type::is_pointer(pt) || type::is_link(pt)
                || type::is_view(pt) || type::is_owner(pt)) continue;
            if (auto st_type = std::dynamic_pointer_cast<struct_type>(pt)) {
                auto agg = st_type->get_struct();
                auto un = agg ? nullptr : find_union_by_struct_type(_unit.get_root_namespace(), st_type);
                if ((agg && agg->get_destructor())
                    || (un && value_type_needs_cleanup(st_type))) {
                    struct_params.push_back(param);
                    auto* flag = _builder->CreateAlloca(
                        llvm::Type::getInt1Ty(_context->llvm_context()), nullptr,
                        param->get_short_name() + ".destructible");
                    _builder->CreateStore(llvm::ConstantInt::getTrue(_context->llvm_context()), flag);
                    _struct_param_dtor_flags.emplace(param, flag);
                }
            }
        }
        if (!struct_params.empty()) {
            _struct_params_stack.push(struct_params);
        }
    }

    if (auto ctor = function.shared_as<constructor>();
        ctor && !get_intrinsic_name(function).has_value()
        && !(ctor->is_copy_constructor() && ctor->is_compiler_generated())) {
        for (const auto& [name, definition] : ctor->get_owner()->variables()) {
            auto member = std::dynamic_pointer_cast<member_variable_definition>(definition);
            if (!member) continue;
            // Only the complete-object wrapper owns the virtual bases; it builds nothing else.
            const bool is_vbase_field = name.rfind("__vbase_", 0) == 0;
            if (variant == ctor_variant_mode::base_object && is_vbase_field) continue;
            if (variant == ctor_variant_mode::complete && !is_vbase_field) continue;
            auto member_type = type::canonical(type::remove_const(member->get_type()));
            bool needs_cleanup = type::is_owner(member_type) || type::is_sized_array(member_type);
            if (auto st = std::dynamic_pointer_cast<struct_type>(member_type)) {
                needs_cleanup = !st->get_struct() || st->get_struct()->get_destructor();
            } else if (auto ct = std::dynamic_pointer_cast<callable_type>(member_type)) {
                needs_cleanup = ct->is_owner();
            }
            if (!needs_cleanup) continue;
            auto* flag = _builder->CreateAlloca(_builder->getInt1Ty(), nullptr,
                name + ".member_constructed");
            _builder->CreateStore(_builder->getFalse(), flag);
            _constructor_member_dtor_flags.emplace(member, flag);
        }
    }

    // Step 6: For constructors: emit pre-block IR (zero-init, parent ptr, copy ctor)
    // Constructor pre-block: zero-init, parent pointer, copy ctor, standalone vbase init
    if (emit_constructor_pre_block(function, func)) {
        return; // Function fully handled (e.g. generated copy constructor)
    }

    // Compiler-generated copy assignment operator
    if (emit_copy_assignment_operator(function, func)) {
        return; // Function fully handled
    }

    // ── Intrinsic dispatch ────────────────────────────────────────────────────
    // Functions annotated with @Intrinsic("...") bypass normal body generation.
    if (auto intrinsic = get_intrinsic_name(function)) {
        if (*intrinsic == "UniSlot::constructor" || *intrinsic == "UniSlot::destructor") {
            // Empty body: just emit ret void — no member ctor/dtor calls.
            // (zero-init was already done by emit_constructor_pre_block for ctors)
            _builder->CreateRetVoid();
            llvm::verifyFunction(*func);
            return;
        } else if (*intrinsic == "UniSlot::construct") {
            emit_intrinsic_unislot_construct(function, func);
            return;
        } else if (*intrinsic == "UniSlot::destruct") {
            emit_intrinsic_unislot_destruct(function, func);
            return;
        } else if (*intrinsic == "MultiSlot::constructor") {
            emit_intrinsic_multislot_constructor(function, func);
            return;
        } else if (*intrinsic == "MultiSlot::destructor") {
            emit_intrinsic_multislot_destructor(function, func);
            return;
        } else if (*intrinsic == "MultiSlot::allocate") {
            emit_intrinsic_multislot_allocate(function, func);
            return;
        } else if (*intrinsic == "MultiSlot::reallocate") {
            emit_intrinsic_multislot_reallocate(function, func);
            return;
        } else if (*intrinsic == "MultiSlot::deallocate") {
            emit_intrinsic_multislot_deallocate(function, func);
            return;
        } else if (*intrinsic == "MultiSlot::construct") {
            emit_intrinsic_multislot_construct(function, func);
            return;
        } else if (*intrinsic == "MultiSlot::destruct") {
            emit_intrinsic_multislot_destruct(function, func);
            return;
        } else if (*intrinsic == "MultiSlot::get") {
            emit_intrinsic_multislot_get(function, func);
            return;
        }
        // Unknown intrinsic — fall through to normal codegen (may fail)
    }

    // Step 6b: Set up function-level cleanup landing pad for owner/struct params.
    // This ensures that if the function body throws, owned parameters are freed
    // and struct-by-value parameters are destroyed during unwinding.
    bool has_func_level_cleanup = (!_owner_params_stack.empty() || !_struct_params_stack.empty()
        || !_constructor_member_dtor_flags.empty());
    if (has_func_level_cleanup) {
        auto& llvm_ctx = _context->llvm_context();
        auto* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);

        // Set personality function
        if (!func->hasPersonalityFn()) {
            auto& mod = _context->module();
            auto personality = mod.getOrInsertFunction("__gxx_personality_v0",
                llvm::FunctionType::get(i32_ty, true));
            func->setPersonalityFn(llvm::cast<llvm::Constant>(personality.getCallee()));
        }

        // Create per-function exception slots
        if (!_exc_ptr_slot) {
            auto* entry_bb = &func->getEntryBlock();
            llvm::IRBuilder<> alloca_builder(entry_bb, entry_bb->begin());
            auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
            _exc_ptr_slot = alloca_builder.CreateAlloca(ptr_ty, nullptr, "exc_ptr_cleanup_slot");
            _exc_sel_slot = alloca_builder.CreateAlloca(i32_ty, nullptr, "exc_sel_cleanup_slot");
        }

        // Any statement guard opened by the prologue must be closed before this outer context.
        finish_statement_guard();

        // Create function-level cleanup landing pad
        auto* func_lpad_bb = llvm::BasicBlock::Create(llvm_ctx, "func_cleanup_lpad");
        auto* func_cleanup_bb = llvm::BasicBlock::Create(llvm_ctx, "func_cleanup_unwind");

        cleanup_lpad_context func_ctx;
        func_ctx.lpad_bb = func_lpad_bb;
        func_ctx.cleanup_code_bb = func_cleanup_bb;
        func_ctx.continuation = cleanup_lpad_context::RESUME;
        func_ctx.chain_target_bb = nullptr;
        func_ctx.catch_exc_alloca = nullptr;
        func_ctx.catch_exc_sel_alloca = nullptr;
        func_ctx.depth = ++_lpad_depth_counter;
        _cleanup_lpad_stack.push(func_ctx);
        _function_cleanup_depth = func_ctx.depth;
    }

    // Step 7: Visit the function body block
    // Produce content
    if (complete_wrapper) {
        emit_complete_object_constructor_body(function, func);
    } else if (!(variant == ctor_variant_mode::complete && function.shared_as<destructor>())) {
        if (ctor_for_variant) {
            _vptr_reinstall_after = last_base_initializer(*function.get_block());
        }
        function.get_block()->accept(*this);
    }

    // Step 8: For constructors: emit post-block IR (vptr stores, virtual base init)
    // Constructor post-block: vptr stores of the object itself
    if (!complete_wrapper) emit_constructor_post_block(function);

    // Step 9: For destructors: emit cleanup (member/base destructor calls)
    // Destructor: member and base destructor calls
    emit_destructor_cleanup(function);

    // Keep the function cleanup handler active while a fallthrough return
    // destroys parameters. A completed named result still belongs to this
    // frame if one of those destructors throws.
    if (_builder->GetInsertBlock() && !_builder->GetInsertBlock()->getTerminator()
        && (!_owner_params_stack.empty() || !_struct_params_stack.empty())) {
        auto result = function.get_named_return_var();
        const bool protect_result = _sret_ptr && result && _dtor_flags.count(result);
        call_argument_cleanup_scope guard(*this, protect_result);
        guard.track_variable(result);
        emit_active_parameter_cleanup("exit_param");
    }

    // Emit function-level cleanup landing pad (for owner/struct params) if set up
    if (has_func_level_cleanup && !_cleanup_lpad_stack.empty()) {
        auto func_ctx = _cleanup_lpad_stack.top();
        _cleanup_lpad_stack.pop();

        // Save the normal-path insert point so the epilogue can terminate it
        auto* saved_bb = _builder->GetInsertBlock();
        auto saved_point = _builder->GetInsertPoint();

        auto& llvm_ctx = _context->llvm_context();
        auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
        auto* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);
        auto* lpad_type = llvm::StructType::get(llvm_ctx, {ptr_ty, i32_ty});

        // Emit landing pad entry
        func->insert(func->end(), func_ctx.lpad_bb);
        _builder->SetInsertPoint(func_ctx.lpad_bb);
        auto* lpad = _builder->CreateLandingPad(lpad_type, 0, "func_cleanup_lpad_val");
        lpad->setCleanup(true);
        auto* exc_ptr = _builder->CreateExtractValue(lpad, 0, "func_exc_ptr");
        auto* exc_sel = _builder->CreateExtractValue(lpad, 1, "func_exc_sel");
        _builder->CreateStore(exc_ptr, _exc_ptr_slot);
        _builder->CreateStore(exc_sel, _exc_sel_slot);
        _builder->CreateBr(func_ctx.cleanup_code_bb);

        // Emit cleanup code
        func->insert(func->end(), func_ctx.cleanup_code_bb);
        _builder->SetInsertPoint(func_ctx.cleanup_code_bb);

        auto pending_metadata = save_pending_exception_metadata();
        emit_constructor_unwind_cleanup(function);
        emit_active_parameter_cleanup("func_unwind_param");
        restore_pending_exception_metadata(pending_metadata);

        // Resume unwinding
        auto* resume_ptr = _builder->CreateLoad(ptr_ty, _exc_ptr_slot, "func_resume_ptr");
        auto* resume_sel = _builder->CreateLoad(i32_ty, _exc_sel_slot, "func_resume_sel");
        auto* resume_val = llvm::UndefValue::get(lpad_type);
        auto* resume_val2 = _builder->CreateInsertValue(resume_val, resume_ptr, 0);
        auto* resume_val3 = _builder->CreateInsertValue(resume_val2, resume_sel, 1);
        _builder->CreateResume(resume_val3);

        // Restore insert point to the normal path for epilogue
        if (saved_bb) {
            _builder->SetInsertPoint(saved_bb, saved_point);
        }
    }

    // Step 10: Emit function epilogue (return, cleanup, dead instruction elimination)
    // Epilogue: param cleanup, return, NRVO, optimization, verification
    emit_function_return_epilogue(function, func, use_sret);
}

// ── visit_function extracted helpers ──────────────────────────────────────────

/**
 * Emit constructor pre-block IR: zero-init, parent pointer store, generated copy
 * constructor memberwise copy, standalone virtual base initialization.
 *
 * Steps:
 *   1. Zero-initialize the struct via memset(this, 0, sizeof(struct)).
 *   2. Store __parent__ pointer for inner (non-static nested) structs.
 *   3. For generated copy constructors: emit memberwise copy and return true.
 *   4. For virtual base initialization: store virtual base sub-object pointers.
 *
 * @return true if the function was fully handled (e.g. generated copy ctor).
 */
bool implementation_generator::emit_constructor_pre_block(function& function, llvm::Function* func) {
    auto ctor = function.shared_as<constructor>();
    if (!ctor) return false;

    debug("[implementation_generator::emit_constructor_pre_block] constructor for '{}'", {function.get_fq_name()});

    // For constructor, start by initializing all members via memset-like zero init.
    //
    auto this_param_it = _context->_function_this_variables.find(function.shared_as<model::function>());
    auto this_param = this_param_it->second;
    auto st = ctor->get_owner();
    auto type = st->get_struct_type()->get_llvm_type();
    auto this_ptr = _builder->CreateLoad(st->get_struct_type()->get_reference()->get_llvm_type(), this_param);
    const auto variant = current_variant();
    // The base-object constructor works on a subobject whose virtual-base links are already wired.
    if (variant != ctor_variant_mode::base_object) {
        auto zero_init = llvm::ConstantAggregateZero::get(type);
        _builder->CreateStore(zero_init, this_ptr);
    }
    // NOTE: vptr initialization happens twice:
    //   1. Here, before the user body, so virtual calls inside the constructor
    //      body dispatch through this class's vtable.
    //   2. In emit_constructor_post_block(), after base constructors run, to
    //      restore the most-derived vptr on base sub-objects that bases may
    //      have overwritten with their own vtables.
    // This matches C++ constructor dispatch semantics for the complete object.

    // For non-static inner struct constructors, store the enclosing-instance reference.
    if (st->is_inner()) {
        auto parent_param_model = ctor->get_parameter("__parent__");
        if (parent_param_model) {
            auto parent_param_alloca_it = _context->_parameter_variables.find(
                std::const_pointer_cast<parameter>(parent_param_model));
            if (parent_param_alloca_it != _context->_parameter_variables.end()) {
                auto parent_param_alloca = parent_param_alloca_it->second;
                // Load the outer struct pointer (ref = opaque ptr at LLVM level)
                auto outer_ref_llvm_type = _context->get_llvm_type(
                    st->get_enclosing_structure()->get_struct_type()->get_reference());
                auto parent_ptr_val = _builder->CreateLoad(outer_ref_llvm_type, parent_param_alloca, "parent_ref_val");
                auto parent_field = st->get_struct_type()->get_member("__parent__");
                if (!parent_field) {
                    throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01E),
                        function.get_first_lexeme(),
                        "Internal error: inner aggregate '{}' has no enclosing-instance field",
                        {st->get_fq_name()});
                }
                auto parent_field_ptr = _builder->CreateStructGEP(
                    _context->get_llvm_type(st->get_struct_type()),
                    this_ptr,
                    (unsigned)parent_field->index,
                    "this_parent_field_ptr"
                );
                _builder->CreateStore(parent_ptr_val, parent_field_ptr);
            }
        }
    }

    if (variant == ctor_variant_mode::complete
        && !(ctor->is_copy_constructor() && ctor->is_compiler_generated())) {
        return false;
    }

    // ── Generated copy constructor: emit memberwise copy at IR level ──────
    if (ctor->is_copy_constructor() && ctor->is_compiler_generated()) {
        // Load the copy source parameter (first explicit param, type Struct&)
        auto other_param = ctor->copy_source_parameter();
        if (other_param) {
            auto other_alloca_it = _context->_parameter_variables.find(
                std::const_pointer_cast<parameter>(other_param));
            if (other_alloca_it != _context->_parameter_variables.end()) {
                auto other_ref_type = _context->get_llvm_type(st->get_struct_type()->get_reference());
                auto other_ptr = _builder->CreateLoad(other_ref_type, other_alloca_it->second, "other_ref");
                auto st_llvm_type = _context->get_llvm_type(st->get_struct_type());

                const auto declared_source = model::type::canonical(other_param->get_type());
                const bool wrapper_source_const = declared_source && model::type::is_reference(declared_source)
                    && model::type::is_const(declared_source->get_subtype());
                if (!emit_scalar_union_wrapper_copy(this_ptr, other_ptr, st, false, wrapper_source_const)) {
                    auto& dl = _context->_module->getDataLayout();
                    uint64_t size = dl.getTypeAllocSize(st_llvm_type);
                    // A base-object copy lands inside a larger object whose virtual-base links
                    // were wired by the complete-object constructor: keep them across the copy.
                    std::vector<llvm::Value*> link_slots;
                    std::vector<llvm::Value*> saved_links;
                    if (variant == ctor_variant_mode::base_object) {
                        collect_live_vbptr_slots(*st, this_ptr, link_slots);
                        for (auto* slot : link_slots) {
                            saved_links.push_back(_builder->CreateLoad(
                                llvm::PointerType::get(**_context, 0), slot, "saved_vbptr"));
                        }
                    }
                    _builder->CreateMemCpy(
                        this_ptr, llvm::MaybeAlign(),
                        other_ptr, llvm::MaybeAlign(),
                        _builder->getInt64(size)
                    );
                    if (variant == ctor_variant_mode::base_object) {
                        for (size_t i = 0; i < link_slots.size(); ++i) {
                            _builder->CreateStore(saved_links[i], link_slots[i]);
                        }
                    } else if (variant == ctor_variant_mode::complete) {
                        // The bytewise copy aliases the source's virtual bases: relink to this object's own.
                        emit_live_vbptr_wiring(*st, this_ptr);
                    }
                    if (ctor->is_memberwise_copy()) {
                        const auto other_type = model::type::canonical(other_param->get_type());
                        const bool source_const = other_type && model::type::is_reference(other_type)
                            && model::type::is_const(other_type->get_subtype());
                        emit_memberwise_copy_fields(st, *ctor, this_ptr, other_ptr, source_const);
                        if (auto kl = std::dynamic_pointer_cast<klass>(st); kl && kl->has_vtable()) {
                            emit_vptr_store(*_builder, *kl, this_ptr, _context,
                                variant == ctor_variant_mode::base_object
                                    ? vptr_store_scope::base_object : vptr_store_scope::complete_object);
                            if (auto* context = current_construction_context()) {
                                emit_construction_vptr_store(*kl, this_ptr, context);
                                if (variant == ctor_variant_mode::complete) {
                                    // A generated C1 copy returns directly from this
                                    // pre-block. Do not leave its temporary construction
                                    // tables in the completed object: RTTI cast maps and
                                    // owner-root recovery use the canonical vtable identities.
                                    emit_vptr_store(*_builder, *kl, this_ptr, _context,
                                        vptr_store_scope::complete_object);
                                }
                            }
                        }
                    }
                }
            }
        }
        // No user block to visit for a generated copy constructor — return immediately.
        // Add terminator and finalize.
        _builder->CreateRetVoid();
        optimize_function_dead_inst_elimination(*func);
        llvm::verifyFunction(*func);
        return true; // fully handled
    }

    // Install this class's primary vptr before any user code in the constructor body.
    // This is required for virtual dispatch from constructor-local calls on `this`.
    if (auto kl = std::dynamic_pointer_cast<klass>(st)) {
        if (kl->has_vtable()) {
            emit_vptr_store(*_builder, *kl, this_ptr, _context,
                variant == ctor_variant_mode::base_object
                    ? vptr_store_scope::base_object : vptr_store_scope::complete_object);
            if (auto* context = current_construction_context()) {
                emit_construction_vptr_store(*kl, this_ptr, context);
            }
        }
    }

    return false; // not fully handled, continue with block visit
}

/**
 * The initial bytewise copy leaves aliased subobjects. Replace constructed subobjects
 * in the existing copy order and unwind only completed lifetimes.
 */
void implementation_generator::emit_memberwise_copy_fields(const std::shared_ptr<aggregate>& st,
                                                           const constructor& copy,
                                                           llvm::Value* dest, llvm::Value* source,
                                                           bool source_const) {
    auto st_type = st->get_struct_type();
    auto st_llvm = _context->get_llvm_type(st_type);

    struct copy_step {
        unsigned field;
        std::shared_ptr<type> value_type;
        bool source_const;
        bool construct;
        std::shared_ptr<constructor> callee;
        bool base_object = false;
        std::shared_ptr<aggregate> virtual_base;
        std::string field_name;
    };
    // The resolver chose each leaf copy constructor and its source constness once,
    // before any body was visited; emission and exception analysis both read that plan.
    const auto plan_it = _context->_generated_copy_plans.find(&copy);
    const auto variant = current_variant();
    std::vector<copy_step> steps;
    for (const auto& planned : memberwise_copy_steps(*st)) {
        auto field = st_type->get_member(planned.field);
        if (!field) continue;
        const bool is_virtual_base = planned.field.rfind("__vbase_", 0) == 0;
        // The base-object copy runs inside a larger object that owns and copies the shared virtual bases.
        if (is_virtual_base && variant == ctor_variant_mode::base_object) continue;
        copy_step step{static_cast<unsigned>(field->index), planned.value_type,
                       planned.construct && (source_const || planned.const_member), planned.construct, nullptr,
                       planned.field.rfind("__base_", 0) == 0 || is_virtual_base};
        step.field_name = planned.field;
        if (is_virtual_base) {
            if (auto vbase_type = std::dynamic_pointer_cast<struct_type>(planned.value_type)) {
                step.virtual_base = vbase_type->get_struct();
            }
        }
        if (planned.construct) {
            const context::generated_copy_leaf_plan* leaf_plan = nullptr;
            if (plan_it != _context->_generated_copy_plans.end()) {
                if (auto found = plan_it->second.find(planned.key); found != plan_it->second.end())
                    leaf_plan = &found->second;
            }
            if (!leaf_plan || !leaf_plan->callee) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031),
                    copy.get_first_lexeme(),
                    "No planned leaf copy constructor for sub-object '{}' of generated copy of '{}'",
                    {planned.field, st->get_struct_type()->to_string()});
            }
            step.source_const = leaf_plan->source_const;
            step.callee = leaf_plan->callee;
        }
        steps.push_back(std::move(step));
    }
    size_t last_copy = steps.size();
    for (size_t i = 0; i < steps.size(); ++i) {
        if (steps[i].construct) last_copy = i;
    }
    if (last_copy == steps.size()) return;

    // Every address must dominate the first copy's shared unwind edges.
    std::vector<llvm::Value*> targets, sources;
    for (const auto& step : steps) {
        targets.push_back(_builder->CreateStructGEP(st_llvm, dest, step.field, "mwc_dst"));
        if (step.virtual_base) {
            // The source's live shared copy may live in a more derived object, never in its own dead field.
            sources.push_back(emit_class_upcast(_builder.get(), _context.get(), st.get(), st_type.get(),
                                                step.virtual_base.get(), source));
        } else {
            sources.push_back(_builder->CreateStructGEP(st_llvm, source, step.field, "mwc_src"));
        }
    }

    // Only steps before the last potentially throwing copy need cleanup tracking.
    call_argument_cleanup_scope completed(*this, last_copy > 0);
    for (size_t i = 0; i <= last_copy; ++i) {
        const auto leaf_struct = std::dynamic_pointer_cast<struct_type>(steps[i].value_type);
        // A subobject in base role is destroyed by its base-object destructor, never the complete one.
        const bool base_role = steps[i].base_object && leaf_struct && leaf_struct->get_struct()
                               && needs_base_object_variants(*leaf_struct->get_struct());
        if (steps[i].construct) {
            // A base-object copy keeps the prewired virtual-base links of its subobject.
            if (!base_role && !std::dynamic_pointer_cast<sized_array_type>(steps[i].value_type)) {
                _builder->CreateStore(
                    llvm::Constant::getNullValue(_context->get_llvm_type(steps[i].value_type)), targets[i]);
            }
            emit_value_copy_or_move(targets[i], sources[i], steps[i].value_type, false, {},
                                    "memberwise copy", false, false, steps[i].callee, steps[i].source_const,
                                    false, steps[i].base_object, steps[i].field_name);
        }
        if (i < last_copy) {
            llvm::Function* base_destructor = nullptr;
            if (base_role) {
                if (auto dtor = leaf_struct->get_struct()->get_destructor()) {
                    base_destructor = ensure_base_object_function(*_context, dtor->shared_as<model::function>());
                    if (!base_destructor) {
                        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031),
                            copy.get_first_lexeme(),
                            "The base-object destructor of '{}' is not available; "
                            "rebuild the library that provides it", {leaf_struct->get_struct()->get_fq_name()});
                    }
                }
            }
            completed.track_storage(steps[i].value_type, targets[i], base_destructor);
        }
    }
    completed.transfer();
}

/**
 * Emit compiler-generated copy assignment operator (operator=) memberwise copy.
 *
 * Steps:
 *   1. Verify this is a generated copy-assignment operator.
 *   2. Load 'this' and 'other' parameters.
 *   3. For each member variable: GEP to field, load from other, store to this.
 *   4. Return this pointer.
 *
 * @return true if the function was fully handled.
 */
bool implementation_generator::emit_copy_assignment_operator(function& function, llvm::Function* func) {
    // Step 1: Verify this is a generated copy-assignment operator
    // ── Compiler-generated copy assignment operator: emit memberwise copy ──
    if (!(function.is_compiler_generated() && function.is_operator()
        && function.get_short_name() == "__operator_aS_"
        && function.is_member() && !function.is_static())) {
        return false;
    }

    auto st = function.parent<aggregate>();
    if (!st) return false;

    auto this_param_it = _context->_function_this_variables.find(function.shared_as<model::function>());
    if (this_param_it == _context->_function_this_variables.end()) return false;

    // Step 2: Load 'this' and 'other' parameters
    auto this_ptr = _builder->CreateLoad(
        st->get_struct_type()->get_reference()->get_llvm_type(),
        this_param_it->second, "this_ptr");
    auto other_param = function.get_parameter("other");
    if (other_param) {
        // Step 3: For each member variable: GEP to field, load from other, store to this
        auto other_alloca_it = _context->_parameter_variables.find(
            std::const_pointer_cast<parameter>(other_param));
        if (other_alloca_it != _context->_parameter_variables.end()) {
            auto other_ref_type = _context->get_llvm_type(st->get_struct_type()->get_reference());
            auto other_ptr = _builder->CreateLoad(other_ref_type, other_alloca_it->second, "other_ref");
            auto st_llvm_type = _context->get_llvm_type(st->get_struct_type());
            auto copy_ctor = generated_assignment_copy_source(*st, function);
            if (copy_ctor
                && (!copy_ctor->is_compiler_generated() || copy_ctor->is_memberwise_copy())) {
                // User-written copies and resource-owning generated copies: destroy the old
                // value, then copy-construct in place.
                auto copy_it = _context->_functions.find(copy_ctor->shared_as<model::function>());
                if (copy_it == _context->_functions.end()) {
                    throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031),
                        function.get_first_lexeme(),
                        "LLVM declaration not found for the copy constructor of type '{}'",
                        {st->get_struct_type()->to_string()});
                }
                auto* assign_fn = _builder->GetInsertBlock()->getParent();
                auto* copy_bb = llvm::BasicBlock::Create(**_context, "assign_copy", assign_fn);
                auto* done_bb = llvm::BasicBlock::Create(**_context, "assign_done", assign_fn);
                _builder->CreateCondBr(_builder->CreateICmpNE(this_ptr, other_ptr), copy_bb, done_bb);
                _builder->SetInsertPoint(copy_bb);
                if (auto dtor = st->get_destructor()) {
                    auto dtor_it = _context->_functions.find(dtor->shared_as<model::function>());
                    if (dtor_it != _context->_functions.end()) {
                        create_call_or_invoke(dtor_it->second->getFunctionType(), dtor_it->second, {this_ptr});
                    }
                }
                _builder->CreateStore(llvm::Constant::getNullValue(st_llvm_type), this_ptr);
                create_constructor_call(*copy_ctor, copy_it->second, {this_ptr, other_ptr});
                _builder->CreateBr(done_bb);
                _builder->SetInsertPoint(done_bb);
            } else if (!emit_scalar_union_wrapper_copy(this_ptr, other_ptr, st, true, true)) {
                auto& dl = _context->_module->getDataLayout();
                uint64_t size = dl.getTypeAllocSize(st_llvm_type);
                _builder->CreateMemCpy(
                    this_ptr, llvm::MaybeAlign(),
                    other_ptr, llvm::MaybeAlign(),
                    _builder->getInt64(size)
                );
            }
        }
    }
    // Return this (ref to struct)
    _builder->CreateRet(this_ptr);
    optimize_function_dead_inst_elimination(*func);
    llvm::verifyFunction(*func);
    return true; // fully handled
}

/**
 * Store the vptrs of the class under construction: after its base constructors (which
 * install their own) and again after its body.
 */
void implementation_generator::emit_constructor_post_block(function& function) {
    auto ctor = function.shared_as<constructor>();
    if (!ctor) return;

    auto st = ctor->get_owner();
    if (auto kl = std::dynamic_pointer_cast<klass>(st)) {
        if (kl->has_vtable()) {
            auto this_param_it = _context->_function_this_variables.find(function.shared_as<model::function>());
            if (this_param_it != _context->_function_this_variables.end()) {
                auto this_ptr = _builder->CreateLoad(
                    kl->get_struct_type()->get_reference()->get_llvm_type(),
                    this_param_it->second, "this_for_vptr");
                emit_vptr_store(*_builder, *kl, this_ptr, _context,
                    current_variant() == ctor_variant_mode::base_object
                        ? vptr_store_scope::base_object : vptr_store_scope::complete_object);
                if (current_variant() == ctor_variant_mode::base_object) {
                    emit_vptr_store_to_matching_virtual_bases(*kl, this_ptr);
                }
                if (current_variant() == ctor_variant_mode::base_object
                    || current_variant() == ctor_variant_mode::complete) {
                    if (auto* context = current_construction_context()) {
                        emit_construction_vptr_store(*kl, this_ptr, context);
                    }
                }
            }
        }
    }
}

/**
 * The re-install following the base constructors. A base-object constructor skips it when the
 * shared virtual bases are not where a complete object of its class would put them: the offsets
 * in the class's vtables and cast map would then give wrong addresses.
 */
void implementation_generator::emit_constructor_vptr_reinstall(function& function) {
    auto ctor = function.shared_as<constructor>();
    if (!ctor) return;
    auto kl = std::dynamic_pointer_cast<klass>(ctor->get_owner());
    const bool construction_variant = current_variant() == ctor_variant_mode::base_object
                                   || current_variant() == ctor_variant_mode::complete;
    if (!kl || !kl->has_vtable() || !construction_variant) {
        emit_constructor_post_block(function);
        return;
    }
    auto* context = current_construction_context();
    auto* func = _builder->GetInsertBlock() ? _builder->GetInsertBlock()->getParent() : nullptr;
    if (!func) return;

    if (context && current_variant() != ctor_variant_mode::base_object) {
        // A C1 root context is a global and is always present.
        emit_constructor_post_block(function);
        return;
    }

    if (context) {
        // C2 receives the context as a trailing runtime argument. Do not even
        // compute the legacy layout-match upcasts when that argument is valid.
        auto* null_context_bb = llvm::BasicBlock::Create(**_context,
            "vptr_reinstall_null_context", func);
        auto* reinstall_bb = llvm::BasicBlock::Create(**_context, "vptr_reinstall", func);
        auto* done_bb = llvm::BasicBlock::Create(**_context, "vptr_reinstall_done", func);
        auto* ptr_ty = llvm::PointerType::get(**_context, 0);
        auto* null_ptr = llvm::ConstantPointerNull::get(
            llvm::cast<llvm::PointerType>(ptr_ty));
        _builder->CreateCondBr(_builder->CreateICmpEQ(context, null_ptr,
                                                       "vptr_reinstall_context_is_null"),
                               null_context_bb, reinstall_bb);

        _builder->SetInsertPoint(null_context_bb);
        llvm::Value* matches = nullptr;
        auto this_it = _context->_function_this_variables.find(function.shared_as<model::function>());
        if (this_it != _context->_function_this_variables.end()) {
            auto* this_ptr = _builder->CreateLoad(
                kl->get_struct_type()->get_reference()->get_llvm_type(), this_it->second,
                "this_for_reinstall");
            matches = emit_virtual_base_layout_match(*kl, this_ptr);
        }
        if (!matches) {
            _builder->CreateBr(done_bb);
        } else {
            _builder->CreateCondBr(matches, reinstall_bb, done_bb);
        }

        _builder->SetInsertPoint(reinstall_bb);
        // emit_constructor_post_block emits regular fallback stores first, then
        // conditionally overrides them with valid construction tables.
        emit_constructor_post_block(function);
        _builder->CreateBr(done_bb);
        _builder->SetInsertPoint(done_bb);
        return;
    }

    auto this_it = _context->_function_this_variables.find(function.shared_as<model::function>());
    if (this_it == _context->_function_this_variables.end()) return;
    auto* this_ptr = _builder->CreateLoad(
        kl->get_struct_type()->get_reference()->get_llvm_type(), this_it->second, "this_for_reinstall");
    auto* matches = emit_virtual_base_layout_match(*kl, this_ptr);
    if (!matches) return;

    auto* reinstall_bb = llvm::BasicBlock::Create(**_context, "vptr_reinstall", func);
    auto* done_bb = llvm::BasicBlock::Create(**_context, "vptr_reinstall_done", func);
    _builder->CreateCondBr(matches, reinstall_bb, done_bb);
    _builder->SetInsertPoint(reinstall_bb);
    emit_constructor_post_block(function);
    _builder->CreateBr(done_bb);
    _builder->SetInsertPoint(done_bb);
}

/**
 * Runtime test that every shared virtual base sits where a complete object of @p kl would put
 * it. Returns null when there is no virtual base or the class does not own a copy of each.
 */
llvm::Value* implementation_generator::emit_virtual_base_layout_match(klass& kl, llvm::Value* this_ptr) {
    auto vbases = kl.get_all_virtual_base_structs();
    if (vbases.empty()) return nullptr;
    auto st_type = kl.get_struct_type();
    auto* st_llvm = _context->get_llvm_type(st_type);

    std::vector<std::pair<std::shared_ptr<aggregate>, unsigned>> owned;
    for (const auto& vbase : vbases) {
        auto field = find_construction_field_for_codegen(kl.shared_as<aggregate>(), vbase,
                                                          "__vbase_", "", false);
        if (!field) field = st_type->get_member("__vbase_" + vbase->get_short_name() + "__");
        if (!field) return nullptr;
        owned.emplace_back(vbase, static_cast<unsigned>(field->index));
    }

    llvm::Value* matches = _builder->getTrue();
    for (const auto& [vbase, index] : owned) {
        auto* live = emit_class_upcast(_builder.get(), _context.get(), &kl, st_type.get(),
                                       vbase.get(), this_ptr);
        auto* expected = _builder->CreateStructGEP(st_llvm, this_ptr, index, "vbase_expected");
        matches = _builder->CreateAnd(matches, _builder->CreateICmpEQ(live, expected), "vbase_layout_matches");
    }
    return matches;
}

/**
 * A base-object constructor may only retarget the shared virtual bases when they sit where
 * a complete object of its class would put them: the this-adjustment thunks of its
 * secondary vtables are valid for that layout only.
 */
void implementation_generator::emit_vptr_store_to_matching_virtual_bases(klass& kl, llvm::Value* this_ptr) {
    auto* matches = emit_virtual_base_layout_match(kl, this_ptr);
    if (!matches) return;

    auto* func = _builder->GetInsertBlock()->getParent();
    auto* store_bb = llvm::BasicBlock::Create(**_context, "vbase_vptr_store", func);
    auto* done_bb = llvm::BasicBlock::Create(**_context, "vbase_vptr_done", func);
    _builder->CreateCondBr(matches, store_bb, done_bb);
    _builder->SetInsertPoint(store_bb);
    emit_vptr_store(*_builder, kl, this_ptr, _context, vptr_store_scope::virtual_bases);
    _builder->CreateBr(done_bb);
    _builder->SetInsertPoint(done_bb);
}

/** The base-subobject constructor calls lead the constructor block. */
const statement* implementation_generator::last_base_initializer(const block& blk) {
    const statement* last = nullptr;
    for (const auto& stmt : blk.get_statements()) {
        auto expr_stmt = std::dynamic_pointer_cast<expression_statement>(stmt);
        if (!expr_stmt) continue;
        auto invocation = std::dynamic_pointer_cast<constructor_invocation_expression>(expr_stmt->get_expression());
        if (!invocation || !invocation->constructed_symbol()) continue;
        auto var = invocation->constructed_symbol()->get_variable_def();
        if (var && (var->get_short_name().rfind("__base_", 0) == 0
                    || var->get_short_name().rfind("__vbase_", 0) == 0)) {
            last = stmt.get();
        }
    }
    return last;
}

void implementation_generator::forget_function_bindings(function& function) {
    _context->_function_this_variables.erase(function.shared_as<model::function>());
    if (auto this_param = function.get_this_parameter()) _context->_parameter_variables.erase(this_param);
    for (const auto& param : function.parameters()) _context->_parameter_variables.erase(param);
}

void implementation_generator::collect_live_vbptr_slots(aggregate& agg, llvm::Value* ptr,
                                                        std::vector<llvm::Value*>& slots) {
    auto agg_llvm = _context->get_llvm_type(agg.get_struct_type());
    if (!agg_llvm) return;
    for (const auto& entry : agg.variables()) {
        if (entry.first.rfind("__vbptr_", 0) != 0) continue;
        if (auto field = agg.get_struct_type()->get_member(entry.first)) {
            slots.push_back(_builder->CreateStructGEP(agg_llvm, ptr, (unsigned)field->index, "vbptr_slot"));
        }
    }
    for (const auto& bs : agg.get_bases()) {
        if (!bs.base || bs.is_virtual) continue;
        auto field = find_construction_field_for_codegen(agg.shared_as<aggregate>(), bs.base,
                                                          "__base_", bs.raw_name, false);
        if (!field) field = agg.get_struct_type()->get_member("__base_" + bs.sanitised_name() + "__");
        if (field) {
            collect_live_vbptr_slots(*bs.base, _builder->CreateStructGEP(
                agg_llvm, ptr, (unsigned)field->index, "vbptr_base"), slots);
        }
    }
}

/**
 * Link every virtual-base reference of the object to the live shared copy it owns.
 * For each virtual base of the closure, the address of the owned __vbase_X__ subobject is
 * written into all __vbptr_X__ fields of the embedded bases, of the class itself and of the
 * live virtual bases.
 */
void implementation_generator::emit_live_vbptr_wiring(aggregate& st_ref, llvm::Value* this_ptr) {
    aggregate* st = &st_ref;
    auto vbases = st->get_all_virtual_base_structs();
    if (vbases.empty()) return;

    auto st_llvm_type = _context->get_llvm_type(st->get_struct_type());

    for (auto& vbase : vbases) {
        std::string vbase_field_name = "__vbase_" + vbase->get_short_name() + "__";
        auto vbase_field = find_construction_field_for_codegen(st_ref.shared_as<aggregate>(),
            vbase, "__vbase_", "", false);
        if (!vbase_field) vbase_field = st->get_struct_type()->get_member(vbase_field_name);
        if (!vbase_field) continue;

        // Get address of the virtual base sub-object
        llvm::Value* vbase_ptr = _builder->CreateStructGEP(
            st_llvm_type, this_ptr, (unsigned)vbase_field->index,
            "vbase_" + vbase->get_short_name() + "_addr");

        std::string vbptr_field_name = "__vbptr_" + vbase->get_short_name() + "__";

        // Walk all base sub-objects (both embedded struct-bases and vbase class-bases)
        // and set their __vbptr_X__ to point to vbase_ptr.
        std::function<void(aggregate&, llvm::Value*)> set_vbptrs;
        set_vbptrs = [&](aggregate& base_st, llvm::Value* base_sub_ptr) {
            auto base_llvm_type = _context->get_llvm_type(base_st.get_struct_type());
            if (!base_llvm_type) return;

            // Check if this base_st has a direct __vbptr_X__ field
            auto vbptr_field = find_construction_field_for_codegen(
                base_st.shared_as<aggregate>(), vbase, "__vbptr_", "", true);
            if (!vbptr_field) vbptr_field = base_st.get_struct_type()->get_member(vbptr_field_name);
            if (vbptr_field) {
                // Store the vbase address into this vbptr field
                llvm::Value* vbptr_addr = _builder->CreateStructGEP(
                    base_llvm_type, base_sub_ptr,
                    (unsigned)vbptr_field->index,
                    "vbptr_" + vbase->get_short_name() + "_addr");
                _builder->CreateStore(vbase_ptr, vbptr_addr);
            }

            // Recurse into embedded (non-virtual) sub-bases
            for (auto& bs : base_st.get_bases()) {
                if (!bs.base) continue;
                if (!bs.is_virtual) {
                    // Non-virtual base: embedded as __base_X__
                    std::string sub_name = "__base_" + bs.sanitised_name() + "__";
                    auto sub_field = find_construction_field_for_codegen(
                        base_st.shared_as<aggregate>(), bs.base, "__base_", bs.raw_name, false);
                    if (!sub_field) sub_field = base_st.get_struct_type()->get_member(sub_name);
                    if (!sub_field) continue;
                    llvm::Value* sub_ptr = _builder->CreateStructGEP(
                        base_llvm_type, base_sub_ptr,
                        (unsigned)sub_field->index,
                        "sub_" + bs.sanitised_name() + "_ptr");
                    set_vbptrs(*bs.base, sub_ptr);
                }
            }
        };

        // Walk direct bases of 'st' to find and update __vbptr_X__
        for (auto& bs : st->get_bases()) {
            if (!bs.base) continue;
            if (!bs.is_virtual) {
                // Non-virtual base: embedded as __base_X__
                std::string sub_name = "__base_" + bs.sanitised_name() + "__";
                auto sub_field = find_construction_field_for_codegen(
                    st_ref.shared_as<aggregate>(), bs.base, "__base_", bs.raw_name, false);
                if (!sub_field) sub_field = st->get_struct_type()->get_member(sub_name);
                if (!sub_field) continue;
                llvm::Value* sub_ptr = _builder->CreateStructGEP(
                    st_llvm_type, this_ptr, (unsigned)sub_field->index,
                    "sub_" + bs.sanitised_name() + "_ptr");
                set_vbptrs(*bs.base, sub_ptr);
            } else {
                // Virtual base: stored as __vbase_X__ in st
                std::string vbase_sub_name = "__vbase_" + bs.sanitised_name() + "__";
                auto vbase_sub_field = find_construction_field_for_codegen(
                    st_ref.shared_as<aggregate>(), bs.base, "__vbase_", bs.raw_name, false);
                if (!vbase_sub_field) vbase_sub_field = st->get_struct_type()->get_member(vbase_sub_name);
                if (vbase_sub_field) {
                    llvm::Value* vbase_sub_ptr = _builder->CreateStructGEP(
                        st_llvm_type, this_ptr, (unsigned)vbase_sub_field->index,
                        "vbase_" + bs.sanitised_name() + "_sub_ptr");
                    set_vbptrs(*bs.base, vbase_sub_ptr);
                }
            }
        }
        // Also check if 'st' itself directly holds vbptr (direct virtual base)
        auto direct_vbptr = find_construction_field_for_codegen(
            st_ref.shared_as<aggregate>(), vbase, "__vbptr_", "", true);
        if (!direct_vbptr) direct_vbptr = st->get_struct_type()->get_member(vbptr_field_name);
        if (direct_vbptr) {
            llvm::Value* vbptr_addr = _builder->CreateStructGEP(
                st_llvm_type, this_ptr, (unsigned)direct_vbptr->index,
                "direct_vbptr_" + vbase->get_short_name() + "_addr");
            _builder->CreateStore(vbase_ptr, vbptr_addr);
        }

        // Finally, descend into 'st's OWN shared virtual-base sub-objects (the LIVE
        // copies embedded in this most-derived collector) and repoint their
        // __vbptr_X__ too: a vbptr for this vbase may live inside ANOTHER virtual
        // base sub-object (e.g. Collection's __vbptr_Sequence__ inside Vector's
        // __vbase_Collection__). The direct-base walk above only reaches the dead
        // embedded copies inside non-virtual intermediates, never these live ones.
        for (auto& other_vbase : vbases) {
            std::string ov_field_name = "__vbase_" + other_vbase->get_short_name() + "__";
            auto ov_field = find_construction_field_for_codegen(
                st_ref.shared_as<aggregate>(), other_vbase, "__vbase_", "", false);
            if (!ov_field) ov_field = st->get_struct_type()->get_member(ov_field_name);
            if (!ov_field) continue;
            llvm::Value* ov_ptr = _builder->CreateStructGEP(
                st_llvm_type, this_ptr, (unsigned)ov_field->index,
                "vbase_" + other_vbase->get_short_name() + "_live_ptr");
            set_vbptrs(*other_vbase, ov_ptr);
        }
    }
}

/**
 * Body of the complete-object constructor (C1) of a class owning shared virtual bases:
 * wire the virtual-base links, construct the virtual bases dependency-first, run the
 * base-object constructor (C2) with the incoming arguments, then finalize the vptrs.
 */
void implementation_generator::emit_complete_object_constructor_body(function& function, llvm::Function* func) {
    auto ctor = function.shared_as<constructor>();
    auto owner = ctor->get_owner();
    auto this_it = _context->_function_this_variables.find(function.shared_as<model::function>());
    auto this_ptr = _builder->CreateLoad(owner->get_struct_type()->get_reference()->get_llvm_type(),
                                         this_it->second, "this_complete");

    emit_live_vbptr_wiring(*owner, this_ptr);

    // Dependency-first order: the virtual bases of a base are built before that base.
    std::vector<std::string> order;
    std::unordered_set<const aggregate*> seen;
    std::function<void(aggregate&)> collect = [&](aggregate& agg) {
        for (const auto& bs : agg.get_bases()) {
            if (!bs.base) continue;
            collect(*bs.base);
            if (bs.is_virtual && seen.insert(bs.base.get()).second) {
                order.push_back("__vbase_" + bs.base->get_short_name() + "__");
            }
        }
    };
    collect(*owner);

    std::unordered_map<std::string, std::shared_ptr<statement>> vbase_statements;
    for (const auto& stmt : function.get_block()->get_statements()) {
        auto expr_stmt = std::dynamic_pointer_cast<expression_statement>(stmt);
        if (!expr_stmt) continue;
        auto invocation = std::dynamic_pointer_cast<constructor_invocation_expression>(expr_stmt->get_expression());
        if (!invocation || !invocation->constructed_symbol()) continue;
        auto var = invocation->constructed_symbol()->get_variable_def();
        if (var && var->get_short_name().rfind("__vbase_", 0) == 0) {
            vbase_statements.emplace(var->get_short_name(), stmt);
        }
    }
    for (const auto& name : order) {
        if (auto it = vbase_statements.find(name); it != vbase_statements.end()) {
            it->second->accept(*this);
        }
    }

    auto* base_object_ctor = ensure_base_object_function(*_context, function.shared_as<model::function>());
    if (!base_object_ctor) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031),
            function.get_first_lexeme(),
            "Cannot declare the base-object constructor of '{}'", {owner->get_fq_name()});
    }
    // The base-object constructor takes over the parameter lifetimes. Owner arguments are read
    // from the wrapper's slots, so an owner consumed by a virtual-base initializer is not
    // handed over again, and the wrapper's own cleanup is disarmed before the call.
    std::vector<llvm::Value*> arguments;
    std::vector<std::pair<llvm::AllocaInst*, llvm::Type*>> owner_slots;
    auto argument_it = func->arg_begin();
    if (argument_it != func->arg_end()) arguments.push_back(&*argument_it++);
    for (const auto& param : function.parameters()) {
        if (argument_it == func->arg_end()) break;
        llvm::Argument* argument = &*argument_it++;
        llvm::Value* value = argument;
        if (auto slot = _context->_parameter_variables.find(param); slot != _context->_parameter_variables.end()) {
            value = _builder->CreateLoad(argument->getType(), slot->second, param->get_short_name() + ".handoff");
            if (callee_cleans_owner_parameter(param->get_type())) {
                owner_slots.emplace_back(slot->second, argument->getType());
            }
        }
        arguments.push_back(value);
    }
    for (auto& [slot, slot_type] : owner_slots) {
        _builder->CreateStore(llvm::Constant::getNullValue(slot_type), slot);
    }
    for (auto& [param, flag] : _struct_param_dtor_flags) {
        _builder->CreateStore(_builder->getFalse(), flag);
    }
    // C1 delegates to C2 with the root context for this complete-object layout.
    if (auto* context = current_construction_context()) {
        arguments.push_back(context);
    } else {
        arguments.push_back(llvm::ConstantPointerNull::get(
            llvm::PointerType::get(**_context, 0)));
    }
    auto* call = create_call_or_invoke(base_object_ctor->getFunctionType(), base_object_ctor, arguments);
    if (auto* call_base = llvm::dyn_cast<llvm::CallBase>(call)) {
        call_base->setCallingConv(base_object_ctor->getCallingConv());
        call_base->setAttributes(base_object_ctor->getAttributes());
    }

    if (auto kl = std::dynamic_pointer_cast<klass>(owner); kl && kl->has_vtable()) {
        // C2 used containing-layout construction tables while the object was
        // being built. The complete-object boundary is where those temporary
        // tables must give way to the canonical regular vtables used by RTTI
        // cast maps and owner-root recovery. Nested base subobjects are built
        // through C2 and are finalized by their enclosing C1, so this does not
        // reinstall a base's complete-layout tables inside a mismatched parent.
        emit_vptr_store(*_builder, *kl, this_ptr, _context, vptr_store_scope::complete_object);
    }
}

// A failed constructor owns its completed subobjects, not a complete instance.
void implementation_generator::emit_constructor_unwind_cleanup(function& function) {
    auto ctor = function.shared_as<constructor>();
    if (!ctor || _constructor_initialized_members.empty()) return;
    auto owner = ctor->get_owner();
    auto this_it = _context->_function_this_variables.find(function.shared_as<model::function>());
    if (this_it == _context->_function_this_variables.end()) return;
    auto* this_ptr = _builder->CreateLoad(
        owner->get_struct_type()->get_reference()->get_llvm_type(), this_it->second);
    auto* func = _builder->GetInsertBlock()->getParent();
    for (auto it = _constructor_initialized_members.rbegin();
         it != _constructor_initialized_members.rend(); ++it) {
        auto flag = _constructor_member_dtor_flags.find(*it);
        auto field = owner->get_struct_type()->get_member((*it)->get_short_name());
        if (flag == _constructor_member_dtor_flags.end() || !field) continue;
        auto* destroy_bb = llvm::BasicBlock::Create(**_context, "member_unwind_destroy", func);
        auto* done_bb = llvm::BasicBlock::Create(**_context, "member_unwind_done", func);
        auto* live = _builder->CreateLoad(_builder->getInt1Ty(), flag->second);
        _builder->CreateCondBr(live, destroy_bb, done_bb);
        _builder->SetInsertPoint(destroy_bb);
        _builder->CreateStore(_builder->getFalse(), flag->second);
        auto* storage = _builder->CreateStructGEP(
            owner->get_struct_type()->get_llvm_type(), this_ptr, field->index);
        auto member_type = type::canonical(type::remove_const((*it)->get_type()));
        if (auto own = std::dynamic_pointer_cast<owner_type>(member_type)) {
            emit_owner_cleanup_if_nonnull(_builder.get(), get_module(), _context->_functions,
                storage, own->get_owned_type(), "member_unwind_owner", make_virtual_call_emitter());
        } else if (auto ct = std::dynamic_pointer_cast<callable_type>(member_type)) {
            emit_owned_callable_cleanup_if_nonnull(_builder.get(), get_module(), storage,
                _context->get_or_create_callable_llvm_type(), "member_unwind_callable",
                make_virtual_call_emitter());
        } else if (auto array = std::dynamic_pointer_cast<sized_array_type>(member_type)) {
            emit_sized_array_elements_cleanup(_builder.get(), get_module(), _context->_functions,
                storage, array, make_virtual_call_emitter());
        } else if (auto st = std::dynamic_pointer_cast<struct_type>(member_type)) {
            if (auto agg = st->get_struct()) {
                if (auto dtor = agg->get_destructor()) {
                    auto* llvm_dtor = _context->lookup_llvm_function(dtor);
                    const auto& field_name = (*it)->get_short_name();
                    if (llvm_dtor && needs_base_object_variants(*agg)
                        && (field_name.rfind("__base_", 0) == 0 || field_name.rfind("__vbase_", 0) == 0)) {
                        llvm_dtor = ensure_base_object_function(*_context, dtor->shared_as<model::function>());
                        if (!llvm_dtor) {
                            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031),
                                function.get_first_lexeme(),
                                "The base-object destructor of '{}' is not available; "
                                "rebuild the library that provides it", {agg->get_fq_name()});
                        }
                    }
                    if (llvm_dtor) {
                        create_call_or_invoke(llvm_dtor->getFunctionType(), llvm_dtor, {storage});
                    }
                }
            } else if (auto udef = find_union_by_struct_type(_unit.get_root_namespace(), st)) {
                emit_union_cleanup(storage, *udef);
            }
        }
        _builder->CreateBr(done_bb);
        _builder->SetInsertPoint(done_bb);
    }
}

/**
 * Emit destructor cleanup IR: member and base destructor calls.
 *
 * Steps:
 *   1. Clean up owned and value members in reverse declaration order.
 *   2. Call base class destructors (reverse base-declaration order).
 *   3. For the most-derived class: call virtual base sub-object destructors.
 *   4. If a child throws, finish the remaining children before resuming.
 */
void implementation_generator::emit_destructor_cleanup(function& function) {
    // ── For destructors: call member and base destructors ──────────────────
    auto dtor = function.shared_as<destructor>();
    if (!dtor) return;

    // Intrinsic destructors do not auto-destruct members.
    if (get_intrinsic_name(function).has_value()) return;

    auto st = dtor->get_owner();
    if (!st) return;

    auto this_param_it = _context->_function_this_variables.find(function.shared_as<model::function>());
    if (this_param_it == _context->_function_this_variables.end()) return;

    auto this_param = this_param_it->second;
    auto this_ptr = _builder->CreateLoad(
        st->get_struct_type()->get_reference()->get_llvm_type(),
        this_param, "this_ptr");

    struct cleanup_step {
        llvm::Value* storage;
        std::shared_ptr<type> value_type;
        llvm::Function* static_destructor = nullptr;
    };
    std::vector<cleanup_step> steps;
    // The complete-object destructor runs the base-object destructor, then releases the
    // shared virtual bases it owns; the base-object destructor never touches them.
    const auto variant = current_variant();
    const bool complete_object = variant == ctor_variant_mode::complete;
    const bool owns_virtual_bases = complete_object;
    auto subobject_destructor = [&](const std::shared_ptr<aggregate>& agg) -> llvm::Function* {
        auto sub_dtor = agg->get_destructor();
        if (!sub_dtor) return nullptr;
        auto dtor_it = _context->_functions.find(sub_dtor->shared_as<k::model::function>());
        if (dtor_it == _context->_functions.end()) return nullptr;
        if (!needs_base_object_variants(*agg)) return dtor_it->second;
        auto* base_object = ensure_base_object_function(*_context, sub_dtor->shared_as<k::model::function>());
        if (!base_object) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031),
                function.get_first_lexeme(),
                "The base-object destructor of '{}' is not available; "
                "rebuild the library that provides it", {agg->get_fq_name()});
        }
        return base_object;
    };
    std::vector<std::pair<std::shared_ptr<member_variable_definition>, unsigned>> dtor_members;
    for (auto& var_entry : st->variables()) {
        if (complete_object) break;
        if (auto var = std::dynamic_pointer_cast<member_variable_definition>(var_entry.second)) {
            if (var->get_short_name() == "__parent__") continue;
            if (var->get_short_name().rfind("__base_", 0) == 0) continue;
            if (var->get_short_name().rfind("__vbptr_", 0) == 0) continue;
            if (var->get_short_name().rfind("__vbase_", 0) == 0) continue;
            if (var->get_short_name().rfind("__vptr", 0) == 0) continue;
            auto member_type = type::canonical(type::remove_const(var->get_type()));
            if (value_type_needs_cleanup(member_type)) {
                auto field = st->get_struct_type()->get_member(var->get_short_name());
                if (field) dtor_members.push_back({var, (unsigned)field->index});
            }
        }
    }
    std::sort(dtor_members.begin(), dtor_members.end(), [](const auto& a, const auto& b) {
        return a.second < b.second;
    });
    for (auto it = dtor_members.rbegin(); it != dtor_members.rend(); ++it) {
        auto& [var, field_idx] = *it;
        auto member_type = type::canonical(type::remove_const(var->get_type()));
        auto member_ptr = _builder->CreateStructGEP(
            _context->get_llvm_type(st->get_struct_type()),
            this_ptr, field_idx,
            "member_" + var->get_short_name() + "_ptr");
        llvm::Function* member_destructor = nullptr;
        if (auto member_struct = std::dynamic_pointer_cast<struct_type>(member_type)) {
            if (auto member_aggregate = member_struct->get_struct()) {
                member_destructor = _context->lookup_llvm_function(member_aggregate->get_destructor());
            }
        }
        steps.push_back({member_ptr, member_type, member_destructor});
    }

    if (complete_object) {
        auto* base_object = ensure_base_object_function(*_context, function.shared_as<model::function>());
        if (!base_object) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031),
                function.get_first_lexeme(),
                "Cannot declare the base-object destructor of '{}'", {st->get_fq_name()});
        }
        steps.push_back({this_ptr, st->get_struct_type(), base_object});
    }

    // ── Base destructors in reverse base-declaration order ──
    if (st->has_bases() || st->has_virtual_bases()) {
        const auto& bases = st->get_bases();
        // Iterate in reverse base-declaration order
        // Skip virtual bases (handled separately via vbases below)
        for (auto bit = bases.rbegin(); !complete_object && bit != bases.rend(); ++bit) {
            auto& bs = *bit;
            if (!bs.base) continue;
            if (bs.is_virtual) continue; // virtual bases handled below
            auto* base_destructor = subobject_destructor(bs.base);
            if (!base_destructor) continue;

            // GEP to base subobject field
            std::string subobj_name = "__base_" + bs.sanitised_name() + "__";
            auto base_field = find_construction_field_for_codegen(st, bs.base,
                                                                  "__base_", bs.raw_name, false);
            if (!base_field) base_field = st->get_struct_type()->get_member(subobj_name);
            if (!base_field) continue;

            auto base_ptr = _builder->CreateStructGEP(
                _context->get_llvm_type(st->get_struct_type()),
                this_ptr,
                (unsigned)base_field->index,
                "base_" + bs.sanitised_name() + "_ptr"
            );
            steps.push_back({base_ptr, bs.base->get_struct_type(), base_destructor});
        }

        // ── Shared virtual base destructors (complete-object destructor only) ──
        // The reverse of the construction order: dependents are released before their bases.
        std::vector<std::shared_ptr<aggregate>> vbases;
        if (owns_virtual_bases) {
            std::unordered_set<const aggregate*> seen;
            std::function<void(aggregate&)> collect = [&](aggregate& agg) {
                for (const auto& bs : agg.get_bases()) {
                    if (!bs.base) continue;
                    collect(*bs.base);
                    if (bs.is_virtual && seen.insert(bs.base.get()).second) vbases.push_back(bs.base);
                }
            };
            collect(*st);
        }
        for (auto it = vbases.rbegin(); it != vbases.rend(); ++it) {
            auto& vbase = *it;
            std::string vbase_field_name = "__vbase_" + vbase->get_short_name() + "__";
            auto vbase_field = find_construction_field_for_codegen(st, vbase,
                                                                   "__vbase_", "", false);
            if (!vbase_field) vbase_field = st->get_struct_type()->get_member(vbase_field_name);
            if (!vbase_field) continue;

            auto* vbase_destructor = subobject_destructor(vbase);
            if (!vbase_destructor) continue;

            auto vbase_ptr = _builder->CreateStructGEP(
                _context->get_llvm_type(st->get_struct_type()),
                this_ptr,
                (unsigned)vbase_field->index,
                "vbase_" + vbase->get_short_name() + "_ptr"
            );
            steps.push_back({vbase_ptr, vbase->get_struct_type(), vbase_destructor});
        }
    }

    if (steps.empty()) return;
    auto& ctx = _context->llvm_context();
    auto* func = _builder->GetInsertBlock()->getParent();
    auto* ptr_type = llvm::PointerType::get(ctx, 0);
    if (!func->hasPersonalityFn()) {
        auto personality = get_module().getOrInsertFunction("__gxx_personality_v0",
            llvm::FunctionType::get(_builder->getInt32Ty(), true));
        func->setPersonalityFn(llvm::cast<llvm::Constant>(personality.getCallee()));
    }
    llvm::IRBuilder<> entry_builder(&func->getEntryBlock(), func->getEntryBlock().begin());
    auto* progress = entry_builder.CreateAlloca(_builder->getInt32Ty(), nullptr, "member_cleanup_progress");
    auto* unwind = llvm::BasicBlock::Create(ctx, "member_cleanup_unwind", func);
    virtual_call_emitter invoke = [&](llvm::FunctionType* signature, llvm::Value* callee,
                                     const std::vector<llvm::Value*>& args,
                                     const std::string& name) -> llvm::Value* {
        auto* next = llvm::BasicBlock::Create(ctx, "member_cleanup_continue", func);
        auto* call = _builder->CreateInvoke(signature, callee, next, unwind, args, name);
        _builder->SetInsertPoint(next);
        return call;
    };
    auto emit_step = [&](size_t index, const virtual_call_emitter& emit_call) {
        const auto& step = steps[index];
        // Arrays/unions retain their own unfinished prefix. A nested aggregate
        // destructor completes its children itself, so its call is never retried.
        const bool pending = !step.static_destructor && value_cleanup_has_pending_children(step.value_type);
        _builder->CreateStore(_builder->getInt32(pending ? index : index + 1), progress);
        if (step.static_destructor) {
            if (emit_call) {
                emit_call(step.static_destructor->getFunctionType(), step.static_destructor, {step.storage}, "");
            } else {
                _builder->CreateCall(step.static_destructor, {step.storage});
            }
        } else {
            emit_value_cleanup(_builder.get(), get_module(), _context->_functions,
                step.storage, step.value_type, emit_call);
        }
        if (pending) _builder->CreateStore(_builder->getInt32(index + 1), progress);
    };
    for (size_t index = 0; index < steps.size(); ++index) emit_step(index, invoke);
    auto* normal = _builder->GetInsertBlock();

    _builder->SetInsertPoint(unwind);
    auto* exception = _builder->CreateLandingPad(
        llvm::StructType::get(ctx, {ptr_type, _builder->getInt32Ty()}), 0);
    exception->setCleanup(true);
    auto* resume = llvm::BasicBlock::Create(ctx, "member_cleanup_resume", func);
    auto* dispatch = _builder->CreateSwitch(
        _builder->CreateLoad(_builder->getInt32Ty(), progress), resume, steps.size());
    std::vector<llvm::BasicBlock*> remaining;
    for (size_t index = 0; index < steps.size(); ++index) {
        auto* next = llvm::BasicBlock::Create(ctx, "member_cleanup_remaining", func);
        remaining.push_back(next);
        dispatch->addCase(_builder->getInt32(index), next);
    }
    for (size_t index = 0; index < steps.size(); ++index) {
        _builder->SetInsertPoint(remaining[index]);
        emit_step(index, {});
        _builder->CreateBr(index + 1 < steps.size() ? remaining[index + 1] : resume);
    }
    _builder->SetInsertPoint(resume);
    _builder->CreateResume(exception);
    _builder->SetInsertPoint(normal);
}

/**
 * Emit function return epilogue: cleanup and return instruction.
 *
 * Steps:
 *   1. Emit owner parameter cleanup (null the caller's owner after move).
 *   2. Emit struct parameter destructor calls.
 *   3. Emit return instruction (ret void, ret value, or ret through sret pointer).
 *   4. NRVO: replace NRVO candidate alloca with sret pointer.
 *   5. Dead instruction elimination pass.
 *   6. LLVM function verification.
 */
void implementation_generator::emit_function_return_epilogue(function& function, llvm::Function* func, bool use_sret) {
    const bool needs_fallthrough_epilogue =
        (_builder->GetInsertBlock() != nullptr) && (_builder->GetInsertBlock()->getTerminator() == nullptr);

    if (!_owner_params_stack.empty()) {
        _owner_params_stack.pop();
    }

    // Step 2: Emit struct parameter destructor calls
    // Clean up struct-typed by-value parameters at fall-through exit
    if (!_struct_params_stack.empty()) {
        _struct_params_stack.pop();
    }

    // Step 3: Emit return instruction (ret void, ret value, or ret through sret pointer)
    if (needs_fallthrough_epilogue && function.has_return_type() && !use_sret) {
        // Named return variable (non-sret): load and return it at fall-through
        if (function.has_named_return_var()) {
            auto nrv = function.get_named_return_var();
            auto var_it = _context->_variables.find(nrv);
            if (var_it != _context->_variables.end()) {
                llvm::Type* ret_type = _context->get_llvm_type(function.get_return_type());
                llvm::Value* loaded = _builder->CreateLoad(ret_type, var_it->second, "named_ret_load");
                _builder->CreateRet(loaded);
            } else {
                llvm::Type* ret_type = _context->get_llvm_type(function.get_return_type());
                _builder->CreateRet(llvm::UndefValue::get(ret_type));
            }
        } else {
            llvm::Type* ret_type = _context->get_llvm_type(function.get_return_type());
            _builder->CreateRet(llvm::UndefValue::get(ret_type));
        }
    } else if (needs_fallthrough_epilogue) {
        if (dynamic_cast<destructor*>(&function) && func->getReturnType()->isPointerTy()) {
            llvm::AllocaInst* this_alloca = nullptr;
            auto this_it = _context->_function_this_variables.find(function.shared_as<model::function>());
            if (this_it != _context->_function_this_variables.end()) {
                this_alloca = this_it->second;
            } else if (auto this_param = function.get_this_parameter()) {
                auto param_it = _context->_parameter_variables.find(this_param);
                if (param_it != _context->_parameter_variables.end()) {
                    this_alloca = param_it->second;
                }
            }
            if (this_alloca) {
                llvm::Value* this_ptr = _builder->CreateLoad(
                    llvm::PointerType::get(**_context, 0), this_alloca, "this_ret");
                _builder->CreateRet(this_ptr);
            } else {
                _builder->CreateRet(llvm::UndefValue::get(func->getReturnType()));
            }
        } else {
            _builder->CreateRetVoid();
        }
    }

    // Step 4: NRVO: replace NRVO candidate alloca with sret pointer
    // NRVO: replace the NRVO candidate's alloca with _sret_ptr in all IR uses.
    // During code generation, the alloca was used normally (constructor writes into it,
    // symbol references return it, etc.). Now that all IR is generated, we swap it out
    // so the constructor writes directly into the caller's destination — zero-copy NRVO.
    if (_nrvo_candidate && _sret_ptr) {
        auto it = _context->_variables.find(_nrvo_candidate);
        if (it != _context->_variables.end()) {
            llvm::AllocaInst* nrvo_alloca = it->second;
            nrvo_alloca->replaceAllUsesWith(_sret_ptr);
            nrvo_alloca->eraseFromParent();
            _context->_variables.erase(it);
        }
    }

    // Step 5: Dead instruction elimination pass
    // Pre-optimize function
    optimize_function_dead_inst_elimination(*func);

    // Step 6: LLVM function verification
    // Verify function
    llvm::verifyFunction(*func);
}

void implementation_generator::optimize_function_dead_inst_elimination(llvm::Function& func) {
    for(auto& block : func) {
        llvm::BasicBlock *bb;
        // Find first terminator instruction
        auto term = std::find_if(block.begin(), block.end(), [](auto& inst)->bool{return inst.isTerminator();});
        if(term!=block.end()) {
            if(++term!=block.end()) {
                block.erase(term, block.end());
            }
        }
    }
}

//
// Constructor
//


} // namespace k::model::gen
