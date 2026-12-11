/*
 * Inline exact uninitialized result storage, through the shared K engine only.
 * Copyright 2026 Emilien Kia
 * SPDX-License-Identifier: Apache-2.0
 */
#include "gen_invocation.hpp"
#include "gen_intrinsics.hpp"
#include "gen_helpers.hpp"
#include "generators.hpp"
#include "../model/statements.hpp"
#include "../model/mangler.hpp"
#include "../errors.hpp"
#include <llvm/IR/DataLayout.h>

namespace k::model::gen {
namespace {

std::shared_ptr<type> resolved(std::shared_ptr<type> value) {
    if (auto named = std::dynamic_pointer_cast<unresolved_type>(value);
        named && named->is_resolved()) return named->get_resolved();
    return value;
}

bool named(std::shared_ptr<type> value, const std::string& expected) {
    value = resolved(type::remove_const(value));
    if (auto unresolved = std::dynamic_pointer_cast<unresolved_type>(value)) {
        auto name = unresolved->type_id().to_string();
        return name == expected || "::" + name == expected || "::k::" + name == expected;
    }
    auto structure = std::dynamic_pointer_cast<struct_type>(value);
    if (!structure || !structure->get_struct()) return false;
    auto name = structure->get_struct()->get_fq_name();
    return name == expected || "::" + name == expected;
}

bool argument_reference(std::shared_ptr<type> value) {
    value = resolved(value);
    return type::is_reference(value) && type::is_const(value->get_subtype())
        && named(value->get_subtype(), "::k::Argument");
}

bool argument_array(std::shared_ptr<type> value) {
    value = resolved(value);
    if (!type::is_reference(value)) return false;
    auto array = resolved(type::remove_const(value->get_subtype()));
    return type::is_array(array) && !type::is_sized_array(array)
        && named(array->get_subtype(), "::k::Argument")
        && (type::is_const(value->get_subtype()) || type::is_const(array->get_subtype()));
}

bool bodyless(const function& fn) {
    return !fn.get_existing_block() && !fn.is_extern() && !fn.is_deleted()
        && !fn.is_abstract_func() && !fn.has_varargs() && fn.get_annotations().size() == 1;
}

}

bool is_canonical_invocation_intrinsic(const function& fn, std::string_view intrinsic) {
    const auto owner = fn.get_owner();
    if (intrinsic != "invocation.result_storage.v1" || !owner
        || (owner->get_fq_name() != "k::Function" && owner->get_fq_name() != "::k::Function")
        || !owner->is_class() || !owner->is_final() || !owner->is_const_struct()
        || fn.get_visibility() != PUBLIC || fn.is_static() || !fn.is_const_member() || !bodyless(fn))
        return false;
    const auto name = fn.has_tpl_args() ? fn.get_tpl_base_name() : fn.get_short_name();
    const auto& parameters = fn.parameters();
    const bool on = name == "invokeOnAs";
    if ((!on && name != "invokeAs") || parameters.size() != (on ? 2u : 1u)) return false;
    if (!argument_array(parameters.back()->get_type())) return false;
    if (on && !argument_reference(parameters[0]->get_type())) return false;
    for (const auto& parameter : parameters)
        if (parameter->has_default_expr()) return false;
    return fn.is_template() || fn.has_tpl_args() || fn.is_instantiation();
}

invocation_intrinsic get_invocation_intrinsic(const function& fn) {
    auto intrinsic = get_intrinsic_name(fn);
    if (!intrinsic || !intrinsic->starts_with("invocation.")) return invocation_intrinsic::none;
    if (*intrinsic != "invocation.result_storage.v1") return invocation_intrinsic::invalid;
    const auto name = fn.has_tpl_args() ? fn.get_tpl_base_name() : fn.get_short_name();
    return name == "invokeOnAs" ? invocation_intrinsic::result_on : invocation_intrinsic::result;
}

bool has_invocation_intrinsic_contract(const function& fn) {
    const auto intrinsic = get_intrinsic_name(fn);
    if (!intrinsic || !is_canonical_invocation_intrinsic(fn, *intrinsic)) return false;
    bool annotation = false;
    for (const auto& instance : fn.get_annotations()) {
        if (!instance.resolved_type) continue;
        const auto name = instance.resolved_type->get_fq_name();
        annotation |= name == "k::annotations::Intrinsic" || name == "::k::annotations::Intrinsic";
    }
    if (!annotation || fn.is_template() || !fn.has_tpl_args() || fn.get_tpl_args().size() != 1
        || !fn.get_tpl_args()[0].is_type()) return false;
    auto supplied = fn.get_tpl_args()[0].type_arg;
    auto result = std::const_pointer_cast<type>(fn.get_return_type());
    if (!type::are_equal(supplied, result)) return false;
    auto owner = fn.get_owner();
    auto* layout = llvm::dyn_cast_or_null<llvm::StructType>(owner->get_struct_type()->get_llvm_type());
    if (!layout || layout->isOpaque() || layout->isPacked()) return false;
    auto descriptor = owner->get_function("getReturnType");
    if (!descriptor || descriptor->is_static() || !descriptor->is_const_member()
        || !descriptor->parameters().empty()
        || !type::is_view(descriptor->get_return_type())
        || !named(descriptor->get_return_type()->get_subtype(), "::k::rtti::Type")) return false;
    if (owner->is_imported()) return true;
    auto helper = owner->get_function("_invokeInto");
    if (!helper || helper->get_visibility() != PRIVATE || helper->is_static()
        || !helper->is_const_member() || helper->parameters().size() != 6
        || helper->has_return_type()) return false;
    const auto& parameters = helper->parameters();
    auto receiver = parameters[0]->get_type();
    if (!type::is_view(receiver) || !type::is_const(receiver->get_subtype())
        || !named(receiver->get_subtype(), "::k::Argument")
        || !type::are_equal(parameters[1]->get_type(), fn.parameters().back()->get_type())
        || !type::are_equal(parameters[2]->get_type(), descriptor->get_return_type())) return false;
    auto destination = parameters[3]->get_type();
    auto byte = type::is_pointer(destination)
        ? std::dynamic_pointer_cast<primitive_type>(destination->get_subtype()) : nullptr;
    if (!byte || byte->get_type() != primitive_type::BYTE) return false;
    for (unsigned index : {4u, 5u}) {
        auto integer = std::dynamic_pointer_cast<primitive_type>(parameters[index]->get_type());
        if (!integer || integer->get_type() != primitive_type::UNSIGNED_LONG) return false;
    }
    return true;
}

bool implementation_generator::emit_invocation_intrinsic(function_invocation_expression& expr) {
    auto member = std::dynamic_pointer_cast<member_of_object_expression>(expr.callee_expr());
    auto symbol = std::dynamic_pointer_cast<symbol_expression>(expr.callee_expr());
    auto function = member ? member->symbol().get_function() : symbol ? symbol->get_function() : nullptr;
    if (!function) return false;
    auto intrinsic = get_invocation_intrinsic(*function);
    if (intrinsic == invocation_intrinsic::none) return false;
    if (!member || intrinsic == invocation_intrinsic::invalid
        || !has_invocation_intrinsic_contract(*function))
        throw_error(static_cast<unsigned>(k::diag::type_diag::ERR_INVOKE_METHOD_ARG_MISMATCH),
            expr.first_lexeme(), "Invalid or non-canonical invocation result-storage intrinsic");
    const auto& data_layout = get_module().getDataLayout();
    auto* descriptor_layout = function->get_owner()->get_struct_type()->get_llvm_type();
    if (data_layout.getTypeAllocSize(descriptor_layout).getFixedValue()
            != 9u * data_layout.getPointerSize()
        || data_layout.getABITypeAlign(descriptor_layout).value()
            != data_layout.getPointerABIAlignment(0).value())
        throw_error(static_cast<unsigned>(k::diag::type_diag::ERR_INVOKE_METHOD_ARG_MISMATCH),
            expr.first_lexeme(), "Invocation result storage requires the canonical Function native layout");
    const bool on = intrinsic == invocation_intrinsic::result_on;
    if (expr.arguments().size() != (on ? 2u : 1u))
        throw_error(static_cast<unsigned>(k::diag::type_diag::ERR_INVOKE_METHOD_ARG_MISMATCH),
            expr.first_lexeme(), "Invocation result storage requires an explicit Argument array");
    auto result_type = std::const_pointer_cast<type>(function->get_return_type());
    auto* llvm_result = result_type ? _context->get_llvm_type(result_type) : _builder->getVoidTy();
    const bool is_void = llvm_result->isVoidTy();
    const bool sret = !is_void && needs_sret_return(result_type);
    auto* destination = sret ? _sret_destination : nullptr;
    _sret_destination = nullptr;
    llvm::Value* fresh_destination = nullptr;
    {
        call_argument_cleanup_scope cleanup(*this, true, is_void ? nullptr : result_type);
        auto* pointer = llvm::PointerType::get(**_context, 0);
        auto* nil = llvm::ConstantPointerNull::get(pointer);
        member->sub_expr()->accept(*this);
        llvm::Value* descriptor = _value;
        auto receiver_type = type::remove_const(member->sub_expr()->get_type());
        if (type::is_reference(receiver_type)) {
            auto inner = type::remove_const(receiver_type->get_subtype());
            if (type::is_owner(inner) || type::is_reference(inner))
                descriptor = _builder->CreateLoad(pointer, descriptor, "invocation_descriptor");
        }
        std::vector<llvm::Value*> values;
        for (const auto& argument : expr.arguments()) {
            argument->accept(*this);
            values.push_back(_value);
        }
        uint64_t size = 0, alignment = 1;
        if (!is_void) {
            const auto& layout = get_module().getDataLayout();
            size = layout.getTypeAllocSize(llvm_result).getFixedValue();
            alignment = layout.getABITypeAlign(llvm_result).value();
            if (!destination) {
                auto* current = _builder->GetInsertBlock()->getParent();
                llvm::IRBuilder<> entry(&current->getEntryBlock(), current->getEntryBlock().begin());
                auto* storage = entry.CreateAlloca(llvm_result, nullptr, "invocation_result_storage");
                storage->setAlignment(llvm::Align(alignment));
                destination = storage;
                fresh_destination = storage;
            }
        }
        auto owner = function->get_owner();
        std::vector<llvm::Value*> args{descriptor, on ? values[0] : nil, values.back(),
            describe_argument_type(is_void ? nullptr : result_type),
            destination ? destination : nil, _builder->getInt64(size), _builder->getInt64(alignment)};
        auto helper = owner->get_function("_invokeInto");
        if (helper) {
            auto* native = ensure_function_declared(*helper);
            create_call_or_invoke(native->getFunctionType(), native, args);
        } else {
            // KDI omits this private helper. Reconstruct only its fixed mangling
            // prototype; do not publish a model function, a body, or a target entry.
            auto prototype = k::model::function::make_shared(owner, "_invokeInto", false);
            prototype->assign_name(owner->get_name().with_back("_invokeInto"));
            prototype->set_const_member(true);
            auto array = function->parameters().back()->get_type();
            auto array_type = type::remove_const(array->get_subtype());
            auto holder = type::remove_const(array_type->get_subtype());
            prototype->append_parameter("receiver", holder->get_const()->get_view());
            prototype->append_parameter("arguments", array);
            prototype->append_parameter("expected", owner->get_function("getReturnType")->get_return_type());
            prototype->append_parameter("destination", _context->from_type(primitive_type::BYTE)->get_pointer());
            prototype->append_parameter("size", _context->from_type(primitive_type::UNSIGNED_LONG));
            prototype->append_parameter("alignment", _context->from_type(primitive_type::UNSIGNED_LONG));
            auto native = get_module().getOrInsertFunction(mangler(_context).mangle_function(*prototype),
                llvm::FunctionType::get(_builder->getVoidTy(),
                    {pointer, pointer, pointer, pointer, pointer, _builder->getInt64Ty(), _builder->getInt64Ty()}, false));
            create_call_or_invoke(native.getFunctionType(), native.getCallee(), args);
        }
        _value = is_void ? nullptr : sret ? destination
            : _builder->CreateLoad(llvm_result, destination, "invocation_result");
    }
    // Retained-source cleanup must release its pending-result guard first.
    if (fresh_destination && sret) {
        auto bare = type::remove_const(type::canonical(result_type));
        auto result_struct = std::dynamic_pointer_cast<struct_type>(bare);
        auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(fresh_destination);
        if (result_struct && alloca) {
            auto aggregate_def = result_struct->get_struct();
            if (auto un = result_struct->get_union(); un && value_type_needs_cleanup(result_struct)) {
                _expression_temporaries.push_back({alloca, nullptr, nullptr, un});
            } else if (aggregate_def) {
                if (auto dtor = aggregate_def->get_destructor())
                    _expression_temporaries.push_back({alloca, ensure_function_declared(*dtor), nullptr});
            } else if (auto un = find_union_by_struct_type(_unit.get_root_namespace(), result_struct);
                       un && un->has_nontrivial_destructor_alternative()) {
                _expression_temporaries.push_back({alloca, nullptr, nullptr, un});
            }
        }
    }
    return true;
}

}
