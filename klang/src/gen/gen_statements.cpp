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
#include <algorithm>
#include "resolvers.hpp"
#include "generators.hpp"
#include "gen_helpers.hpp"
#include "gen_callable_helpers.hpp"
#include "resolvers_scope_lookup.hpp"
#include "gen_redirect.hpp"

#include "../model/imported.hpp"
#include "../model/mangler.hpp"
#include "../model/constant_apint.hpp"
#include "../common/llvm_scope_exit.hpp"
#include "../errors.hpp"

#include <llvm/ADT/SmallString.h>
#include <algorithm>
#include <functional>
#include <limits>
#include <optional>
#include <map>
#include <set>

namespace k::model::gen {

using namespace k::model;

// ═══════════════════════════════════════════════════════════════════════════════
// Exception-aware call/invoke helper
// ═══════════════════════════════════════════════════════════════════════════════

llvm::Value* implementation_generator::get_thrown_state_slot(const char* accessor_name) {
    llvm::Module& mod = get_module();
    auto& llvm_ctx = mod.getContext();
    auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
    auto* fn_ty = llvm::FunctionType::get(ptr_ty, false);

    llvm::Function* accessor = mod.getFunction(accessor_name);
    if (!accessor) {
        accessor = llvm::Function::Create(fn_ty, llvm::Function::ExternalLinkage, accessor_name, mod);
        // The accessor only returns the address of a thread-local slot: it cannot
        // throw and always returns.
        accessor->addFnAttr(llvm::Attribute::NoUnwind);
        accessor->addFnAttr(llvm::Attribute::WillReturn);
    }
    // Always a plain call: the accessor is nounwind, it must never become an invoke.
    return _builder->CreateCall(fn_ty, accessor, {}, "thrown_state_slot");
}

implementation_generator::pending_exception_metadata
implementation_generator::save_pending_exception_metadata() {
    auto* func = _builder->GetInsertBlock()->getParent();
    auto* entry = &func->getEntryBlock();
    llvm::IRBuilder<> alloca_builder(entry, entry->begin());
    auto* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
    pending_exception_metadata metadata{
        alloca_builder.CreateAlloca(ptr_ty, nullptr, "pending_exception_chain"),
        alloca_builder.CreateAlloca(ptr_ty, nullptr, "pending_exception_type")
    };
    auto* chain_slot = get_thrown_state_slot("__k_thrown_typeinfo_chain_addr");
    auto* type_slot = get_thrown_state_slot("__k_thrown_typeinfo_addr");
    _builder->CreateStore(_builder->CreateLoad(ptr_ty, chain_slot), metadata.chain);
    _builder->CreateStore(_builder->CreateLoad(ptr_ty, type_slot), metadata.type);
    return metadata;
}

void implementation_generator::restore_pending_exception_metadata(
    const pending_exception_metadata& metadata) {
    auto* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
    auto* chain_slot = get_thrown_state_slot("__k_thrown_typeinfo_chain_addr");
    auto* type_slot = get_thrown_state_slot("__k_thrown_typeinfo_addr");
    _builder->CreateStore(_builder->CreateLoad(ptr_ty, metadata.chain), chain_slot);
    _builder->CreateStore(_builder->CreateLoad(ptr_ty, metadata.type), type_slot);
}

llvm::Value* implementation_generator::create_call_or_invoke(
    llvm::FunctionType* fn_type, llvm::Value* callee,
    llvm::ArrayRef<llvm::Value*> args, const llvm::Twine& name)
{
    llvm::BasicBlock* unwind_dest = current_unwind_dest();

    if (unwind_dest) {
        // Use invoke so exceptions unwind to the appropriate landing pad
        auto& llvm_ctx = _context->llvm_context();
        auto* current_func = _builder->GetInsertBlock()->getParent();
        auto* normal_bb = llvm::BasicBlock::Create(llvm_ctx, "invoke_cont", current_func);
        auto* invoke_inst = _builder->CreateInvoke(
            fn_type, callee, normal_bb, unwind_dest, args);
        if (!fn_type->getReturnType()->isVoidTy() && !name.isTriviallyEmpty()) {
            invoke_inst->setName(name);
        }
        _builder->SetInsertPoint(normal_bb);
        return invoke_inst;
    }
    // No exception context: plain call
    return _builder->CreateCall(fn_type, callee, args, name);
}

llvm::Value* implementation_generator::create_constructor_call(
    const constructor& ctor, llvm::Function* callee,
    llvm::ArrayRef<llvm::Value*> arguments, const llvm::Twine& name) {
    std::vector<llvm::Value*> args(arguments.begin(), arguments.end());
    // The caller supplies `this` and the explicit arguments, but not the
    // synthetic __parent__ parameter. C2 additionally supplies its trailing
    // context pointer, so compare against the callee arity rather than a
    // hard-coded C1 argument count.
    if (args.size() + 1 == callee->arg_size() && ctor.argument_parameter_offset(1)) {
        auto owner = ctor.get_owner();
        auto st = owner ? owner->get_struct_type() : nullptr;
        auto field = st ? st->get_member("__parent__") : std::nullopt;
        if (!field || !args[1]->getType()->isPointerTy()) {
            throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F030),
                ctor.get_first_lexeme(), "Cannot bind enclosing instance for copy constructor '{}'",
                {ctor.get_fq_name()});
        }
        auto* address = _builder->CreateStructGEP(_context->get_llvm_type(st), args[1],
                                                field->index, "copy_parent_slot");
        auto* parent = _builder->CreateLoad(
            _context->get_llvm_type(ctor.parameters().front()->get_type()), address, "copy_parent");
        args.insert(args.begin() + 1, parent);
    }
    auto* value = create_call_or_invoke(callee->getFunctionType(), callee, args, name);
    if (auto* call = llvm::dyn_cast<llvm::CallBase>(value)) {
        call->setCallingConv(callee->getCallingConv());
        call->setAttributes(callee->getAttributes());
    }
    return value;
}

llvm::Value* implementation_generator::create_call_or_invoke(
    llvm::FunctionCallee callee, llvm::ArrayRef<llvm::Value*> args,
    const llvm::Twine& name)
{
    return create_call_or_invoke(callee.getFunctionType(), callee.getCallee(), args, name);
}

llvm::BasicBlock* implementation_generator::current_unwind_dest() const {
    unsigned cleanup_depth = _cleanup_lpad_stack.empty() ? 0 : _cleanup_lpad_stack.top().depth;
    unsigned catch_depth = _landing_pad_stack.empty() ? 0 : _landing_pad_stack.top().depth;
    if (cleanup_depth > 0 || catch_depth > 0) {
        if (cleanup_depth > catch_depth) {
            return _cleanup_lpad_stack.top().lpad_bb;
        } else if (catch_depth > 0) {
            return _landing_pad_stack.top().lpad_bb;
        }
    }
    return nullptr;
}

/**
 * Find the union_type_def whose struct_type matches the given type.
 * Searches all namespaces in the unit (currently only root namespace).
 * Returns nullptr if not found or if the struct_type belongs to a regular aggregate.
 */
static std::shared_ptr<union_type_def> find_union_for_struct_type(
    unit& u, const std::shared_ptr<struct_type>& st)
{
    if (!st || st->get_struct()) return nullptr; // has owning aggregate → not a union
    auto root_ns = u.get_root_namespace();
    if (!root_ns) return nullptr;
    return find_union_by_struct_type(root_ns, st);
}

static lex::opt_any_lexeme get_statement_debug_lexeme(const statement& stmt)
{
    if (auto var_stmt = dynamic_cast<const variable_statement*>(&stmt)) {
        if (auto ast_var = var_stmt->get_ast_variable_decl()) {
            return lex::any_lexeme{ast_var->name};
        }
    }
    if (auto ret_stmt = dynamic_cast<const return_statement*>(&stmt)) {
        if (auto ast_ret = ret_stmt->get_ast_return_statement()) {
            return lex::any_lexeme{ast_ret->ret};
        }
    }
    if (auto break_stmt = dynamic_cast<const break_statement*>(&stmt)) {
        if (auto ast_break = break_stmt->get_ast_break_statement()) {
            return lex::any_lexeme{ast_break->break_kw};
        }
    }
    if (auto continue_stmt = dynamic_cast<const continue_statement*>(&stmt)) {
        if (auto ast_continue = continue_stmt->get_ast_continue_statement()) {
            return lex::any_lexeme{ast_continue->continue_kw};
        }
    }
    if (auto expr_stmt = dynamic_cast<const expression_statement*>(&stmt)) {
        if (auto expr = expr_stmt->get_expression()) {
            return expr->first_lexeme();
        }
    }
    if (auto throw_stmt = dynamic_cast<const throw_statement*>(&stmt)) {
        if (auto ast_throw = throw_stmt->get_ast_node_as<k::parse::ast::throw_statement>()) {
            return lex::any_lexeme{ast_throw->throw_kw};
        }
    }
    if (auto if_stmt = dynamic_cast<const if_else_statement*>(&stmt)) {
        if (auto ast_if = if_stmt->get_ast_if_else_stmt()) {
            return lex::any_lexeme{ast_if->if_kw};
        }
    }
    if (auto while_stmt = dynamic_cast<const while_statement*>(&stmt)) {
        if (auto ast_while = while_stmt->get_ast_while_stmt()) {
            return lex::any_lexeme{ast_while->while_kw};
        }
    }
    if (auto for_stmt = dynamic_cast<const for_statement*>(&stmt)) {
        if (auto ast_for = for_stmt->get_ast_for_stmt()) {
            return lex::any_lexeme{ast_for->for_kw};
        }
    }
    if (auto switch_stmt = dynamic_cast<const switch_statement*>(&stmt)) {
        if (auto ast_switch = switch_stmt->get_ast_switch_stmt()) {
            return lex::any_lexeme{ast_switch->switch_kw};
        }
    }
    if (auto case_stmt = dynamic_cast<const case_statement*>(&stmt)) {
        if (auto ast_case = case_stmt->get_ast_case_stmt()) {
            return lex::any_lexeme{ast_case->case_kw};
        }
    }
    if (auto default_stmt = dynamic_cast<const default_statement*>(&stmt)) {
        if (auto ast_default = default_stmt->get_ast_default_stmt()) {
            return lex::any_lexeme{ast_default->default_kw};
        }
    }
    if (auto try_stmt = dynamic_cast<const try_catch_statement*>(&stmt)) {
        if (auto ast_try = try_stmt->get_ast_node_as<k::parse::ast::try_catch_statement>()) {
            return lex::any_lexeme{ast_try->try_kw};
        }
    }
    if (auto catch_stmt = dynamic_cast<const catch_clause*>(&stmt)) {
        if (auto ast_catch = catch_stmt->get_ast_node_as<k::parse::ast::catch_clause>()) {
            return lex::any_lexeme{ast_catch->catch_kw};
        }
    }
    if (auto nested_block = dynamic_cast<const block*>(&stmt)) {
        if (!nested_block->get_statements().empty()) {
            return get_statement_debug_lexeme(*nested_block->get_statements().front());
        }
    }
    return std::nullopt;
}

struct debug_scope_guard {
    debug_info_emitter* debug_info = nullptr;
    llvm::IRBuilder<>* builder = nullptr;
    llvm::DIScope*& current_scope;
    llvm::DIScope* previous_scope = nullptr;
    llvm::DebugLoc previous_loc;

    debug_scope_guard(debug_info_emitter* debug_info,
                      llvm::IRBuilder<>* builder,
                      llvm::DIScope*& current_scope,
                      const lex::opt_any_lexeme& lexeme)
        : debug_info(debug_info), builder(builder), current_scope(current_scope), previous_scope(current_scope), previous_loc(builder->getCurrentDebugLocation())
    {
        if (this->debug_info && this->current_scope) {
            this->current_scope = this->debug_info->create_lexical_block(this->current_scope, lexeme);
            this->debug_info->set_current_debug_location(*this->builder, lexeme, this->current_scope);
        }
    }

    ~debug_scope_guard() {
        if (builder) {
            current_scope = previous_scope;
            builder->SetCurrentDebugLocation(previous_loc);
        }
    }
};

//
// Expression temporaries cleanup
//

void implementation_generator::emit_expression_temporary_cleanup(
    const expression_temporary_cleanup& temporary, bool direct_call) {
    llvm::BasicBlock* done = nullptr;
    if (temporary.live) {
        auto* function = _builder->GetInsertBlock()->getParent();
        auto* destroy = llvm::BasicBlock::Create(**_context, "temporary.destroy", function);
        done = llvm::BasicBlock::Create(**_context, "temporary.done", function);
        _builder->CreateCondBr(temporary.live, destroy, done);
        _builder->SetInsertPoint(destroy);
    }

    if (temporary.array_type) {
        if (direct_call) {
            emit_sized_array_elements_cleanup(_builder.get(), get_module(), _context->_functions,
                temporary.alloca, temporary.array_type);
        } else {
            emit_sized_array_elements_cleanup(_builder.get(), get_module(), _context->_functions,
                temporary.alloca, temporary.array_type, make_virtual_call_emitter());
        }
    } else if (temporary.union_type) {
        emit_union_cleanup(temporary.alloca, *temporary.union_type);
    } else if (temporary.owned_object_type) {
        // Clear the unwind flag first so a throwing destructor is never run twice.
        if (auto* guarded = guarded_owner_live_flag(temporary.alloca)) {
            _builder->CreateStore(_builder->getFalse(), guarded);
        }
        emit_owner_cleanup_if_nonnull(_builder.get(), get_module(), _context->_functions,
            temporary.alloca, temporary.owned_object_type, "temporary_owner",
            direct_call ? virtual_call_emitter{} : make_virtual_call_emitter());
    } else if (temporary.destructor) {
        if (direct_call) _builder->CreateCall(temporary.destructor, {temporary.alloca});
        else create_call_or_invoke(temporary.destructor->getFunctionType(),
                                   temporary.destructor, {temporary.alloca});
    }
    if (done) {
        _builder->CreateBr(done);
        _builder->SetInsertPoint(done);
    }
}

void implementation_generator::emit_expression_temporaries_cleanup(const lex::opt_any_lexeme& anchor_lexeme) {
    if (_expression_temporaries.empty()) {
        finish_statement_guard();
        return;
    }

    const auto previous_debug_loc = _builder->getCurrentDebugLocation();
    if (anchor_lexeme.has_value()) {
        set_debug_location(anchor_lexeme);
    }

    auto temporaries = std::move(_expression_temporaries);
    _expression_temporaries.clear();
    finish_statement_guard();
    {
        // A throwing destructor must still destroy the earlier temporaries, once.
        const bool protect = temporaries.size() > 1
            || std::any_of(temporaries.begin(), temporaries.end(),
                [](const auto& temporary) { return temporary.array_type != nullptr; });
        call_argument_cleanup_scope pending(*this, protect);
        std::vector<llvm::AllocaInst*> live;
        if (protect)
            for (const auto& temporary : temporaries)
                live.push_back(pending.track_temporary(temporary));
        for (size_t i = temporaries.size(); i > 0; --i) {
            const auto& temporary = temporaries[i - 1];
            auto* flag = protect ? live[i - 1] : nullptr;
            const bool pending = temporary.array_type != nullptr;
            if (flag && !pending) _builder->CreateStore(_builder->getFalse(), flag);
            emit_expression_temporary_cleanup(temporary);
            if (flag && pending) _builder->CreateStore(_builder->getFalse(), flag);
        }
    }

    _builder->SetCurrentDebugLocation(previous_debug_loc);
}

void implementation_generator::emit_scope_variable_cleanup(
    const std::vector<std::shared_ptr<variable_statement>>& scope_vars,
    const std::string& owner_cleanup_name,
    bool use_dtor_flags,
    const std::shared_ptr<variable_statement>& extra_skip)
{
    auto& llvm_ctx = _context->llvm_context();

    for (auto it = scope_vars.rbegin(); it != scope_vars.rend(); ++it) {
        auto& var_stmt = *it;

        if (!use_dtor_flags && extra_skip && var_stmt == extra_skip) {
            continue;
        }

        auto var_it = _context->_variables.find(var_stmt);
        if (var_it == _context->_variables.end()) continue;
        llvm::AllocaInst* alloca = var_it->second;

        auto vt = type::canonical(type::remove_const(type::canonical(var_stmt->get_type())));
        if (auto st_type = std::dynamic_pointer_cast<struct_type>(vt)) {
            if (auto agg = st_type->get_struct()) {
                auto dtor = agg->get_destructor();
                if (!dtor) continue;
                auto dtor_it = _context->_functions.find(dtor->shared_as<function>());
                if (dtor_it == _context->_functions.end()) continue;
                const bool virtual_dtor = agg->has_vtable();

                if (use_dtor_flags) {
                    auto flag_it = _dtor_flags.find(var_stmt);
                    if (flag_it != _dtor_flags.end()) {
                        auto* flag_val = _builder->CreateLoad(
                            llvm::Type::getInt1Ty(llvm_ctx), flag_it->second, "dtor_flag_chk");
                        auto* func = _builder->GetInsertBlock()->getParent();
                        auto* do_dtor_bb = llvm::BasicBlock::Create(llvm_ctx, "cleanup_dtor", func);
                        auto* skip_dtor_bb = llvm::BasicBlock::Create(llvm_ctx, "cleanup_skip_dtor", func);
                        _builder->CreateCondBr(flag_val, do_dtor_bb, skip_dtor_bb);
                        _builder->SetInsertPoint(do_dtor_bb);
                        _builder->CreateStore(llvm::ConstantInt::getFalse(llvm_ctx), flag_it->second);
                        if (virtual_dtor) {
                            emit_virtual_destructor_call(_builder.get(), *agg, alloca, make_virtual_call_emitter());
                        } else {
                            create_call_or_invoke(dtor_it->second->getFunctionType(), dtor_it->second, {alloca});
                        }
                        _builder->CreateBr(skip_dtor_bb);
                        _builder->SetInsertPoint(skip_dtor_bb);
                        continue;
                    }
                }

                if (auto flag_it = _dtor_flags.find(var_stmt); flag_it != _dtor_flags.end()) {
                    _builder->CreateStore(llvm::ConstantInt::getFalse(llvm_ctx), flag_it->second);
                }
                if (virtual_dtor) {
                    emit_virtual_destructor_call(_builder.get(), *agg, alloca, make_virtual_call_emitter());
                } else {
                    create_call_or_invoke(dtor_it->second->getFunctionType(), dtor_it->second, {alloca});
                }
            } else {
                auto udef = find_union_for_struct_type(_unit, st_type);
                if (!udef) continue;
                auto flag_it = _dtor_flags.find(var_stmt);
                if (use_dtor_flags && flag_it != _dtor_flags.end()) {
                    auto* func = _builder->GetInsertBlock()->getParent();
                    auto* destroy = llvm::BasicBlock::Create(llvm_ctx, "union_cleanup", func);
                    auto* done = llvm::BasicBlock::Create(llvm_ctx, "union_cleanup_done", func);
                    auto* live = _builder->CreateLoad(_builder->getInt1Ty(), flag_it->second);
                    _builder->CreateCondBr(live, destroy, done);
                    _builder->SetInsertPoint(destroy);
                    _builder->CreateStore(_builder->getFalse(), flag_it->second);
                    emit_union_cleanup(alloca, *udef);
                    _builder->CreateBr(done);
                    _builder->SetInsertPoint(done);
                } else {
                    if (flag_it != _dtor_flags.end())
                        _builder->CreateStore(_builder->getFalse(), flag_it->second);
                    emit_union_cleanup(alloca, *udef);
                }
            }
        } else if (auto own_type = std::dynamic_pointer_cast<owner_type>(vt)) {
            emit_owner_cleanup_if_nonnull(_builder.get(), get_module(), _context->_functions,
                alloca, own_type->get_owned_type(), owner_cleanup_name, make_virtual_call_emitter());
        } else if (auto call_type = std::dynamic_pointer_cast<callable_type>(vt)) {
            if (call_type->is_owner()) {
                emit_owned_callable_cleanup_if_nonnull(_builder.get(), get_module(),
                    alloca, _context->get_or_create_callable_llvm_type(), owner_cleanup_name, make_virtual_call_emitter());
            }
        } else if (auto arr_type = std::dynamic_pointer_cast<sized_array_type>(vt)) {
            emit_sized_array_elements_cleanup(_builder.get(), get_module(), _context->_functions,
                alloca, arr_type, make_virtual_call_emitter());
        }
    }
}

void implementation_generator::emit_early_exit_cleanup(
    size_t scope_count,
    size_t finally_count,
    const std::string& owner_cleanup_name,
    const lex::opt_any_lexeme& fallback_lexeme,
    const std::shared_ptr<variable_statement>& extra_skip)
{
    auto saved_vars = _cleanup_vars_stack;
    auto saved_depths = _cleanup_scope_depth_stack;
    auto saved_cleanups = _cleanup_lpad_stack;
    auto saved_catches = _landing_pad_stack;
    auto saved_finally = _finally_stack;
    auto saved_pending_result = _pending_return_result;
    auto restore = k::make_scope_exit([&]() {
        _cleanup_vars_stack = std::move(saved_vars);
        _cleanup_scope_depth_stack = std::move(saved_depths);
        _cleanup_lpad_stack = std::move(saved_cleanups);
        _landing_pad_stack = std::move(saved_catches);
        _finally_stack = std::move(saved_finally);
        _pending_return_result = std::move(saved_pending_result);
    });
    auto restrict_handlers = [&](unsigned depth) {
        while (!_cleanup_lpad_stack.empty() && _cleanup_lpad_stack.top().depth > depth)
            _cleanup_lpad_stack.pop();
        while (!_landing_pad_stack.empty() && _landing_pad_stack.top().depth > depth)
            _landing_pad_stack.pop();
    };
    auto cleanup_scope = [&]() {
        restrict_handlers(_cleanup_scope_depth_stack.top());
        std::vector<std::shared_ptr<variable_statement>> vars;
        bool transfers_result = false;
        for (const auto& var : _cleanup_vars_stack.top()) {
            if (extra_skip && var == extra_skip) transfers_result = true;
            else vars.push_back(var);
        }
        {
            const bool protect_result = (_pending_return_result
                && _dtor_flags.count(_pending_return_result)) || _pending_return_storage;
            call_argument_cleanup_scope guard(*this, protect_result);
            guard.track_variable(_pending_return_result);
            guard.track_storage(_pending_return_storage_type, _pending_return_storage);
            emit_scope_variable_cleanup(vars, owner_cleanup_name, true);
        }
        _cleanup_vars_stack.pop();
        _cleanup_scope_depth_stack.pop();
        if (transfers_result && _sret_ptr && _dtor_flags.count(extra_skip))
            _pending_return_result = extra_skip;
        --scope_count;
    };

    while (finally_count && !_finally_stack.empty()) {
        auto ctx = _finally_stack.top();
        while (scope_count && _cleanup_vars_stack.size() > ctx.cleanup_scope_depth)
            cleanup_scope();
        _finally_stack.pop();
        --finally_count;
        restrict_handlers(ctx.outer_lpad_depth);
        set_debug_location(ctx.origin_lexeme ? ctx.origin_lexeme : fallback_lexeme);
        if (ctx.abandoned_exception) {
            auto* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
            emit_abandoned_exception_cleanup(_builder->CreateLoad(ptr_ty, ctx.abandoned_exception));
        }
        if (ctx.in_catch) {
            auto cxa_end = _context->module().getOrInsertFunction("__cxa_end_catch",
                llvm::FunctionType::get(llvm::Type::getVoidTy(_context->llvm_context()), {}, false));
            _builder->CreateCall(cxa_end);
        }
        if (ctx.finally_body) {
            {
                const bool protect_result = (_pending_return_result
                    && _dtor_flags.count(_pending_return_result)) || _pending_return_storage;
                call_argument_cleanup_scope guard(*this, protect_result);
                guard.track_variable(_pending_return_result);
                guard.track_storage(_pending_return_storage_type, _pending_return_storage);
                ctx.finally_body->accept(*this);
            }
            if (_builder->GetInsertBlock()->getTerminator()) return;
        }
    }
    while (scope_count && !_cleanup_vars_stack.empty()) cleanup_scope();
}

void implementation_generator::emit_abandoned_exception_cleanup(llvm::Value* exception)
{
    auto& llvm_ctx = _context->llvm_context();
    auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
    auto begin = get_module().getOrInsertFunction("__cxa_begin_catch",
        llvm::FunctionType::get(ptr_ty, {ptr_ty}, false));
    auto end = get_module().getOrInsertFunction("__cxa_end_catch",
        llvm::FunctionType::get(llvm::Type::getVoidTy(llvm_ctx), {}, false));
    _builder->CreateCall(begin, {exception});
    _builder->CreateCall(end);
}

void implementation_generator::emit_pending_exception_finally(
    const std::shared_ptr<block>& body, llvm::AllocaInst* exception,
    const lex::opt_any_lexeme& origin)
{
    if (!body) return;
    auto& llvm_ctx = _context->llvm_context();
    auto* func = _builder->GetInsertBlock()->getParent();
    auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
    auto* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);
    auto* lpad_type = llvm::StructType::get(llvm_ctx, {ptr_ty, i32_ty});
    llvm::IRBuilder<> entry(&func->getEntryBlock(), func->getEntryBlock().begin());
    if (!_exc_ptr_slot) {
        _exc_ptr_slot = entry.CreateAlloca(ptr_ty, nullptr, "exc_ptr_cleanup_slot");
        _exc_sel_slot = entry.CreateAlloca(i32_ty, nullptr, "exc_sel_cleanup_slot");
    }
    auto* replacement_ptr = entry.CreateAlloca(ptr_ty, nullptr, "finally_replacement_ptr");
    auto* replacement_sel = entry.CreateAlloca(i32_ty, nullptr, "finally_replacement_sel");

    cleanup_lpad_context cleanup{};
    cleanup.lpad_bb = llvm::BasicBlock::Create(llvm_ctx, "finally_replacement_lpad", func);
    cleanup.cleanup_code_bb = llvm::BasicBlock::Create(llvm_ctx, "finally_replacement_cleanup", func);
    const unsigned cleanup_depth = _cleanup_lpad_stack.empty() ? 0 : _cleanup_lpad_stack.top().depth;
    const unsigned catch_depth = _landing_pad_stack.empty() ? 0 : _landing_pad_stack.top().depth;
    const bool has_handler = catch_depth && _landing_pad_stack.top().has_handler;
    if (cleanup_depth > catch_depth) {
        cleanup.continuation = cleanup_lpad_context::CHAIN_TO_OUTER_CLEANUP;
        cleanup.chain_target_bb = _cleanup_lpad_stack.top().cleanup_code_bb;
    } else if (catch_depth) {
        const auto& outer = _landing_pad_stack.top();
        cleanup.continuation = cleanup_lpad_context::CHAIN_TO_CATCH_DISPATCH;
        cleanup.chain_target_bb = outer.dispatch_bb;
        cleanup.catch_exc_alloca = outer.exc_ptr_alloca;
        cleanup.catch_exc_sel_alloca = outer.exc_sel_alloca;
    } else {
        cleanup.continuation = cleanup_lpad_context::RESUME;
    }
    const unsigned outer_depth = _lpad_depth_counter;
    cleanup.depth = ++_lpad_depth_counter;
    _cleanup_lpad_stack.push(cleanup);
    _finally_stack.push({nullptr, false, origin, _cleanup_vars_stack.size(), outer_depth, exception});
    {
        auto restore = k::make_scope_exit([&]() {
            _finally_stack.pop();
            _cleanup_lpad_stack.pop();
        });
        body->accept(*this);
    }

    auto* normal_bb = _builder->GetInsertBlock();
    auto* saved_value = _value;
    auto saved_loc = _builder->getCurrentDebugLocation();
    _builder->SetInsertPoint(cleanup.lpad_bb);
    auto* lpad = _builder->CreateLandingPad(lpad_type, has_handler ? 1 : 0, "finally_replacement");
    lpad->setCleanup(true);
    if (has_handler) lpad->addClause(llvm::ConstantPointerNull::get(ptr_ty));
    _builder->CreateStore(_builder->CreateExtractValue(lpad, 0), _exc_ptr_slot);
    _builder->CreateStore(_builder->CreateExtractValue(lpad, 1), _exc_sel_slot);
    _builder->CreateBr(cleanup.cleanup_code_bb);

    _builder->SetInsertPoint(cleanup.cleanup_code_bb);
    auto* new_ptr = _builder->CreateLoad(ptr_ty, _exc_ptr_slot);
    auto* new_sel = _builder->CreateLoad(i32_ty, _exc_sel_slot);
    _builder->CreateStore(new_ptr, replacement_ptr);
    _builder->CreateStore(new_sel, replacement_sel);
    auto metadata = save_pending_exception_metadata();
    auto* old_ptr = _builder->CreateLoad(ptr_ty, exception);
    auto* discard = llvm::BasicBlock::Create(llvm_ctx, "finally_discard_exception", func);
    auto* forward = llvm::BasicBlock::Create(llvm_ctx, "finally_forward_exception", func);
    _builder->CreateCondBr(_builder->CreateICmpEQ(old_ptr, new_ptr), forward, discard);
    _builder->SetInsertPoint(discard);
    // Balancing begin/end both releases the abandoned unwind object and fixes
    // the ABI uncaught-exception count; never consume a rethrow of that object.
    emit_abandoned_exception_cleanup(old_ptr);
    _builder->CreateBr(forward);
    _builder->SetInsertPoint(forward);
    restore_pending_exception_metadata(metadata);
    new_ptr = _builder->CreateLoad(ptr_ty, replacement_ptr);
    new_sel = _builder->CreateLoad(i32_ty, replacement_sel);
    if (cleanup.continuation == cleanup_lpad_context::CHAIN_TO_OUTER_CLEANUP) {
        _builder->CreateStore(new_ptr, _exc_ptr_slot);
        _builder->CreateStore(new_sel, _exc_sel_slot);
        _builder->CreateBr(cleanup.chain_target_bb);
    } else if (cleanup.continuation == cleanup_lpad_context::CHAIN_TO_CATCH_DISPATCH) {
        _builder->CreateStore(new_ptr, cleanup.catch_exc_alloca);
        _builder->CreateStore(new_sel, cleanup.catch_exc_sel_alloca);
        _builder->CreateBr(cleanup.chain_target_bb);
    } else {
        auto* resume = _builder->CreateInsertValue(llvm::UndefValue::get(lpad_type), new_ptr, 0);
        resume = _builder->CreateInsertValue(resume, new_sel, 1);
        _builder->CreateResume(resume);
    }
    _builder->SetInsertPoint(normal_bb);
    _builder->SetCurrentDebugLocation(saved_loc);
    _value = saved_value;
}

void implementation_generator::emit_active_parameter_cleanup(const std::string& owner_cleanup_name)
{
    if (!_owner_params_stack.empty()) {
        auto& params = _owner_params_stack.top();
        for (auto it = params.rbegin(); it != params.rend(); ++it) {
            auto& param = *it;
            auto param_it = _context->_parameter_variables.find(param);
            if (param_it == _context->_parameter_variables.end()) continue;
            auto owned_type = by_value_parameter_type(param->get_type());
            if (auto own_type = std::dynamic_pointer_cast<owner_type>(owned_type)) {
                emit_owner_cleanup_if_nonnull(_builder.get(), get_module(), _context->_functions,
                    param_it->second, own_type->get_owned_type(), owner_cleanup_name, make_virtual_call_emitter());
            } else if (auto call_type = std::dynamic_pointer_cast<callable_type>(owned_type)) {
                if (call_type->is_owner()) {
                    emit_owned_callable_cleanup_if_nonnull(_builder.get(), get_module(),
                        param_it->second, _context->get_or_create_callable_llvm_type(),
                        owner_cleanup_name, make_virtual_call_emitter());
                }
            }
        }
    }

    if (!_struct_params_stack.empty()) {
        auto& params = _struct_params_stack.top();
        for (auto it = params.rbegin(); it != params.rend(); ++it) {
            auto& param = *it;
            auto st_type = std::dynamic_pointer_cast<struct_type>(
                type::remove_const(type::canonical(param->get_type())));
            if (!st_type) continue;
            auto agg = st_type->get_struct();
            auto un = agg ? nullptr : find_union_for_struct_type(_unit, st_type);
            auto dtor = agg ? agg->get_destructor() : nullptr;
            if (!dtor && !(un && value_type_needs_cleanup(st_type))) continue;
            auto param_it = _context->_parameter_variables.find(param);
            if (param_it == _context->_parameter_variables.end()) continue;
            auto* fn = _builder->GetInsertBlock()->getParent();
            auto* done = llvm::BasicBlock::Create(_context->llvm_context(), "param_destroyed", fn);
            auto flag_it = _struct_param_dtor_flags.find(param);
            if (flag_it != _struct_param_dtor_flags.end()) {
                auto* destroy = llvm::BasicBlock::Create(_context->llvm_context(), "param_destroy", fn);
                auto* live = _builder->CreateLoad(
                    llvm::Type::getInt1Ty(_context->llvm_context()), flag_it->second);
                _builder->CreateCondBr(live, destroy, done);
                _builder->SetInsertPoint(destroy);
                _builder->CreateStore(
                    llvm::ConstantInt::getFalse(_context->llvm_context()), flag_it->second);
            }
            if (dtor) {
                if (auto* llvm_dtor = _context->lookup_llvm_function(dtor)) {
                    create_call_or_invoke(llvm_dtor->getFunctionType(), llvm_dtor, {param_it->second});
                }
            } else {
                emit_union_cleanup(param_it->second, *un);
            }
            _builder->CreateBr(done);
            _builder->SetInsertPoint(done);
        }
    }
}

//
// Block
//

void symbol_resolver::visit_block(block& block)
{
    check_alias_declarations(block, block);

    // Look at static/global var definitions
    for (auto var_entry : block.variables()) {
        if (auto global_var = std::dynamic_pointer_cast<global_variable_definition>(var_entry.second)) {
            global_var->accept(*this);
        }
    }
    // Statements
    // The statements owned by a case whose binding decision is deferred are resolved once it is taken.
    bool skipping = false;
    for(auto& stmt : block.get_statements()) {
        if (skipping) {
            if (!switch_statement::carries_label(stmt)) continue;
            skipping = false;
        }
        stmt->accept(*this);
        if (switch_statement::starts_deferred_region(stmt)) skipping = true;
    }
}

void type_reference_resolver::visit_block(block& block)
{
    // Look at static/global var definitions
    for (auto var_entry : block.variables()) {
        if (auto global_var = std::dynamic_pointer_cast<global_variable_definition>(var_entry.second)) {
            global_var->accept(*this);
        }
    }
    // Statements
    for(auto& stmt : block.get_statements()) {
        stmt->accept(*this);
    }
}

void declaration_generator::visit_block(block& block) {
    // Look at static/global var definitions
    for (auto var_entry : block.variables()) {
        if (auto global_var = std::dynamic_pointer_cast<global_variable_definition>(var_entry.second)) {
            global_var->accept(*this);
        }
    }
    // Statements
    for(auto stmt : block.get_statements()) {
        stmt->accept(*this);
    }
}

/**
 * Generate LLVM IR for a block: set up cleanup tracking and visit all statements.
 *
 * Steps:
 *   1. Push new cleanup block and variable tracking stacks.
 *   2. Push cleanup landing pad for exception unwinding (if needed).
 *   3. Visit each statement in the block.
 *   4. On block exit: emit destructor calls for all block-scoped struct/owner variables.
 *   5. Emit cleanup landing pad code (exception path).
 *   6. Pop cleanup stacks.
 */
void implementation_generator::visit_block(block& blk) {
    llvm::DIScope* previous_debug_scope = _current_debug_scope;
    llvm::DebugLoc previous_debug_loc = _builder->getCurrentDebugLocation();
    if (_debug_info && _current_debug_scope && !blk.get_direct_function() && !blk.get_statements().empty()) {
        auto block_lexeme = get_statement_debug_lexeme(*blk.get_statements().front());
        _current_debug_scope = _debug_info->create_lexical_block(
            _current_debug_scope,
            block_lexeme);
        _debug_info->set_current_debug_location(*_builder, block_lexeme, _current_debug_scope);
    }

    // Look at static/global var definitions
    for (auto var_entry : blk.variables()) {
        if (auto global_var = std::dynamic_pointer_cast<global_variable_definition>(var_entry.second)) {
            global_var->accept(*this);
        }
    }

    // Collect local variable_statements whose type is a struct with a destructor,
    // an owner type (owner variables must be freed at scope exit), or a union with
    // non-trivially-destructible alternatives, in declaration order.
    std::vector<std::shared_ptr<variable_statement>> dtor_vars;
    for (auto& block_stmt : blk.get_statements()) {
        // A variable declared directly under case/default labels belongs to this block.
        std::shared_ptr<statement> stmt = block_stmt;
        while (stmt) {
            if (auto c = std::dynamic_pointer_cast<case_statement>(stmt)) stmt = c->get_nested_stmt();
            else if (auto d = std::dynamic_pointer_cast<default_statement>(stmt)) stmt = d->get_nested_stmt();
            else break;
        }
        if (auto var_stmt = std::dynamic_pointer_cast<variable_statement>(stmt)) {
            auto vt = type::canonical(type::remove_const(type::canonical(var_stmt->get_type())));
            // Struct with destructor
            if (auto st_type = std::dynamic_pointer_cast<struct_type>(vt)) {
                auto agg = st_type->get_struct();
                auto un = agg ? nullptr : find_union_for_struct_type(_unit, st_type);
                if ((agg && agg->get_destructor()) || (un && un->has_nontrivial_destructor_alternative())) {
                    dtor_vars.push_back(var_stmt);
                }
            }
            // Owner type — always needs cleanup (destroy + free on scope exit)
            if (type::is_owner(vt)) {
                dtor_vars.push_back(var_stmt);
            }

            if (auto ct = std::dynamic_pointer_cast<callable_type>(vt)) {
                if (ct->is_owner()) {
                    dtor_vars.push_back(var_stmt);
                }
            }

            if (std::dynamic_pointer_cast<sized_array_type>(vt)) {
                dtor_vars.push_back(var_stmt);
            }
        }
    }

    const bool needs_cleanup = !dtor_vars.empty();

    llvm::Function* func = _builder->GetInsertBlock()->getParent();
    llvm::BasicBlock* cleanup_block = nullptr;
    llvm::BasicBlock* continue_block = nullptr;

    // Step 1: Push new cleanup block and variable tracking stacks
    // Step 2: Push cleanup landing pad for exception unwinding
    // An open statement guard must be closed before a new context can sit above it.
    if (needs_cleanup) finish_statement_guard();
    if (needs_cleanup) {
        cleanup_block  = llvm::BasicBlock::Create(**_context, "block-cleanup");
        continue_block = llvm::BasicBlock::Create(**_context, "block-continue");
        // Push cleanup block and variable list so visit_return_statement can use them
        _cleanup_blocks.push(cleanup_block);
        _cleanup_vars_stack.push(dtor_vars);

        // Set personality function (required for any function with landing pads)
        if (!func->hasPersonalityFn()) {
            auto& mod = _context->module();
            auto* i32_ty = llvm::Type::getInt32Ty(_context->llvm_context());
            auto personality = mod.getOrInsertFunction("__gxx_personality_v0",
                llvm::FunctionType::get(i32_ty, true));
            func->setPersonalityFn(llvm::cast<llvm::Constant>(personality.getCallee()));
        }

        // Create per-function exception slots if not already done
        if (!_exc_ptr_slot) {
            auto* entry_bb = &func->getEntryBlock();
            llvm::IRBuilder<> alloca_builder(entry_bb, entry_bb->begin());
            auto* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
            auto* i32_ty = llvm::Type::getInt32Ty(_context->llvm_context());
            _exc_ptr_slot = alloca_builder.CreateAlloca(ptr_ty, nullptr, "exc_ptr_cleanup_slot");
            _exc_sel_slot = alloca_builder.CreateAlloca(i32_ty, nullptr, "exc_sel_cleanup_slot");
        }

        // Create the cleanup landing pad BB
        auto* lpad_bb = llvm::BasicBlock::Create(**_context, "cleanup_lpad");
        auto* cleanup_code_bb = llvm::BasicBlock::Create(**_context, "cleanup_unwind");

        // Determine continuation after cleanup
        cleanup_lpad_context ctx;
        ctx.lpad_bb = lpad_bb;
        ctx.cleanup_code_bb = cleanup_code_bb;
        ctx.catch_exc_alloca = nullptr;
        ctx.catch_exc_sel_alloca = nullptr;
        ctx.chain_target_bb = nullptr;

        if (!_cleanup_lpad_stack.empty() || !_landing_pad_stack.empty()) {
            // Chain to whichever outer handler is innermost (highest depth)
            unsigned outer_cleanup_depth = _cleanup_lpad_stack.empty() ? 0 : _cleanup_lpad_stack.top().depth;
            unsigned outer_catch_depth = _landing_pad_stack.empty() ? 0 : _landing_pad_stack.top().depth;

            if (outer_cleanup_depth > outer_catch_depth) {
                // Chain to outer cleanup landing pad's cleanup code
                ctx.continuation = cleanup_lpad_context::CHAIN_TO_OUTER_CLEANUP;
                ctx.chain_target_bb = _cleanup_lpad_stack.top().cleanup_code_bb;
            } else if (outer_catch_depth > 0) {
                // Chain to try-catch dispatch
                ctx.continuation = cleanup_lpad_context::CHAIN_TO_CATCH_DISPATCH;
                ctx.chain_target_bb = _landing_pad_stack.top().dispatch_bb;
                ctx.catch_exc_alloca = _landing_pad_stack.top().exc_ptr_alloca;
                ctx.catch_exc_sel_alloca = _landing_pad_stack.top().exc_sel_alloca;
            } else {
                ctx.continuation = cleanup_lpad_context::RESUME;
            }
        } else {
            // Resume (outermost)
            ctx.continuation = cleanup_lpad_context::RESUME;
        }

        ctx.depth = ++_lpad_depth_counter;
        _cleanup_lpad_stack.push(ctx);
        _cleanup_scope_depth_stack.push(ctx.depth);
    }

    // Generate statements normally
    for (auto& stmt : blk.get_statements()) {
        stmt->accept(*this);
        // A statement that left borrowed-owner protection open must not leak it to the next one.
        finish_statement_guard();
    }

    if (needs_cleanup) {
        // On the normal exit path, branch to cleanup (only if not already terminated by return/break/etc.)
        if (!_builder->GetInsertBlock()->getTerminator()) {
            _builder->CreateBr(cleanup_block);
        }

        // Emit normal-path cleanup block: call destructors in REVERSE declaration order
        func->insert(func->end(), cleanup_block);
        _builder->SetInsertPoint(cleanup_block);

        auto direct_function = blk.get_direct_function();
        auto fallthrough_result = _sret_ptr && direct_function
            ? direct_function->get_named_return_var() : nullptr;
        emit_scope_variable_cleanup(dtor_vars, "owner_cleanup", false, fallthrough_result);

        // On normal path, branch to continue
        _builder->CreateBr(continue_block);

        // ── Emit cleanup landing pad (exception path) ──
        auto cleanup_ctx = _cleanup_lpad_stack.top();
        _cleanup_lpad_stack.pop();

        auto* lpad_bb = cleanup_ctx.lpad_bb;
        auto* cleanup_code_bb = cleanup_ctx.cleanup_code_bb;

        // Landing pad entry: extract exception info and store to shared slots
        func->insert(func->end(), lpad_bb);
        _builder->SetInsertPoint(lpad_bb);

        auto& llvm_ctx = _context->llvm_context();
        auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
        auto* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);
        auto* lpad_type = llvm::StructType::get(llvm_ctx, {ptr_ty, i32_ty});

        // A cleanup must advertise a handler only when an enclosing try can catch.
        // Otherwise phase 1 must continue searching for a handler in the caller.
        const bool has_local_handler =
            !_landing_pad_stack.empty() && _landing_pad_stack.top().has_handler;
        llvm::LandingPadInst* lpad;
        if (has_local_handler) {
            lpad = _builder->CreateLandingPad(lpad_type, 1, "cleanup_lpad_val");
            lpad->setCleanup(true);
            lpad->addClause(llvm::ConstantPointerNull::get(ptr_ty)); // catch-all
        } else {
            lpad = _builder->CreateLandingPad(lpad_type, 0, "cleanup_lpad_val");
            lpad->setCleanup(true);
        }

        auto* exc_ptr = _builder->CreateExtractValue(lpad, 0, "exc_ptr_unwind");
        auto* exc_sel = _builder->CreateExtractValue(lpad, 1, "exc_sel_unwind");
        _builder->CreateStore(exc_ptr, _exc_ptr_slot);
        _builder->CreateStore(exc_sel, _exc_sel_slot);
        _builder->CreateBr(cleanup_code_bb);

        // Cleanup code: destroy scope vars in reverse order (checking flags/null)
        func->insert(func->end(), cleanup_code_bb);
        _builder->SetInsertPoint(cleanup_code_bb);

        auto pending_metadata = save_pending_exception_metadata();
        emit_scope_variable_cleanup(dtor_vars, "unwind_owner", true);
        restore_pending_exception_metadata(pending_metadata);

        // Chain to continuation
        switch (cleanup_ctx.continuation) {
        case cleanup_lpad_context::CHAIN_TO_OUTER_CLEANUP:
            _builder->CreateBr(cleanup_ctx.chain_target_bb);
            break;
        case cleanup_lpad_context::CHAIN_TO_CATCH_DISPATCH: {
            // Store exc ptr and selector into catch context's allocas and branch to catch dispatch
            auto* exc_for_catch = _builder->CreateLoad(ptr_ty, _exc_ptr_slot, "exc_for_catch");
            auto* sel_for_catch = _builder->CreateLoad(i32_ty, _exc_sel_slot, "sel_for_catch");
            if (cleanup_ctx.catch_exc_alloca) {
                _builder->CreateStore(exc_for_catch, cleanup_ctx.catch_exc_alloca);
            }
            if (cleanup_ctx.catch_exc_sel_alloca) {
                _builder->CreateStore(sel_for_catch, cleanup_ctx.catch_exc_sel_alloca);
            }
            _builder->CreateBr(cleanup_ctx.chain_target_bb);
            break;
        }
        case cleanup_lpad_context::RESUME: {
            // Resume unwinding with saved exception state
            auto* resume_ptr = _builder->CreateLoad(ptr_ty, _exc_ptr_slot, "resume_ptr");
            auto* resume_sel = _builder->CreateLoad(i32_ty, _exc_sel_slot, "resume_sel");
            auto* resume_val = llvm::UndefValue::get(lpad_type);
            auto* resume_val2 = _builder->CreateInsertValue(resume_val, resume_ptr, 0);
            auto* resume_val3 = _builder->CreateInsertValue(resume_val2, resume_sel, 1);
            _builder->CreateResume(resume_val3);
            break;
        }
        }

        // Pop normal-path cleanup stacks
        _cleanup_blocks.pop();
        _cleanup_vars_stack.pop();
        _cleanup_scope_depth_stack.pop();

        // Emit continue block and set insert point there
        func->insert(func->end(), continue_block);
        _builder->SetInsertPoint(continue_block);
    }

    _current_debug_scope = previous_debug_scope;
    _builder->SetCurrentDebugLocation(previous_debug_loc);
}

//
// Return
//

void symbol_resolver::visit_return_statement(return_statement& stmt)
{
    if(auto expr = stmt.get_expression()) {
        expr->accept(*this);
    }
}

/**
 * Resolve a return statement: validate return expression type matches function return type.
 *
 * Steps:
 *   1. Resolve the return expression (if any).
 *   2. Adapt the expression type to match the enclosing function's return type.
 */
void type_reference_resolver::visit_return_statement(return_statement& stmt)
{
    auto func = stmt.get_block() ? stmt.get_block()->get_function() : nullptr;
    if (!func && !_function_stack.empty()) {
        func = _function_stack.back();
    }
    if (!func) return;

    bool is_ctor_dtor = std::dynamic_pointer_cast<constructor>(func)
                     || std::dynamic_pointer_cast<destructor>(func)
                     || std::dynamic_pointer_cast<static_constructor>(func)
                     || std::dynamic_pointer_cast<static_destructor>(func);

    auto expr = stmt.get_expression();

    if (!expr) {
        // Bare return;
        if (!func->has_explicit_return_type()) {
            if (func->has_return_type()) {
                lex::opt_any_lexeme ret_lex;
                if (stmt.get_ast_return_statement()) ret_lex = lex::any_lexeme{stmt.get_ast_return_statement()->ret};
                throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_RETURN_VOID_AND_NONVOID),
                    ret_lex, "Function '{}' with deduced return type cannot mix 'return;' with 'return <expression>;'",
                    {func->get_fq_name()});
            }
            func->set_has_bare_return(true);
        }
        return;
    }

    if (is_ctor_dtor) {
        throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_RETURN_TYPE_MISMATCH),
            stmt.get_ast_return_statement() ? lex::any_lexeme{stmt.get_ast_return_statement()->ret} : lex::opt_any_lexeme{},
            "Constructors and destructors cannot return a value");
    }

    if (!func->has_explicit_return_type() && func->has_bare_return()) {
        lex::opt_any_lexeme ret_lex;
        if (stmt.get_ast_return_statement()) ret_lex = lex::any_lexeme{stmt.get_ast_return_statement()->ret};
        throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_RETURN_VOID_AND_NONVOID),
            ret_lex, "Function '{}' with deduced return type cannot mix 'return;' with 'return <expression>;'",
            {func->get_fq_name()});
    }

    auto ret_type = func->get_return_type();

    if (stmt.is_named_result_assignment()) {
        expr->accept(*this);
        return;
    }

    // Step 1: Resolve the return expression (if any)
    if(expr) {
        // Warn if function uses named return variable and return has an expression
        if (func->has_named_return_var()) {
            if (stmt.get_ast_return_statement()) {
                warn(static_cast<unsigned int>(k::diag::statement_diag::WARN_UNREACHABLE_AFTER_RETURN), lex::any_lexeme{stmt.get_ast_return_statement()->ret},
                    "Function with named return variable '{}' uses 'return expr;'; "
                    "the expression will be assigned to '{}' before returning",
                    {func->get_named_return_var()->get_short_name(),
                     func->get_named_return_var()->get_short_name()});
            }

            if (type::is_struct(type::canonical(ret_type))) {
                auto assignment = simple_assignation_expression::make_shared(
                    symbol_expression::from_variable(func->get_named_return_var()), expr);
                stmt.set_expression(assignment);
                stmt.set_named_result_assignment(true);
                assignment->accept(*this);
                return;
            }
        }

        // Step 2: Adapt the expression type to match the enclosing function's return type
        _replacement_expr = nullptr;
        {
            target_scope scope(*this, ret_type, target_context_kind::RETURN_STMT);
            expr->accept(*this);
        }
        if (_replacement_expr) {
            stmt.set_expression(_replacement_expr);
            expr = _replacement_expr;
            _replacement_expr = nullptr;
        }

        // Deduce return type if not explicit and not yet set
        if (!func->has_explicit_return_type() && !func->has_return_type()) {
            auto deduced_t = expr->get_type();
            if (deduced_t) {
                if (type::is_reference(deduced_t)) {
                    deduced_t = std::dynamic_pointer_cast<reference_type>(deduced_t)->get_subtype();
                }
                deduced_t = type::remove_const(deduced_t);
            }
            func->set_return_type(deduced_t);
            if (!func->is_extern()) {
                func->update_mangled_name();
            }
            ret_type = deduced_t;

            // Emit warning only for classic (non-lambda) functions returning non-void without explicit type annotation
            if (deduced_t && !func->is_lambda()
                && func->get_short_name().rfind("__lambda_", 0) != 0
                && func->get_short_name() != "__invoke") {
                lex::opt_any_lexeme fn_lex;
                if (auto ast_fd = func->get_ast_function_decl()) {
                    fn_lex = lex::any_lexeme{ast_fd->name};
                }
                warn(static_cast<unsigned int>(k::diag::function_diag::WARN_FUNC_RETURN_TYPE_OMITTED), fn_lex,
                    "Function '{}' omits an explicit return type and returns non-void ('{}'); explicit return type annotation is recommended for non-lambda functions",
                    {func->get_fq_name(), deduced_t->to_string()});
            }
        }
        // Temporary array return: keep the temporary as a reference so codegen can
        // copy from the materialized stack object into the sret destination.
        bool keep_temp_array_ref = false;
        if (auto arr_tmp = std::dynamic_pointer_cast<array_init_expression>(expr)) {
            if (arr_tmp->is_temporary() && expr->get_type()
                && type::is_reference(expr->get_type()) && type::is_sized_array(ret_type)) {
                auto src_ref = std::dynamic_pointer_cast<reference_type>(expr->get_type());
                auto src_arr = src_ref ? src_ref->get_subtype() : nullptr;
                if (src_arr && type::are_equal(type::remove_const(src_arr), type::remove_const(ret_type))) {
                    keep_temp_array_ref = true;
                }
            }
        }

        // Returning a base-typed expression where a typedef is expected cannot be
        // enforced at link time (the symbol is mangled with the canonical type),
        // so it is only reported.
        check_strong_alias_conversion(expr, ret_type, alias_conv_site::RETURN,
                                      stmt.get_ast_return_statement()
                                          ? lex::opt_any_lexeme{lex::any_lexeme{stmt.get_ast_return_statement()->ret}}
                                          : lex::opt_any_lexeme{});

        auto cast = keep_temp_array_ref ? expr : adapt_type(expr, ret_type);
        if(!cast) {
            const auto render_type = [](const std::shared_ptr<type>& value) {
                if (!value) return std::string{"void"};
                auto nominal = type::canonical(value);
                while (auto subtype = nominal->get_subtype()) nominal = type::canonical(subtype);
                std::string qualified;
                if (auto en = std::dynamic_pointer_cast<enum_type>(nominal)) {
                    if (auto declaration = en->get_enumeration()) qualified = declaration->get_fq_name();
                }
                if (auto aggregate = std::dynamic_pointer_cast<struct_type>(nominal)) {
                    if (auto declaration = aggregate->get_struct()) qualified = declaration->get_fq_name();
                }
                if (!qualified.empty()) {
                    return nominal == value ? qualified : value->to_string() + " [" + qualified + "]";
                }
                return value->to_string();
            };
            throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_RETURN_TYPE_MISMATCH), lex::any_lexeme(stmt.get_ast_return_statement()->ret),
                        "Return expression type '{}' must be compatible with expected return type '{}' of function '{}'",
                        {render_type(expr->get_type()), render_type(ret_type), func->get_fq_name()});
        } else if(cast != expr ) {
            // A fresh derived owner converted to a returned base reference would dangle (and leak).
            if (auto up = std::dynamic_pointer_cast<cast_expression>(cast);
                up && up->sub_expr() == expr && ret_type && type::is_reference(type::canonical(ret_type))
                && expr->get_type() && type::is_owner(type::canonical(type::remove_const(expr->get_type())))
                && (is_fresh_owner_producer(expr) || std::dynamic_pointer_cast<ternary_expression>(expr))
                && !type::are_equal(
                    type::remove_const(type::canonical(expr->get_type())->get_subtype()),
                    type::remove_const(type::canonical(ret_type)->get_subtype()))) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_BORROWED_OWNER_TEMPORARY_ESCAPES),
                    stmt.get_ast_return_statement() ? lex::any_lexeme{stmt.get_ast_return_statement()->ret}
                                                    : lex::opt_any_lexeme{},
                    "A temporary owner converted to a reference to its base can only be passed directly as "
                    "a call argument or used as a method receiver; bind it to an owner variable first");
            }
            // Casted, assign casted expression as return expr.
            stmt.set_expression(cast);
        } else {
            // Compatible type, no need to cast.
        }
    }
}

void declaration_generator::visit_return_statement(return_statement& stmt) {
    // Nothing to do here (nothing in expressions)
}

/**
 * Generate LLVM IR for a return statement.
 *
 * Steps:
 *   1. Evaluate the return expression (if any).
 *   2. Emit cleanup for all block-scoped variables (reverse order).
 *   3. For sret functions: store result into sret pointer.
 *   4. For NRVO candidates: no copy needed (already in sret destination).
 *   5. Emit ret instruction.
 */
void implementation_generator::visit_return_statement(return_statement& stmt) {

    auto func = stmt.get_block()->get_function();
    auto named_ret_var = func ? func->get_named_return_var() : nullptr;
    auto return_lexeme = get_statement_debug_lexeme(stmt);
    auto transferred_var = named_ret_var;

    std::shared_ptr<sized_array_type> result_array;
    if (_sret_ptr && func && !named_ret_var && func->get_return_type()) {
        auto result_type = type::canonical(type::remove_const(type::canonical(func->get_return_type())));
        result_array = std::dynamic_pointer_cast<sized_array_type>(result_type);
        if (result_array && !value_type_needs_cleanup(result_array)) result_array = nullptr;
    }
    auto previous_pending_storage = std::make_pair(_pending_return_storage, _pending_return_storage_type);
    auto restore_pending_storage = k::make_scope_exit([&]() {
        std::tie(_pending_return_storage, _pending_return_storage_type) = previous_pending_storage;
    });

    // Evaluate the return expression first (before any destructor calls)
    llvm::Value* ret_value = nullptr;
    if (auto expr = stmt.get_expression()) {
        _value = nullptr;

        // Named return variable: return expr is treated as assignment to the named var + return.
        // (Warning is emitted during validation, not here.)
        if (named_ret_var) {
            // Evaluate the expression
            expr->accept(*this);
            ret_value = _value;
            _value = nullptr;

            // Store into named return variable
            if (ret_value && !stmt.is_named_result_assignment()) {
                auto var_it = _context->_variables.find(named_ret_var);
                if (var_it != _context->_variables.end()) {
                    if (_sret_ptr) {
                        // sret: store into sret_ptr (which is what the named var alloca will be RAUW'd to)
                        if (ret_value != _sret_ptr) {
                            if (llvm::isa<llvm::AllocaInst>(ret_value) || llvm::isa<llvm::GetElementPtrInst>(ret_value)) {
                                auto ret_type = func->get_return_type();
                                llvm::Type* llvm_ret_type = _context->get_llvm_type(ret_type);
                                llvm::Value* loaded = _builder->CreateLoad(llvm_ret_type, ret_value, "nrv_sret_load");
                                _builder->CreateStore(loaded, var_it->second);
                            } else {
                                _builder->CreateStore(ret_value, var_it->second);
                            }
                        }
                    } else {
                        // non-sret: store into the variable's alloca
                        _builder->CreateStore(ret_value, var_it->second);
                    }
                }
            }

            // Destroy any struct temporaries created during the expression evaluation
            emit_expression_temporaries_cleanup(return_lexeme);

            // Fall through to scope cleanup and return
            ret_value = nullptr; // don't use ret_value for the ret instruction

        } else {
        // For sret functions: if the return expression is the NRVO candidate,
        // the data is already in _sret_ptr (the variable's alloca IS _sret_ptr),
        // so we skip evaluation and store entirely.
        bool is_nrvo_return = false;
        if (_sret_ptr && _nrvo_candidate) {
            auto sym = std::dynamic_pointer_cast<symbol_expression>(expr);
            if (!sym) {
                if (auto lv = std::dynamic_pointer_cast<load_value_expression>(expr))
                    sym = std::dynamic_pointer_cast<symbol_expression>(lv->sub_expr());
            }
            if (sym && sym->is_variable_def()) {
                auto var_def = sym->get_variable_def();
                auto var_stmt = std::dynamic_pointer_cast<variable_statement>(var_def);
                if (var_stmt == _nrvo_candidate) {
                    is_nrvo_return = true;
                }
            }
            if (is_nrvo_return) transferred_var = _nrvo_candidate;
        }

        if (!is_nrvo_return) {
            // For sret functions: set _sret_destination so that if the return expression
            // is a function call returning sret, it writes directly into our _sret_ptr.
            if (_sret_ptr) {
                _sret_destination = _sret_ptr;
            }

            // Transfer local/drained storage; copy other lvalues under the ordinary copy contract.
            std::shared_ptr<expression> array_source;
            if (result_array) {
                if (auto load = std::dynamic_pointer_cast<load_value_expression>(expr)) {
                    auto candidate = load->sub_expr();
                    auto candidate_type = candidate ? candidate->get_type() : nullptr;
                    auto candidate_array = candidate_type && (type::is_reference(candidate_type) || type::is_drain(candidate_type))
                        ? std::dynamic_pointer_cast<sized_array_type>(type::canonical(type::remove_const(
                              type::canonical(candidate_type->get_subtype())))) : nullptr;
                    if (candidate_array && candidate_array->get_size() == result_array->get_size()
                        && !std::dynamic_pointer_cast<temporary_construction_expression>(candidate))
                        array_source = candidate;
                }
            }
            if (array_source) {
                _sret_destination = nullptr;
                auto source_type = array_source->get_type();
                auto operand = evaluate_expression(*array_source);
                auto source = require_place(operand, *array_source);
                auto symbol = std::dynamic_pointer_cast<symbol_expression>(array_source);
                auto local = symbol && symbol->is_variable_def()
                    ? std::dynamic_pointer_cast<variable_statement>(symbol->get_variable_def()) : nullptr;
                const bool hands_over = type::is_drain(source_type)
                    || (local && local->get_type() && !type::is_reference(local->get_type()));
                if (hands_over) {
                    _builder->CreateStore(_builder->CreateLoad(_context->get_llvm_type(result_array),
                                                               source.address, "array_result_load"), _sret_ptr);
                    _builder->CreateStore(_builder->getInt32(0), _builder->CreateStructGEP(
                        result_array->get_llvm_struct_type(), source.address, sized_array_type::FIELD_SIZE));
                } else {
                    emit_value_copy_or_move(_sret_ptr, source.address, result_array, false, return_lexeme,
                        "return", false, false, nullptr,
                        source_type->get_subtype() && type::is_const(source_type->get_subtype()));
                }
            } else {
                expr->accept(*this);
                ret_value = _value;
                _value = nullptr;

                // Reset destination (may have been consumed by a function call)
                _sret_destination = nullptr;

                if (_sret_ptr && ret_value) {
                    // For sret: store the result into the sret pointer
                    // (unless already written there by a nested sret call)
                    if (ret_value != _sret_ptr) {
                        // If ret_value is a pointer (alloca from materialized struct or local var),
                        // load the aggregate and store into sret
                        if (llvm::isa<llvm::AllocaInst>(ret_value) || llvm::isa<llvm::GetElementPtrInst>(ret_value)) {
                            auto func_model = stmt.get_block()->get_function();
                            auto ret_type = func_model->get_return_type();
                            llvm::Type* llvm_ret_type = _context->get_llvm_type(ret_type);
                            llvm::Value* loaded = _builder->CreateLoad(llvm_ret_type, ret_value, "sret_load");
                            _builder->CreateStore(loaded, _sret_ptr);
                        } else {
                            // Raw aggregate value
                            _builder->CreateStore(ret_value, _sret_ptr);
                        }
                        // Disarm the cleanup of the transferred temporary.
                        if (result_array && cancel_temporary_cleanup(ret_value))
                            _builder->CreateStore(_builder->getInt32(0), _builder->CreateStructGEP(
                                result_array->get_llvm_struct_type(), ret_value, sized_array_type::FIELD_SIZE));
                    }
                } else if (ret_value && _retval_alloca) {
                    // Non-sret: store the return value so we can load it after destructor calls
                    _builder->CreateStore(ret_value, _retval_alloca);
                }
            }
        } else {
            // Full NRVO return: after the RAUW pass in visit_function, the NRVO
            // candidate's alloca will have been replaced by _sret_ptr, so the
            // constructor already wrote directly into the caller's destination.
            // Nothing to copy here.
        }

        // Step 1: Evaluate the return expression (if any)
        // Destroy any struct temporaries created during the return expression evaluation
        if (result_array) {
            _pending_return_storage = _sret_ptr;
            _pending_return_storage_type = result_array;
        }
        if (result_array && !_expression_temporaries.empty()) {
            {
                call_argument_cleanup_scope published(*this, true);
                published.track_storage(result_array, _sret_ptr);
                emit_expression_temporaries_cleanup(return_lexeme);
            }
        } else {
            emit_expression_temporaries_cleanup(return_lexeme);
        }
        } // end else (non-named-return expression handling)
    }

    set_debug_location(return_lexeme);

    emit_early_exit_cleanup(_cleanup_vars_stack.size(), _finally_stack.size(),
                            "ret_owner", return_lexeme, transferred_var);
    if (_builder->GetInsertBlock()->getTerminator()) return;

    // Match constructor fallthrough: repair vptrs and virtual-base pointers
    // after body cleanup, but only on the successful return path.
    if (func) {
        emit_constructor_post_block(*func);
    }

    {
        auto saved_cleanups = _cleanup_lpad_stack;
        auto saved_catches = _landing_pad_stack;
        auto restore = k::make_scope_exit([&]() {
            _cleanup_lpad_stack = std::move(saved_cleanups);
            _landing_pad_stack = std::move(saved_catches);
        });
        while (!_cleanup_lpad_stack.empty()
               && _cleanup_lpad_stack.top().depth > _function_cleanup_depth)
            _cleanup_lpad_stack.pop();
        while (!_landing_pad_stack.empty()
               && _landing_pad_stack.top().depth > _function_cleanup_depth)
            _landing_pad_stack.pop();
        const auto pending_result = _sret_ptr && transferred_var
            && _dtor_flags.count(transferred_var) ? transferred_var : _pending_return_result;
        call_argument_cleanup_scope guard(*this, pending_result != nullptr || _pending_return_storage != nullptr);
        guard.track_variable(pending_result);
        guard.track_storage(_pending_return_storage_type, _pending_return_storage);
        emit_active_parameter_cleanup("ret_param");
    }

    // Step 4: For NRVO candidates: no copy needed (already in sret destination)
    // Step 5: Emit ret instruction
    // Emit the actual ret instruction
    if (_sret_ptr) {
        // sret functions always return void
        _builder->CreateRetVoid();
    } else if (named_ret_var) {
        // Named return variable (non-sret): load and return
        auto var_it = _context->_variables.find(named_ret_var);
        if (var_it != _context->_variables.end()) {
            llvm::Type* ret_type = _context->get_llvm_type(func->get_return_type());
            llvm::Value* loaded = _builder->CreateLoad(ret_type, var_it->second, "named_ret_load");
            _builder->CreateRet(loaded);
        } else {
            _builder->CreateRetVoid();
        }
    } else if (stmt.get_expression()) {
        if (_retval_alloca && ret_value) {
            // Load the stored return value (after destructors)
            llvm::Value* loaded = _builder->CreateLoad(
                _retval_alloca->getAllocatedType(), _retval_alloca, "ret_loaded");
            _builder->CreateRet(loaded);
        } else if (ret_value) {
            // No cleanup was needed, we have the value directly
            _builder->CreateRet(ret_value);
        } else {
            _builder->CreateRetVoid();
        }
    } else {
        auto cur_fn = _builder->GetInsertBlock()->getParent();
        if (cur_fn && cur_fn->getReturnType()->isPointerTy() && func && dynamic_cast<destructor*>(func.get())) {
            llvm::AllocaInst* this_alloca = nullptr;
            auto this_it = _context->_function_this_variables.find(func);
            if (this_it != _context->_function_this_variables.end()) {
                this_alloca = this_it->second;
            } else if (auto this_param = func->get_this_parameter()) {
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
                _builder->CreateRet(llvm::UndefValue::get(cur_fn->getReturnType()));
            }
        } else {
            _builder->CreateRetVoid();
        }
    }
}

//
// Break
//

void symbol_resolver::visit_break_statement(break_statement& stmt)
{
    // Nothing to resolve
}

void type_reference_resolver::visit_break_statement(break_statement& stmt)
{
    // Nothing to resolve
}

void declaration_generator::visit_break_statement(break_statement& stmt) {
    // Nothing to do here
}

/**
 * Generate LLVM IR for a break statement.
 *
 * Steps:
 *   1. Emit cleanup for all block-scoped variables between the break and the innermost loop or switch.
 *   2. Branch to the loop or switch exit block.
 *   3. Create a new unreachable basic block for any code following the break.
 */
void implementation_generator::visit_break_statement(break_statement& stmt) {
    auto break_lexeme = get_statement_debug_lexeme(stmt);
    set_debug_location(break_lexeme);

    // Emit cleanup for all scopes between the break and the loop boundary.
    // _loop_cleanup_depth.top() tells us how many cleanup scopes existed when
    // the loop was entered; anything above that is inside the loop.
    size_t loop_depth = _loop_cleanup_depth.top();
    size_t current_depth = _cleanup_vars_stack.size();

    size_t loop_finally_depth = _loop_finally_depth.top();
    size_t current_finally_depth = _finally_stack.size();
    emit_early_exit_cleanup(current_depth > loop_depth ? current_depth - loop_depth : 0,
        current_finally_depth > loop_finally_depth ? current_finally_depth - loop_finally_depth : 0,
        "break_owner", break_lexeme);
    if (_builder->GetInsertBlock()->getTerminator()) return;

    // Branch to loop exit block
    set_debug_location(break_lexeme);
    _builder->CreateBr(_loop_exit_blocks.top());

    // Create unreachable basic block for any code following the break
    llvm::Function* func = _builder->GetInsertBlock()->getParent();
    llvm::BasicBlock* after_break = llvm::BasicBlock::Create(**_context, "after-break");
    func->insert(func->end(), after_break);
    _builder->SetInsertPoint(after_break);
}

//
// Continue
//

void symbol_resolver::visit_continue_statement(continue_statement& stmt)
{
    // Nothing to resolve
}

void type_reference_resolver::visit_continue_statement(continue_statement& stmt)
{
    // Nothing to resolve
}

void declaration_generator::visit_continue_statement(continue_statement& stmt) {
    // Nothing to do here
}

/**
 * Generate LLVM IR for a continue statement.
 *
 * Steps:
 *   1. Emit cleanup for all block-scoped variables between the continue and the loop boundary.
 *   2. Branch to the loop continue block (condition for while, step for for).
 *   3. Create a new unreachable basic block for any code following the continue.
 */
void implementation_generator::visit_continue_statement(continue_statement& stmt) {
    auto continue_lexeme = get_statement_debug_lexeme(stmt);
    set_debug_location(continue_lexeme);

    // Emit cleanup for all scopes between the continue and the loop boundary.
    size_t loop_depth = _continue_cleanup_depth.top();
    size_t current_depth = _cleanup_vars_stack.size();

    size_t loop_finally_depth_cont = _continue_finally_depth.top();
    size_t current_finally_depth_cont = _finally_stack.size();
    emit_early_exit_cleanup(current_depth > loop_depth ? current_depth - loop_depth : 0,
        current_finally_depth_cont > loop_finally_depth_cont ? current_finally_depth_cont - loop_finally_depth_cont : 0,
        "continue_owner", continue_lexeme);
    if (_builder->GetInsertBlock()->getTerminator()) return;

    // Branch to loop continue block
    set_debug_location(continue_lexeme);
    _builder->CreateBr(_loop_continue_blocks.top());

    // Create unreachable basic block for any code following the continue
    llvm::Function* func = _builder->GetInsertBlock()->getParent();
    llvm::BasicBlock* after_continue = llvm::BasicBlock::Create(**_context, "after-continue");
    func->insert(func->end(), after_continue);
    _builder->SetInsertPoint(after_continue);
}

//
// Throw statement
//

void symbol_resolver::visit_throw_statement(throw_statement& stmt)
{
    if(auto expr = stmt.get_expression()) {
        expr->accept(*this);
    }
}

void type_reference_resolver::visit_throw_statement(throw_statement& stmt)
{
    if(auto expr = stmt.get_expression()) {
        _replacement_expr = nullptr;
        expr->accept(*this);
        if (_replacement_expr) {
            stmt.set_expression(_replacement_expr);
            expr = _replacement_expr;
            _replacement_expr = nullptr;
        }
    }

    // Bare 'throw;' — rethrow: validate that we are inside a catch block
    if (!stmt.get_expression()) {
        lex::opt_any_lexeme throw_lexeme;
        if (auto ast_node = stmt.get_ast_node_as<k::parse::ast::throw_statement>()) {
            throw_lexeme = lex::any_lexeme{ast_node->throw_kw};
        }

        if (_catch_clause_stack.empty()) {
            throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_RETHROW_OUTSIDE_CATCH),
                        throw_lexeme,
                        "Bare 'throw;' (rethrow) is only valid inside a catch block");
        } else {
            // Contract check: the rethrown exception type must be declared or caught
            auto& cs = _catch_clause_stack.back();
            if (cs.caught_type) {
                check_throw_contract(cs.caught_type, throw_lexeme);
            }
        }
        return;
    }

    // Validate that the thrown type derives from ::k::Throwable
    if (auto expr = stmt.get_expression()) {
        if (auto expr_type = expr->get_type()) {
            auto thrown_agg = get_exception_aggregate(expr_type);
            if (thrown_agg) {
                // Look up ::k::Throwable in the model (local or imported)
                std::shared_ptr<aggregate> throwable_class;
                // First try local namespaces
                auto root_ns = _unit.get_root_namespace();
                if (root_ns) {
                    auto k_ns = root_ns->get_child_namespace("k");
                    if (k_ns) {
                        throwable_class = k_ns->get_aggregate("Throwable");
                    }
                }
                // If not found locally, try imported aggregates (from KDI)
                if (!throwable_class) {
                    k::name thr_name(false, {"k", "Throwable"});
                    throwable_class = _unit.get_or_create_imported_aggregate(thr_name, _context);
                }
                if (throwable_class) {
                    // Thrown type must be Throwable itself or derive from it
                    if (thrown_agg != throwable_class && !thrown_agg->is_derived_from(throwable_class)) {
                        throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_THROW_NOT_EXCEPTION_TYPE),
                                    expr->first_lexeme(),
                                    "Cannot throw type '{}': only types derived from ::k::Throwable can be thrown",
                                    {thrown_agg->get_short_name()});
                    }
                }
                // If ::k::Throwable is not found (e.g. module 'k' itself), skip the check
            } else {
                // Non-struct type (primitive, pointer, owner, array, etc.) — cannot be thrown
                throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_THROW_NOT_EXCEPTION_TYPE),
                            expr->first_lexeme(),
                            "Cannot throw type '{}': only value types derived from ::k::Throwable can be thrown (throwing pointers or 'new' expressions is forbidden)",
                            {expr_type->to_string()});
            }

            // Exception contract check: verify thrown type is declared in the function's throws clause
            // or caught by an enclosing try-catch (only for checked Exception-derived types)
            check_throw_contract(expr_type, expr->first_lexeme());
        }
    }
}

void declaration_generator::visit_throw_statement(throw_statement& stmt) {
    // Nothing to do here
}

void implementation_generator::visit_throw_statement(throw_statement& stmt) {
    auto expr = stmt.get_expression();
    if (!expr) {
        set_debug_location(get_statement_debug_lexeme(stmt));

        // Bare "throw;" — rethrow the current exception via __cxa_rethrow.
        // This re-throws the exception that was started with __cxa_begin_catch.
        auto& llvm_ctx = _context->llvm_context();
        auto& mod = _context->module();
        auto* void_ty = llvm::Type::getVoidTy(llvm_ctx);
        auto* current_func = _builder->GetInsertBlock()->getParent();

        auto cxa_rethrow = mod.getOrInsertFunction("__cxa_rethrow",
            llvm::FunctionType::get(void_ty, {}, false));

        if (!_caught_exception_metadata.empty()) {
            // A pre-existing unbalanced catch can leave the ABI's active
            // exception different from the lexically enclosing catch. Never
            // publish metadata for a different thrown type.
            auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
            auto current_type_fn = mod.getOrInsertFunction("__cxa_current_exception_type",
                llvm::FunctionType::get(ptr_ty, {}, false));
            auto* current_type = _builder->CreateCall(current_type_fn, {}, "rethrow_current_type");
            auto* chain_slot = get_thrown_state_slot("__k_thrown_typeinfo_chain_addr");
            auto* type_slot = get_thrown_state_slot("__k_thrown_typeinfo_addr");
            auto* restored_bb = llvm::BasicBlock::Create(llvm_ctx, "rethrow_metadata_ready", current_func);

            for (auto it = _caught_exception_metadata.rbegin();
                 it != _caught_exception_metadata.rend(); ++it) {
                auto* saved_type = _builder->CreateLoad(ptr_ty, it->type, "caught_type");
                auto* saved_chain = _builder->CreateLoad(ptr_ty, it->chain, "caught_chain");
                auto* matches = _builder->CreateAnd(
                    _builder->CreateICmpNE(current_type, llvm::ConstantPointerNull::get(ptr_ty)),
                    _builder->CreateICmpEQ(current_type, saved_type));
                matches = _builder->CreateAnd(matches,
                    _builder->CreateICmpNE(saved_chain, llvm::ConstantPointerNull::get(ptr_ty)));
                auto* restore_bb = llvm::BasicBlock::Create(llvm_ctx, "rethrow_restore_metadata", current_func);
                auto* next_bb = llvm::BasicBlock::Create(llvm_ctx, "rethrow_check_outer_metadata", current_func);
                _builder->CreateCondBr(matches, restore_bb, next_bb);
                _builder->SetInsertPoint(restore_bb);
                _builder->CreateStore(saved_chain, chain_slot);
                _builder->CreateStore(saved_type, type_slot);
                _builder->CreateBr(restored_bb);
                _builder->SetInsertPoint(next_bb);
            }
            _builder->CreateBr(restored_bb);
            _builder->SetInsertPoint(restored_bb);
        }

        if (!_landing_pad_stack.empty()) {
            // Inside a try-catch: use invoke so the rethrown exception unwinds to the landing pad
            // Determine unwind destination using same priority logic
            llvm::BasicBlock* rethrow_dest = nullptr;
            {
                unsigned cleanup_depth = _cleanup_lpad_stack.empty() ? 0 : _cleanup_lpad_stack.top().depth;
                unsigned catch_depth = _landing_pad_stack.empty() ? 0 : _landing_pad_stack.top().depth;
                if (cleanup_depth > catch_depth) {
                    rethrow_dest = _cleanup_lpad_stack.top().lpad_bb;
                } else {
                    rethrow_dest = _landing_pad_stack.top().lpad_bb;
                }
            }
            auto* after_rethrow = llvm::BasicBlock::Create(llvm_ctx, "after_rethrow", current_func);
            auto* invoke_inst = _builder->CreateInvoke(
                cxa_rethrow, after_rethrow, rethrow_dest, {});
            invoke_inst->setDoesNotReturn();
            _builder->SetInsertPoint(after_rethrow);
            _builder->CreateUnreachable();
            // Create continuation block for any code after throw (unreachable in practice)
            auto* cont_bb = llvm::BasicBlock::Create(llvm_ctx, "post_rethrow", current_func);
            _builder->SetInsertPoint(cont_bb);
        } else if (!_cleanup_lpad_stack.empty()) {
            // Not inside try-catch but has cleanup obligations: use invoke to cleanup lpad
            auto* after_rethrow = llvm::BasicBlock::Create(llvm_ctx, "after_rethrow", current_func);
            auto* invoke_inst = _builder->CreateInvoke(
                cxa_rethrow, after_rethrow, _cleanup_lpad_stack.top().lpad_bb, {});
            invoke_inst->setDoesNotReturn();
            _builder->SetInsertPoint(after_rethrow);
            _builder->CreateUnreachable();
            auto* cont_bb = llvm::BasicBlock::Create(llvm_ctx, "post_rethrow", current_func);
            _builder->SetInsertPoint(cont_bb);
        } else {
            // Not inside a try-catch: plain call (unwinds past this frame)
            auto* call = _builder->CreateCall(cxa_rethrow, {});
            call->setDoesNotReturn();
            _builder->CreateUnreachable();
            auto* after_rethrow = llvm::BasicBlock::Create(llvm_ctx, "after_rethrow", current_func);
            _builder->SetInsertPoint(after_rethrow);
        }
        return;
    }

    // Evaluate the throw expression
    _value = nullptr;
    expr->accept(*this);
    llvm::Value* throw_val = _value;
    _value = nullptr;

    set_debug_location(get_statement_debug_lexeme(stmt));

    if (!throw_val) {
        // Fallback: trap if expression evaluation failed
        _builder->CreateIntrinsic(llvm::Intrinsic::trap, llvm::ArrayRef<llvm::Type*>{}, {});
        _builder->CreateUnreachable();
        auto* func = _builder->GetInsertBlock()->getParent();
        auto* after_throw = llvm::BasicBlock::Create(_context->llvm_context(), "after_throw", func);
        _builder->SetInsertPoint(after_throw);
        return;
    }

    auto& llvm_ctx = _context->llvm_context();
    auto& mod = _context->module();
    auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
    auto* i64_ty = llvm::Type::getInt64Ty(llvm_ctx);
    auto* void_ty = llvm::Type::getVoidTy(llvm_ctx);

    // Determine the exception object's type and size
    // Peel reference/const wrappers: temporary_construction_expression sets the
    // expression type as reference_type<struct_type>, but the actual object is
    // the struct itself. We need the struct size, not the pointer size.
    auto expr_type = expr->get_type();
    auto obj_type = expr_type;
    while (obj_type && obj_type->get_subtype() &&
           (type::is_reference(obj_type) || type::is_const(obj_type))) {
        obj_type = obj_type->get_subtype();
    }
    llvm::Type* llvm_exc_type = _context->get_llvm_type(obj_type);
    uint64_t exc_size = mod.getDataLayout().getTypeAllocSize(llvm_exc_type);

    // A throw never reaches the full-expression boundary, so the operand temporaries must be
    // destroyed here, before the exception is allocated and published (an operand destructor
    // may throw: nothing is then leaked and the active exception state is untouched). The
    // thrown prvalue's own temporary is detached and kept protected until it is moved into
    // the exception object: if an operand destructor throws, the unwinding destroys it.
    std::optional<expression_temporary_cleanup> thrown_source;
    for (auto it = _expression_temporaries.rbegin(); it != _expression_temporaries.rend(); ++it) {
        if (it->alloca == throw_val) {
            thrown_source = *it;
            _expression_temporaries.erase(std::next(it).base());
            break;
        }
    }

    llvm::Value* exc_mem = nullptr;
    {
        call_argument_cleanup_scope source_guard(*this, thrown_source.has_value());
        llvm::AllocaInst* source_live = thrown_source ? source_guard.track_temporary(*thrown_source) : nullptr;
        emit_expression_temporaries_cleanup(get_statement_debug_lexeme(stmt));

        // 1. __cxa_allocate_exception(size_t) -> void*
        auto cxa_alloc = mod.getOrInsertFunction("__cxa_allocate_exception",
            llvm::FunctionType::get(ptr_ty, {i64_ty}, false));
        exc_mem = _builder->CreateCall(cxa_alloc,
            {llvm::ConstantInt::get(i64_ty, exc_size)}, "exc_mem");

        // 2. Copy the exception value into the allocated memory
        if (llvm_exc_type->isAggregateType()) {
            // For struct types, use memcpy
            // If throw_val is a pointer/alloca, load from it; if it's a value, store then copy
            if (throw_val->getType()->isPointerTy()) {
                // Source is a pointer — memcpy from it
                _builder->CreateMemCpy(exc_mem, llvm::MaybeAlign(1),
                                       throw_val, llvm::MaybeAlign(1), exc_size);
            } else {
                // Have an aggregate value — store to temporary, then memcpy
                auto* tmp = _builder->CreateAlloca(llvm_exc_type, nullptr, "exc_tmp");
                _builder->CreateStore(throw_val, tmp);
                _builder->CreateMemCpy(exc_mem, llvm::MaybeAlign(1),
                                       tmp, llvm::MaybeAlign(1), exc_size);
            }
        } else {
            // For primitive types, store directly
            _builder->CreateStore(throw_val, exc_mem);
        }

        // The exception object took over the thrown prvalue: its temporary must not be destroyed.
        if (source_live) _builder->CreateStore(_builder->getFalse(), source_live);
    }

    // 3. Build or retrieve the typeinfo global for this exception type.
    //    We use a simple Itanium ABI compatible typeinfo: an external global
    //    named _KTI<mangled_type> that serves as the type identifier.
    //    For matching in the catch clause, both throw and catch must use the
    //    same global — pointer equality is all that matters.
    //    Peel reference/const wrappers to get the inner struct type.
    auto inner_type = obj_type;
    while (inner_type && inner_type->get_subtype() &&
           (type::is_reference(inner_type) || type::is_const(inner_type))) {
        inner_type = inner_type->get_subtype();
    }
    std::string typeinfo_name;
    std::shared_ptr<aggregate> thrown_agg;
    if (auto st = std::dynamic_pointer_cast<struct_type>(inner_type)) {
        if (auto agg = st->get_struct()) {
            typeinfo_name = mangler::mangle_rtti(agg->get_name());
            thrown_agg = agg;
        } else {
            typeinfo_name = "_KTI_" + st->name();
        }
    } else {
        typeinfo_name = "_KTI_" + (inner_type ? inner_type->to_string() : expr_type->to_string());
    }
    auto* typeinfo_gv = get_or_declare_typeinfo_global(
        mod, typeinfo_name, has_external_rtti_definition(thrown_agg),
        is_annotation_aggregate(thrown_agg));

    // 4. Build the typeinfo chain: [{ti, offset}, {ti, offset}, ..., {null, 0}]
    //    This supports polymorphic catch (catching by base class).
    //    Each entry contains the typeinfo pointer and the byte offset of the corresponding
    //    base sub-object within the thrown object's memory layout.
    //    Store the chain in a module-level constant array, then store its pointer
    //    in the thread-local exception-dispatch slot.
    auto* i32_type = llvm::Type::getInt32Ty(llvm_ctx);
    auto* chain_entry_ty = llvm::StructType::get(llvm_ctx, {ptr_ty, i32_type});

    struct chain_entry_data {
        llvm::Constant* ti;
        uint32_t offset;
    };
    std::vector<chain_entry_data> chain_data;
    chain_data.push_back({typeinfo_gv, 0}); // Self — offset 0

    const auto& data_layout = mod.getDataLayout();
    auto layout_error = [&](const aggregate& owner, const std::string& field) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_EXCEPTION_LAYOUT),
            get_statement_debug_lexeme(stmt),
            "Internal error: cannot determine exception layout for '{}' (field/base '{}')",
            {owner.get_fq_name(), field});
    };
    auto require_field_offset = [&](const aggregate& owner, const std::string& field,
                                    bool pointer_field = false) -> uint64_t {
        llvm::Type* field_type = nullptr;
        auto offset = aggregate_field_offset(owner, field, data_layout, &field_type);
        if (!offset || !field_type
            || (pointer_field ? !field_type->isPointerTy() : !field_type->isStructTy())) {
            layout_error(owner, field);
        }
        return *offset;
    };
    auto checked_offset = [&](const aggregate& owner, uint64_t outer,
                              uint64_t inner) -> uint32_t {
        constexpr uint64_t max_offset = std::numeric_limits<int32_t>::max();
        if (outer > max_offset || inner > max_offset - outer) {
            layout_error(owner, "exception chain offset exceeds i32");
        }
        return static_cast<uint32_t>(outer + inner);
    };

    if (thrown_agg) {
        struct virtual_pointer {
            std::string target_rtti;
            uint32_t offset;
        };
        std::vector<virtual_pointer> virtual_pointers;
        std::set<const aggregate*> visited;
        std::vector<std::shared_ptr<aggregate>> semantic_bases;
        std::function<void(const std::shared_ptr<aggregate>&)> validate_bases;
        validate_bases = [&](const std::shared_ptr<aggregate>& owner) {
            if (!visited.insert(owner.get()).second) return;
            for (const auto& bs : owner->get_bases()) {
                if (!bs.base) layout_error(*owner, bs.raw_name);
                semantic_bases.push_back(bs.base);
                validate_bases(bs.base);
            }
        };
        validate_bases(thrown_agg);

        std::function<void(const std::shared_ptr<aggregate>&, uint32_t,
                           const std::set<std::string>&)> add_subobjects;
        add_subobjects = [&](const std::shared_ptr<aggregate>& owner, uint32_t offset,
                             const std::set<std::string>& ancestor_collectors) {
            auto* ti = get_or_declare_typeinfo_global(
                mod, mangler::mangle_rtti(owner->get_name()), has_external_rtti_definition(owner),
                is_annotation_aggregate(owner));
            if (std::none_of(chain_data.begin(), chain_data.end(), [&](const auto& entry) {
                return entry.ti == ti && entry.offset == offset;
            })) {
                chain_data.push_back({ti, offset});
            }

            auto owner_type = owner->get_struct_type();
            if (!owner_type) layout_error(*owner, "aggregate type");
            auto collectors = ancestor_collectors;
            std::vector<std::shared_ptr<aggregate>> local_collectors;
            for (const auto& vbase : owner->get_all_virtual_base_structs()) {
                const auto identity = mangler::mangle_rtti(vbase->get_name());
                const auto field = "__vbase_" + vbase->get_short_name() + "__";
                if (!ancestor_collectors.count(identity) && owner_type->has_member(field)) {
                    collectors.insert(identity);
                    local_collectors.push_back(vbase);
                }
            }
            for (const auto& bs : owner->get_bases()) {
                const auto identity = mangler::mangle_rtti(bs.base->get_name());
                if (bs.is_virtual) {
                    auto pointer_field = "__vbptr_" + bs.sanitised_name() + "__";
                    if (!owner_type->has_member(pointer_field)) {
                        pointer_field = "__vbptr_" + bs.base->get_short_name() + "__";
                    }
                    if (owner_type->has_member(pointer_field)) {
                        virtual_pointers.push_back({identity, checked_offset(*owner, offset,
                            require_field_offset(*owner, pointer_field, true))});
                    }
                }
                if (collectors.count(identity)) continue;
                const auto field = "__base_" + bs.sanitised_name() + "__";
                // A virtual edge is only a vbptr unless this layout retains inline
                // storage. Enclosing collectors replace all nested/stale copies.
                if (bs.is_virtual && !owner_type->has_member(field)) continue;
                auto base_offset = checked_offset(*owner, offset,
                    require_field_offset(*owner, field));
                add_subobjects(bs.base, base_offset, collectors);
            }
            for (const auto& vbase : local_collectors) {
                auto base_offset = checked_offset(*owner, offset, require_field_offset(
                    *owner, "__vbase_" + vbase->get_short_name() + "__"));
                add_subobjects(vbase, base_offset, collectors);
            }
        };
        add_subobjects(thrown_agg, 0, {});
        for (const auto& base : semantic_bases) {
            const auto identity = mangler::mangle_rtti(base->get_name());
            if (std::none_of(chain_data.begin(), chain_data.end(), [&](const auto& entry) {
                return entry.ti->getName() == identity;
            })) {
                layout_error(*thrown_agg, base->get_fq_name());
            }
        }
        // memcpy preserves source addresses in vbptrs. Rebind each live slot
        // to the corresponding collector in the allocated exception object.
        for (const auto& pointer : virtual_pointers) {
            std::optional<uint32_t> target_offset;
            for (const auto& entry : chain_data) {
                if (entry.ti->getName() != pointer.target_rtti) continue;
                if (target_offset && *target_offset != entry.offset) {
                    layout_error(*thrown_agg, pointer.target_rtti);
                }
                target_offset = entry.offset;
            }
            if (!target_offset) layout_error(*thrown_agg, pointer.target_rtti);
            auto* slot = _builder->CreateConstGEP1_64(
                llvm::Type::getInt8Ty(llvm_ctx), exc_mem, pointer.offset, "exception_vbptr");
            auto* target = _builder->CreateConstGEP1_64(
                llvm::Type::getInt8Ty(llvm_ctx), exc_mem, *target_offset, "exception_vbase");
            _builder->CreateStore(target, slot);
        }
    }

    // Build the LLVM constant array from chain_data
    std::vector<llvm::Constant*> chain_entries;
    for (auto& entry : chain_data) {
        chain_entries.push_back(llvm::ConstantStruct::get(chain_entry_ty,
            {entry.ti, llvm::ConstantInt::get(i32_type, entry.offset)}));
    }
    // Null terminator
    chain_entries.push_back(llvm::ConstantStruct::get(chain_entry_ty,
        {llvm::ConstantPointerNull::get(ptr_ty), llvm::ConstantInt::get(i32_type, 0)}));

    // Create a constant array for the chain
    auto* chain_arr_ty = llvm::ArrayType::get(chain_entry_ty, chain_entries.size());
    auto* chain_initializer = llvm::ConstantArray::get(chain_arr_ty, chain_entries);
    std::string chain_global_name = typeinfo_name + "_chain";
    auto* chain_arr_gv = mod.getNamedGlobal(chain_global_name);
    if (!chain_arr_gv) {
        chain_arr_gv = new llvm::GlobalVariable(
            mod, chain_arr_ty, /*isConstant=*/true,
            llvm::GlobalValue::LinkOnceODRLinkage,
            chain_initializer,
            chain_global_name);
    }

    // 5. Store the chain pointer in the calling thread's exception-dispatch slot.
    //    The slot holds a pointer to the null-terminated typeinfo array of the
    //    exception currently being thrown by this thread.
    auto* ti_chain_global = get_thrown_state_slot("__k_thrown_typeinfo_chain_addr");
    _builder->CreateStore(chain_arr_gv, ti_chain_global);

    // Also store the primary typeinfo for backward compatibility
    auto* ti_global = get_thrown_state_slot("__k_thrown_typeinfo_addr");
    _builder->CreateStore(typeinfo_gv, ti_global);

    // 5. Exception chaining: if the thrown type derives from Throwable,
    //    retain the currently active exception (the cause) and register
    //    a destructor to release it when the outer exception is freed.
    auto* current_func = _builder->GetInsertBlock()->getParent();
    llvm::Value* dtor_fn_val = llvm::ConstantPointerNull::get(ptr_ty);

    if (thrown_agg && llvm_exc_type->isAggregateType()) {
        // Find the Throwable aggregate (local or imported)
        std::shared_ptr<aggregate> throwable_class;
        auto root_ns = _unit.get_root_namespace();
        if (root_ns) {
            auto k_ns = root_ns->get_short_name() == "k"
                ? root_ns : root_ns->get_child_namespace("k");
            if (k_ns) {
                throwable_class = k_ns->get_aggregate("Throwable");
            }
        }
        if (!throwable_class) {
            k::name thr_name(false, {"k", "Throwable"});
            throwable_class = _unit.get_or_create_imported_aggregate(thr_name, _context);
        }

        if (throwable_class &&
            (thrown_agg == throwable_class || thrown_agg->is_derived_from(throwable_class))) {
            // Find the byte offset of Throwable within the thrown type (from chain_data)
            std::string throwable_rtti = mangler::mangle_rtti(throwable_class->get_name());
            std::optional<uint32_t> throwable_offset;
            for (auto& entry : chain_data) {
                if (entry.ti->getName() == throwable_rtti) {
                    throwable_offset = entry.offset;
                    break;
                }
            }
            if (!throwable_offset) layout_error(*thrown_agg, throwable_rtti);

            // Find the _cause and _cause_handle field offsets within Throwable's LLVM struct
            uint64_t total_cause_offset = checked_offset(*throwable_class, *throwable_offset,
                require_field_offset(*throwable_class, "_cause", true));
            uint64_t total_handle_offset = checked_offset(*throwable_class, *throwable_offset,
                require_field_offset(*throwable_class, "_cause_handle", true));

            // After memcpy: load _cause from exc_mem. If non-null, retain the
            // currently active exception via __k_exception_retain_current() and
            // store the returned raw handle into _cause_handle.
            auto* cause_gep = _builder->CreateConstGEP1_64(
                llvm::Type::getInt8Ty(llvm_ctx), exc_mem, total_cause_offset, "cause_ptr");
            auto* cause_val = _builder->CreateLoad(ptr_ty, cause_gep, "cause_val");
            auto* is_null = _builder->CreateICmpEQ(cause_val,
                llvm::ConstantPointerNull::get(ptr_ty), "cause_is_null");

            auto* retain_bb = llvm::BasicBlock::Create(
                llvm_ctx, "retain_cause", current_func);
            auto* done_bb = llvm::BasicBlock::Create(
                llvm_ctx, "cause_retain_done", current_func);
            _builder->CreateCondBr(is_null, done_bb, retain_bb);

            _builder->SetInsertPoint(retain_bb);
            // __k_exception_retain_current() calls std::current_exception(),
            // increments refcount, and returns the raw thrown object pointer.
            auto k_retain = mod.getOrInsertFunction(
                "__k_exception_retain_current",
                llvm::FunctionType::get(ptr_ty, {}, false));
            auto* raw_handle = _builder->CreateCall(k_retain, {}, "raw_cause_handle");
            auto* handle_gep = _builder->CreateConstGEP1_64(
                llvm::Type::getInt8Ty(llvm_ctx), exc_mem, total_handle_offset, "handle_ptr");
            _builder->CreateStore(raw_handle, handle_gep);
            _builder->CreateBr(done_bb);

            _builder->SetInsertPoint(done_bb);

            // Get or create the destructor function for this exception type.
            // It releases the retained cause handle when the exception is freed.
            std::string dtor_name = "__k_exc_dtor_" + typeinfo_name;
            auto* dtor_func = mod.getFunction(dtor_name);
            if (!dtor_func) {
                auto* dtor_type = llvm::FunctionType::get(void_ty, {ptr_ty}, false);
                dtor_func = llvm::Function::Create(dtor_type,
                    llvm::GlobalValue::LinkOnceODRLinkage, dtor_name, mod);
                auto* entry_bb = llvm::BasicBlock::Create(
                    llvm_ctx, "entry", dtor_func);
                llvm::IRBuilder<> dtor_builder(entry_bb);
                auto* exc_arg = dtor_func->getArg(0);
                auto* d_handle_gep = dtor_builder.CreateConstGEP1_64(
                    llvm::Type::getInt8Ty(llvm_ctx), exc_arg,
                    total_handle_offset, "handle_ptr");
                auto* d_handle = dtor_builder.CreateLoad(
                    ptr_ty, d_handle_gep, "cause_handle");
                auto* d_is_null = dtor_builder.CreateICmpEQ(d_handle,
                    llvm::ConstantPointerNull::get(ptr_ty), "is_null");
                auto* d_dec_bb = llvm::BasicBlock::Create(
                    llvm_ctx, "release_cause", dtor_func);
                auto* d_done_bb = llvm::BasicBlock::Create(
                    llvm_ctx, "done", dtor_func);
                dtor_builder.CreateCondBr(d_is_null, d_done_bb, d_dec_bb);

                dtor_builder.SetInsertPoint(d_dec_bb);
                auto k_release = mod.getOrInsertFunction(
                    "__k_exception_release",
                    llvm::FunctionType::get(void_ty, {ptr_ty}, false));
                dtor_builder.CreateCall(k_release, {d_handle});
                dtor_builder.CreateBr(d_done_bb);

                dtor_builder.SetInsertPoint(d_done_bb);
                dtor_builder.CreateRetVoid();
            }
            dtor_fn_val = dtor_func;
        }
    }

    // 6. __cxa_throw(void* thrown_exception, void* tinfo, void (*dest)(void*))
    auto cxa_throw = mod.getOrInsertFunction("__cxa_throw",
        llvm::FunctionType::get(void_ty, {ptr_ty, ptr_ty, ptr_ty}, false));

    // Determine unwind destination (same priority logic as create_call_or_invoke)
    llvm::BasicBlock* throw_unwind_dest = nullptr;
    {
        unsigned cleanup_depth = _cleanup_lpad_stack.empty() ? 0 : _cleanup_lpad_stack.top().depth;
        unsigned catch_depth = _landing_pad_stack.empty() ? 0 : _landing_pad_stack.top().depth;
        if (cleanup_depth > catch_depth) {
            throw_unwind_dest = _cleanup_lpad_stack.top().lpad_bb;
        } else if (catch_depth > 0) {
            throw_unwind_dest = _landing_pad_stack.top().lpad_bb;
        }
    }

    if (throw_unwind_dest) {
        // Use invoke so exception unwinds to the appropriate landing pad
        auto* after_throw = llvm::BasicBlock::Create(llvm_ctx, "after_throw", current_func);
        auto* invoke_inst = _builder->CreateInvoke(
            cxa_throw, after_throw, throw_unwind_dest,
            {exc_mem, typeinfo_gv, dtor_fn_val});
        invoke_inst->setDoesNotReturn();
        // after_throw is unreachable but needed for LLVM well-formedness
        _builder->SetInsertPoint(after_throw);
        _builder->CreateUnreachable();
        // Create a continuation block for any code after the throw statement
        auto* cont_bb = llvm::BasicBlock::Create(llvm_ctx, "post_throw", current_func);
        _builder->SetInsertPoint(cont_bb);
    } else {
        // No landing pad context: plain call (exception unwinds past this frame)
        auto* call = _builder->CreateCall(cxa_throw,
            {exc_mem, typeinfo_gv, dtor_fn_val});
        call->setDoesNotReturn();
        _builder->CreateUnreachable();
        // Create a new basic block for any code following the throw (unreachable)
        auto* after_throw = llvm::BasicBlock::Create(llvm_ctx, "after_throw", current_func);
        _builder->SetInsertPoint(after_throw);
    }
}

//
// Try-catch statement
//

void symbol_resolver::visit_try_catch_statement(try_catch_statement& stmt)
{
    if(auto body = stmt.get_try_body()) {
        body->accept(*this);
    }
    for(auto& clause : stmt.get_catch_clauses()) {
        if(auto var = clause->get_exception_var()) {
            var->accept(*this);
        }
        if(auto body = clause->get_body()) {
            body->accept(*this);
        }
    }
    if(auto body = stmt.get_finally_body()) {
        body->accept(*this);
    }
}

void type_reference_resolver::visit_try_catch_statement(try_catch_statement& stmt)
{
    // Collect the caught types from catch clauses BEFORE visiting the try body,
    // so that throw/call checks inside the body can see them.
    try_catch_scope scope;
    for(auto& clause : stmt.get_catch_clauses()) {
        if(auto var = clause->get_exception_var()) {
            // Only resolve the type — skip full variable init validation
            // (catch variables are bound by the runtime, not user init expressions)
            lex::opt_any_lexeme var_lexeme;
            if (auto ast_vd = var->get_ast_variable_decl()) {
                var_lexeme = lex::any_lexeme{ast_vd->name};
            }
            resolve_variable_type(*var, var_lexeme);
            if (auto vt = var->get_type()) {
                scope.caught_types.push_back(vt);
            }
        }
    }
    _try_catch_stack.push_back(std::move(scope));

    // Visit the try body (throw/call checks will consult the stack)
    if(auto body = stmt.get_try_body()) {
        body->accept(*this);
    }

    _try_catch_stack.pop_back();

    // Visit catch clauses (which validates parameter types and visits catch bodies)
    for(auto& clause : stmt.get_catch_clauses()) {
        clause->accept(*this);
    }

    // Visit finally body
    if(auto body = stmt.get_finally_body()) {
        body->accept(*this);
    }
}

void declaration_generator::visit_try_catch_statement(try_catch_statement& stmt) {
    // Nothing to do here
}

void implementation_generator::visit_try_catch_statement(try_catch_statement& stmt) {
    auto& llvm_ctx = _context->llvm_context();
    auto& mod = _context->module();
    auto* func = _builder->GetInsertBlock()->getParent();
    auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
    auto* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);

    auto try_lexeme = get_statement_debug_lexeme(stmt);
    set_debug_location(try_lexeme);

    // Set the personality function for C++ exception handling
    if (!func->hasPersonalityFn()) {
        auto personality = mod.getOrInsertFunction("__gxx_personality_v0",
            llvm::FunctionType::get(i32_ty, true));
        func->setPersonalityFn(llvm::cast<llvm::Constant>(personality.getCallee()));
    }

    // Create basic blocks
    auto* try_bb = llvm::BasicBlock::Create(llvm_ctx, "try", func);
    auto* lpad_bb = llvm::BasicBlock::Create(llvm_ctx, "lpad", func);
    auto* dispatch_bb = llvm::BasicBlock::Create(llvm_ctx, "exc_dispatch", func);
    auto* end_bb = llvm::BasicBlock::Create(llvm_ctx, "try_end", func);

    // Create catch handler blocks
    const auto& clauses = stmt.get_catch_clauses();
    std::vector<llvm::BasicBlock*> catch_bbs;
    for (size_t i = 0; i < clauses.size(); ++i) {
        catch_bbs.push_back(llvm::BasicBlock::Create(llvm_ctx,
            "catch_" + std::to_string(i), func));
    }
    auto* catch_fallthrough_bb = llvm::BasicBlock::Create(llvm_ctx, "catch_unmatched", func);

    // Create an alloca to store the exception pointer (accessible from dispatch_bb
    // whether we arrive from lpad_bb or from an inner catch fallthrough).
    auto* entry_bb = &func->getEntryBlock();
    llvm::IRBuilder<> alloca_builder(entry_bb, entry_bb->begin());
    auto* exc_ptr_alloca = alloca_builder.CreateAlloca(ptr_ty, nullptr, "exc_ptr_slot");
    auto* exc_sel_alloca = alloca_builder.CreateAlloca(i32_ty, nullptr, "exc_sel_slot");

    // Create an alloca to hold the matched base offset (written by dispatch, read by catch handler).
    auto* offset_alloca = alloca_builder.CreateAlloca(i32_ty, nullptr, "catch_offset_slot");

    // Branch to try body
    set_debug_location(try_lexeme);
    _builder->CreateBr(try_bb);
    _builder->SetInsertPoint(try_bb);

    // Save the outer context (if any) for nested unwinding
    std::optional<eh_landing_context> outer_ctx;
    if (!_landing_pad_stack.empty()) outer_ctx = _landing_pad_stack.top();
    const bool has_handler = !clauses.empty() || (outer_ctx && outer_ctx->has_handler);
    const unsigned outer_lpad_depth = _lpad_depth_counter;
    const size_t outer_cleanup_scope_depth = _cleanup_vars_stack.size();

    // Push landing pad context so function calls within the try body use invoke
    _landing_pad_stack.push(
        {lpad_bb, dispatch_bb, exc_ptr_alloca, exc_sel_alloca, ++_lpad_depth_counter, has_handler});

    // Helper lambda: emit the finally body at the current insert point (inlined copy).
    auto finally_body = stmt.get_finally_body();
    auto emit_finally = [&]() {
        if (finally_body) {
            finally_body->accept(*this);
        }
    };

    // Push finally context so return/break/continue inside the try body emit the finally block
    if (finally_body) {
        _finally_stack.push({finally_body, false, try_lexeme,
                             outer_cleanup_scope_depth, outer_lpad_depth});
    }

    // Generate the try body
    if (auto body = stmt.get_try_body()) {
        body->accept(*this);
    }

    // Pop finally context for the try body
    if (finally_body) {
        _finally_stack.pop();
    }

    // Pop landing pad
    _landing_pad_stack.pop();

    // If we reach end of try body normally, emit finally then branch to end
    if (!_builder->GetInsertBlock()->getTerminator()) {
        set_debug_location(try_lexeme);
        emit_finally();
        if (!_builder->GetInsertBlock()->getTerminator()) {
            _builder->CreateBr(end_bb);
        }
    }

    // Landing pad block — entered when an exception is thrown
    _builder->SetInsertPoint(lpad_bb);

    // Build the list of typeinfo globals for each catch clause
    std::vector<llvm::Constant*> typeinfos;
    for (auto& clause : clauses) {
        auto var = clause->get_exception_var();
        if (!var) {
            typeinfos.push_back(nullptr);
            continue;
        }
        auto var_type = var->get_type();
        // Peel addresser wrappers to get the underlying struct type
        auto inner_type = var_type;
        while (inner_type && inner_type->get_subtype() &&
               (type::is_pointer(inner_type) || type::is_reference(inner_type) ||
                type::is_owner(inner_type) || type::is_link(inner_type) ||
                type::is_view(inner_type) || type::is_drain(inner_type) ||
                type::is_const(inner_type))) {
            inner_type = inner_type->get_subtype();
        }

        std::string typeinfo_name;
        bool typeinfo_is_external = false;
        bool is_annotation_rtti = false;
        if (auto st = std::dynamic_pointer_cast<struct_type>(inner_type)) {
            if (auto agg = st->get_struct()) {
                typeinfo_name = mangler::mangle_rtti(agg->get_name());
                typeinfo_is_external = has_external_rtti_definition(agg);
                is_annotation_rtti = is_annotation_aggregate(agg);
            } else {
                typeinfo_name = "_KTI_" + st->name();
            }
        } else {
            typeinfo_name = "_KTI_" + (inner_type ? inner_type->to_string() : "unknown");
        }

        auto* ti_gv = get_or_declare_typeinfo_global(
            mod, typeinfo_name, typeinfo_is_external, is_annotation_rtti);
        typeinfos.push_back(ti_gv);
    }

    // A try-finally with no enclosing handler is a cleanup, not a handler:
    // marking it catch-all would stop the personality's search in this frame.
    auto* lpad_type = llvm::StructType::get(llvm_ctx, {ptr_ty, i32_ty});
    auto* lpad = _builder->CreateLandingPad(lpad_type, has_handler ? 1 : 0, "lpad_val");
    if (has_handler) {
        lpad->addClause(llvm::ConstantPointerNull::get(ptr_ty));
    } else {
        lpad->setCleanup(true);
    }

    // Extract exception pointer and selector, store to shared allocas
    auto* exc_ptr_from_lpad = _builder->CreateExtractValue(lpad, 0, "exc_ptr");
    auto* exc_sel_from_lpad = _builder->CreateExtractValue(lpad, 1, "exc_sel");
    _builder->CreateStore(exc_ptr_from_lpad, exc_ptr_alloca);
    _builder->CreateStore(exc_sel_from_lpad, exc_sel_alloca);
    _builder->CreateBr(dispatch_bb);

    // Dispatch block — compare thrown typeinfo against catch clause typeinfos.
    // This block can be reached from lpad_bb (normal unwinding) or from an inner
    // catch fallthrough (nested try-catch propagation).
    _builder->SetInsertPoint(dispatch_bb);

    // Read the typeinfo chain of the thrown exception from the global variable.
    // The chain is a null-terminated array of typeinfo pointers [self, base1, ..., null].
    auto* ti_chain_global = get_thrown_state_slot("__k_thrown_typeinfo_chain_addr");
    auto* thrown_chain_ptr = _builder->CreateLoad(ptr_ty, ti_chain_global, "thrown_chain");

    // Initialize the offset alloca to 0
    _builder->CreateStore(llvm::ConstantInt::get(i32_ty, 0), offset_alloca);

    // The chain entry struct type: { ptr typeinfo, i32 offset }
    auto* chain_entry_struct_ty = llvm::StructType::get(llvm_ctx, {ptr_ty, i32_ty});

    // Dispatch: for each catch clause, iterate the thrown type's chain and check
    // if the catch clause's typeinfo matches any entry (supports base class catching).
    if (clauses.empty()) {
        // No catch clauses (try-finally only): go directly to fallthrough
        _builder->CreateBr(catch_fallthrough_bb);
    }
    for (size_t i = 0; i < clauses.size(); ++i) {
        if (!typeinfos[i]) {
            // Catch-all (no typeinfo): always matches, offset 0
            _builder->CreateStore(llvm::ConstantInt::get(i32_ty, 0), offset_alloca);
            _builder->CreateBr(catch_bbs[i]);
            break;
        }

        // Generate a loop that walks the typeinfo chain:
        //   for (entry* p = chain; p->ti != null; p++) { if (p->ti == catch_ti) { offset = p->offset; goto catch; } }
        auto* prev_bb = _builder->GetInsertBlock();
        auto* loop_bb = llvm::BasicBlock::Create(llvm_ctx,
            "catch_check_loop_" + std::to_string(i), func);
        auto* match_bb = catch_bbs[i];
        auto* no_match_bb = (i == clauses.size() - 1)
            ? catch_fallthrough_bb
            : llvm::BasicBlock::Create(llvm_ctx, "catch_test_" + std::to_string(i+1), func);

        _builder->CreateBr(loop_bb);
        _builder->SetInsertPoint(loop_bb);

        // PHI node for the current entry pointer in the chain
        auto* phi_ptr = _builder->CreatePHI(ptr_ty, 2, "chain_ptr_" + std::to_string(i));
        phi_ptr->addIncoming(thrown_chain_ptr, prev_bb);

        // Load the typeinfo field (index 0) of the current entry
        auto* ti_field_ptr = _builder->CreateStructGEP(chain_entry_struct_ty, phi_ptr, 0, "entry_ti_ptr");
        auto* entry_ti = _builder->CreateLoad(ptr_ty, ti_field_ptr, "chain_entry_ti");

        // Check if null (end of chain → no match)
        auto* is_null = _builder->CreateICmpEQ(entry_ti,
            llvm::ConstantPointerNull::get(ptr_ty), "chain_end");
        auto* check_match_bb = llvm::BasicBlock::Create(llvm_ctx,
            "catch_cmp_" + std::to_string(i), func);
        _builder->CreateCondBr(is_null, no_match_bb, check_match_bb);

        // Compare with catch typeinfo
        _builder->SetInsertPoint(check_match_bb);
        auto* match = _builder->CreateICmpEQ(entry_ti, typeinfos[i],
            "catch_match_" + std::to_string(i));
        auto* next_iter_bb = llvm::BasicBlock::Create(llvm_ctx,
            "catch_next_" + std::to_string(i), func);

        // On match: store the offset and branch to catch handler
        auto* store_offset_bb = llvm::BasicBlock::Create(llvm_ctx,
            "catch_store_offset_" + std::to_string(i), func);
        _builder->CreateCondBr(match, store_offset_bb, next_iter_bb);

        _builder->SetInsertPoint(store_offset_bb);
        auto* offset_field_ptr = _builder->CreateStructGEP(chain_entry_struct_ty, phi_ptr, 1, "entry_offset_ptr");
        auto* offset_val = _builder->CreateLoad(i32_ty, offset_field_ptr, "entry_offset");
        _builder->CreateStore(offset_val, offset_alloca);
        _builder->CreateBr(match_bb);

        // Advance pointer to next entry and loop
        _builder->SetInsertPoint(next_iter_bb);
        auto* next_ptr = _builder->CreateGEP(chain_entry_struct_ty, phi_ptr,
            {llvm::ConstantInt::get(i32_ty, 1)}, "chain_next");
        phi_ptr->addIncoming(next_ptr, next_iter_bb);
        _builder->CreateBr(loop_bb);

        // Continue from no_match_bb for the next clause
        if (i < clauses.size() - 1) {
            _builder->SetInsertPoint(no_match_bb);
        }
    }

    // Generate catch handler bodies
    // Declare __cxa_begin_catch and __cxa_end_catch
    auto cxa_begin = mod.getOrInsertFunction("__cxa_begin_catch",
        llvm::FunctionType::get(ptr_ty, {ptr_ty}, false));
    auto cxa_end = mod.getOrInsertFunction("__cxa_end_catch",
        llvm::FunctionType::get(llvm::Type::getVoidTy(llvm_ctx), {}, false));

    for (size_t i = 0; i < clauses.size(); ++i) {
        _builder->SetInsertPoint(catch_bbs[i]);

        auto catch_clause = clauses[i];
        auto catch_lexeme = get_statement_debug_lexeme(*catch_clause);
        if (!catch_lexeme) {
            if (auto catch_var = catch_clause->get_exception_var()) {
                if (auto ast_var = catch_var->get_ast_variable_decl()) {
                    catch_lexeme = lex::any_lexeme{ast_var->name};
                }
            }
        }
        llvm::DIScope* previous_debug_scope = _current_debug_scope;
        llvm::DebugLoc previous_debug_loc = _builder->getCurrentDebugLocation();
        if (_debug_info && _current_debug_scope) {
            _current_debug_scope = _debug_info->create_lexical_block(_current_debug_scope, catch_lexeme);
            _debug_info->set_current_debug_location(*_builder, catch_lexeme, _current_debug_scope);
        }

        // Load the exception pointer from the shared alloca
        auto* exc_ptr = _builder->CreateLoad(ptr_ty, exc_ptr_alloca, "exc_ptr");

        // Begin catch — returns pointer to the exception object (start of thrown type)
        auto* caught_ptr = _builder->CreateCall(cxa_begin, {exc_ptr}, "caught");

        // The earlier entry builder may still point to end() after the entry
        // acquired a terminator. Insert these allocas before its first instruction.
        llvm::IRBuilder<> catch_alloca_builder(entry_bb, entry_bb->begin());
        auto* saved_chain = catch_alloca_builder.CreateAlloca(ptr_ty, nullptr, "caught_chain_slot");
        auto* saved_type = catch_alloca_builder.CreateAlloca(ptr_ty, nullptr, "caught_type_slot");
        auto* chain_slot = get_thrown_state_slot("__k_thrown_typeinfo_chain_addr");
        auto* type_slot = get_thrown_state_slot("__k_thrown_typeinfo_addr");
        _builder->CreateStore(_builder->CreateLoad(ptr_ty, chain_slot), saved_chain);
        _builder->CreateStore(_builder->CreateLoad(ptr_ty, type_slot), saved_type);

        // Adjust the pointer by the matched base offset to point to the correct
        // base sub-object for the catch variable's declared type.
        auto* matched_offset = _builder->CreateLoad(i32_ty, offset_alloca, "matched_offset");
        auto* adjusted_ptr = _builder->CreateGEP(
            llvm::Type::getInt8Ty(llvm_ctx), caught_ptr, {matched_offset}, "adjusted_exc_ptr");

        // Bind the exception variable — create its alloca and store the adjusted pointer
        auto var = catch_clause->get_exception_var();
        if (var) {
            // Create alloca for the catch variable (reference type — stored as pointer at ABI level)
            auto var_type = var->get_type();
            llvm::Type* llvm_var_type = _context->get_llvm_type(var_type);
            llvm::IRBuilder<> var_alloca_builder(entry_bb, entry_bb->begin());
            auto* alloca = var_alloca_builder.CreateAlloca(llvm_var_type, nullptr,
                var->get_short_name() + "_exc");
            // Register the variable in the context
            _context->_variables[var] = alloca;
            // Store the adjusted pointer (pointing to the correct base sub-object)
            _builder->CreateStore(adjusted_ptr, alloca);
            if (_debug_info && _current_debug_scope) {
                _debug_info->declare_local_variable(*_builder, *var, alloca, _current_debug_scope);
            }
        }

        // A catch is itself an unwind boundary: locals must be destroyed before
        // ending the catch and running its finally, even if a local destructor
        // throws during an early exit.
        if (!_exc_ptr_slot) {
            llvm::IRBuilder<> cleanup_alloca_builder(entry_bb, entry_bb->begin());
            _exc_ptr_slot = cleanup_alloca_builder.CreateAlloca(ptr_ty, nullptr, "exc_ptr_cleanup_slot");
            _exc_sel_slot = cleanup_alloca_builder.CreateAlloca(i32_ty, nullptr, "exc_sel_cleanup_slot");
        }
        llvm::IRBuilder<> boundary_alloca_builder(entry_bb, entry_bb->begin());
        auto* boundary_exc_ptr = boundary_alloca_builder.CreateAlloca(ptr_ty, nullptr, "catch_unwind_ptr");
        auto* boundary_exc_sel = boundary_alloca_builder.CreateAlloca(i32_ty, nullptr, "catch_unwind_sel");
        cleanup_lpad_context catch_cleanup{};
        catch_cleanup.lpad_bb = llvm::BasicBlock::Create(llvm_ctx, "catch_cleanup_lpad", func);
        catch_cleanup.cleanup_code_bb = llvm::BasicBlock::Create(llvm_ctx, "catch_cleanup_unwind", func);
        const unsigned cleanup_depth = _cleanup_lpad_stack.empty() ? 0 : _cleanup_lpad_stack.top().depth;
        const unsigned catch_depth = _landing_pad_stack.empty() ? 0 : _landing_pad_stack.top().depth;
        const bool outer_has_handler = catch_depth && _landing_pad_stack.top().has_handler;
        if (cleanup_depth > catch_depth) {
            catch_cleanup.continuation = cleanup_lpad_context::CHAIN_TO_OUTER_CLEANUP;
            catch_cleanup.chain_target_bb = _cleanup_lpad_stack.top().cleanup_code_bb;
        } else if (catch_depth) {
            const auto& outer = _landing_pad_stack.top();
            catch_cleanup.continuation = cleanup_lpad_context::CHAIN_TO_CATCH_DISPATCH;
            catch_cleanup.chain_target_bb = outer.dispatch_bb;
            catch_cleanup.catch_exc_alloca = outer.exc_ptr_alloca;
            catch_cleanup.catch_exc_sel_alloca = outer.exc_sel_alloca;
        } else {
            catch_cleanup.continuation = cleanup_lpad_context::RESUME;
        }
        catch_cleanup.depth = ++_lpad_depth_counter;
        _cleanup_lpad_stack.push(catch_cleanup);
        // No origin anchor: an early exit out of a catch body keeps the exiting
        // statement's location for __cxa_end_catch and the inlined finally.
        _finally_stack.push({finally_body, true, std::nullopt,
                             outer_cleanup_scope_depth, outer_lpad_depth});

        _caught_exception_metadata.push_back({saved_chain, saved_type});
        if (auto body = clauses[i]->get_body()) {
            body->accept(*this);
        }
        _caught_exception_metadata.pop_back();
        _finally_stack.pop();
        _cleanup_lpad_stack.pop();

        // End catch (only on normal path — early exit paths handle this via _finally_stack)
        if (!_builder->GetInsertBlock()->getTerminator()) {
            set_debug_location(catch_lexeme);
            _builder->CreateCall(cxa_end);
        }

        // Emit finally body after catch handler, then branch to end
        if (!_builder->GetInsertBlock()->getTerminator()) {
            set_debug_location(catch_lexeme);
            emit_finally();
            if (!_builder->GetInsertBlock()->getTerminator()) {
                set_debug_location(catch_lexeme);
                _builder->CreateBr(end_bb);
            }
        }

        _builder->SetInsertPoint(catch_cleanup.lpad_bb);
        auto* catch_lpad = _builder->CreateLandingPad(lpad_type, outer_has_handler ? 1 : 0,
                                                       "catch_cleanup_exception");
        catch_lpad->setCleanup(true);
        if (outer_has_handler) catch_lpad->addClause(llvm::ConstantPointerNull::get(ptr_ty));
        _builder->CreateStore(_builder->CreateExtractValue(catch_lpad, 0), _exc_ptr_slot);
        _builder->CreateStore(_builder->CreateExtractValue(catch_lpad, 1), _exc_sel_slot);
        _builder->CreateBr(catch_cleanup.cleanup_code_bb);

        _builder->SetInsertPoint(catch_cleanup.cleanup_code_bb);
        _builder->CreateStore(_builder->CreateLoad(ptr_ty, _exc_ptr_slot), boundary_exc_ptr);
        _builder->CreateStore(_builder->CreateLoad(i32_ty, _exc_sel_slot), boundary_exc_sel);
        auto pending_metadata = save_pending_exception_metadata();
        _builder->CreateCall(cxa_end);
        emit_pending_exception_finally(finally_body, boundary_exc_ptr, try_lexeme);
        if (!_builder->GetInsertBlock()->getTerminator()) {
            restore_pending_exception_metadata(pending_metadata);
            auto* unwind_ptr = _builder->CreateLoad(ptr_ty, boundary_exc_ptr);
            auto* unwind_sel = _builder->CreateLoad(i32_ty, boundary_exc_sel);
            if (catch_cleanup.continuation == cleanup_lpad_context::CHAIN_TO_OUTER_CLEANUP) {
                _builder->CreateStore(unwind_ptr, _exc_ptr_slot);
                _builder->CreateStore(unwind_sel, _exc_sel_slot);
                _builder->CreateBr(catch_cleanup.chain_target_bb);
            } else if (catch_cleanup.continuation == cleanup_lpad_context::CHAIN_TO_CATCH_DISPATCH) {
                _builder->CreateStore(unwind_ptr, catch_cleanup.catch_exc_alloca);
                _builder->CreateStore(unwind_sel, catch_cleanup.catch_exc_sel_alloca);
                _builder->CreateBr(catch_cleanup.chain_target_bb);
            } else {
                auto* resume = _builder->CreateInsertValue(llvm::UndefValue::get(lpad_type), unwind_ptr, 0);
                resume = _builder->CreateInsertValue(resume, unwind_sel, 1);
                _builder->CreateResume(resume);
            }
        }

        _current_debug_scope = previous_debug_scope;
        _builder->SetCurrentDebugLocation(previous_debug_loc);
    }

    // Catch fallthrough — no match, emit finally then propagate to outer handler or resume unwinding
    _builder->SetInsertPoint(catch_fallthrough_bb);

    // A normally completing finally can catch another exception, overwriting
    // the thread-local metadata of the exception being propagated.
    set_debug_location(get_statement_debug_lexeme(stmt));
    if (finally_body) {
        auto pending_metadata = save_pending_exception_metadata();
        emit_pending_exception_finally(finally_body, exc_ptr_alloca, try_lexeme);
        if (!_builder->GetInsertBlock()->getTerminator()) {
            restore_pending_exception_metadata(pending_metadata);
        }
    }

    if (_builder->GetInsertBlock()->getTerminator()) {
        _builder->SetInsertPoint(end_bb);
        return;
    }

    // The outermost try's catch-all landing pad is the handler frame recorded by
    // the unwinder's search phase. Resuming from it would make the personality
    // reinstall that same pad forever, so the unmatched exception is rethrown
    // instead: a new search starts above this frame, and this frame only runs
    // cleanups.
    if (!outer_ctx && !clauses.empty()) {
        auto* rethrow_lpad_bb = llvm::BasicBlock::Create(llvm_ctx, "unmatched_rethrow_lpad", func);
        auto* rethrow_cont_bb = llvm::BasicBlock::Create(llvm_ctx, "unmatched_rethrow_cont", func);
        auto cxa_rethrow_fn = mod.getOrInsertFunction("__cxa_rethrow",
            llvm::FunctionType::get(llvm::Type::getVoidTy(llvm_ctx), {}, false));

        set_debug_location(get_statement_debug_lexeme(stmt));
        _builder->CreateCall(cxa_begin, {_builder->CreateLoad(ptr_ty, exc_ptr_alloca, "exc_ptr_unmatched")});
        _builder->CreateInvoke(cxa_rethrow_fn, rethrow_cont_bb, rethrow_lpad_bb);

        _builder->SetInsertPoint(rethrow_cont_bb);
        _builder->CreateUnreachable();

        _builder->SetInsertPoint(rethrow_lpad_bb);
        auto* rethrow_lpad = _builder->CreateLandingPad(lpad_type, 0, "unmatched_rethrow_val");
        rethrow_lpad->setCleanup(true);
        _builder->CreateStore(_builder->CreateExtractValue(rethrow_lpad, 0), exc_ptr_alloca);
        _builder->CreateStore(_builder->CreateExtractValue(rethrow_lpad, 1), exc_sel_alloca);
        _builder->CreateCall(cxa_end);
    }

    const unsigned outer_depth = outer_ctx ? outer_ctx->depth : 0;
    if (!_cleanup_lpad_stack.empty() && _cleanup_lpad_stack.top().depth > outer_depth) {
        const auto& cleanup = _cleanup_lpad_stack.top();
        if (!cleanup.cleanup_code_bb || !_exc_ptr_slot || !_exc_sel_slot) {
            throw_error(0, try_lexeme, "Internal error: missing exception cleanup continuation");
        }
        auto* exc_ptr = _builder->CreateLoad(ptr_ty, exc_ptr_alloca, "exc_ptr_prop");
        auto* exc_sel = _builder->CreateLoad(i32_ty, exc_sel_alloca, "exc_sel_prop");
        _builder->CreateStore(exc_ptr, _exc_ptr_slot);
        _builder->CreateStore(exc_sel, _exc_sel_slot);
        _builder->CreateBr(cleanup.cleanup_code_bb);
    } else if (outer_ctx) {
        auto* exc_ptr = _builder->CreateLoad(ptr_ty, exc_ptr_alloca, "exc_ptr_prop");
        auto* exc_sel = _builder->CreateLoad(i32_ty, exc_sel_alloca, "exc_sel_prop");
        _builder->CreateStore(exc_ptr, outer_ctx->exc_ptr_alloca);
        _builder->CreateStore(exc_sel, outer_ctx->exc_sel_alloca);
        set_debug_location(get_statement_debug_lexeme(stmt));
        _builder->CreateBr(outer_ctx->dispatch_bb);
    } else {
        // Resume unwinding with original exception pointer and selector
        auto* exc_ptr = _builder->CreateLoad(ptr_ty, exc_ptr_alloca, "exc_ptr_resume");
        auto* exc_sel = _builder->CreateLoad(i32_ty, exc_sel_alloca, "exc_sel_resume");
        auto* lpad_type_res = llvm::StructType::get(llvm_ctx, {ptr_ty, i32_ty});
        auto* resume_val = llvm::UndefValue::get(lpad_type_res);
        auto* resume_val2 = _builder->CreateInsertValue(resume_val, exc_ptr, 0);
        auto* resume_val3 = _builder->CreateInsertValue(resume_val2, exc_sel, 1);
        set_debug_location(get_statement_debug_lexeme(stmt));
        _builder->CreateResume(resume_val3);
    }

    // Continue after try-catch
    _builder->SetInsertPoint(end_bb);
}

//
// Catch clause
//

void symbol_resolver::visit_catch_clause(catch_clause& clause)
{
    if(auto var = clause.get_exception_var()) {
        var->accept(*this);
    }
    if(auto body = clause.get_body()) {
        body->accept(*this);
    }
}

void type_reference_resolver::visit_catch_clause(catch_clause& clause)
{
    if(auto var = clause.get_exception_var()) {
        // Only resolve the type of the catch variable — do NOT run full variable init
        // validation (validate_reference_variable would fail because catch variables
        // have no user-provided init expression; they are bound by the runtime).
        lex::opt_any_lexeme var_lexeme;
        if (auto ast_vd = var->get_ast_variable_decl()) {
            var_lexeme = lex::any_lexeme{ast_vd->name};
        }
        resolve_variable_type(*var, var_lexeme);

        // Validate that the catch parameter uses a reference addresser (&)
        auto var_type = var->get_type();
        if (var_type) {
            if (!type::is_reference(var_type)) {
                throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_CATCH_MUST_BE_REFERENCE),
                            var_lexeme,
                            "Catch parameter '{}' must use a reference addresser (&), not a pointer or other addresser",
                            {var->get_short_name()});
            }

            // Validate that the caught type derives from ::k::Throwable
            auto caught_agg = get_exception_aggregate(var_type);
            if (caught_agg) {
                std::shared_ptr<aggregate> throwable_class;
                auto root_ns = _unit.get_root_namespace();
                if (root_ns) {
                    auto k_ns = root_ns->get_child_namespace("k");
                    if (k_ns) {
                        throwable_class = k_ns->get_aggregate("Throwable");
                    }
                }
                if (!throwable_class) {
                    k::name thr_name(false, {"k", "Throwable"});
                    throwable_class = _unit.get_or_create_imported_aggregate(thr_name, _context);
                }
                if (throwable_class) {
                    if (caught_agg != throwable_class && !caught_agg->is_derived_from(throwable_class)) {
                        throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_CATCH_NOT_EXCEPTION_TYPE),
                                    var_lexeme,
                                    "Catch parameter type '{}' does not derive from ::k::Throwable",
                                    {caught_agg->get_short_name()});
                    }
                }
            } else {
                throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_CATCH_NOT_EXCEPTION_TYPE),
                            var_lexeme,
                            "Catch parameter type '{}' does not derive from ::k::Throwable",
                            {var_type->to_string()});
            }
        }
    }
    if(auto body = clause.get_body()) {
        // Push catch scope so that bare 'throw;' inside the body can be validated
        catch_scope cs;
        if (auto var = clause.get_exception_var()) {
            cs.caught_type = var->get_type();
        }
        _catch_clause_stack.push_back(std::move(cs));
        body->accept(*this);
        _catch_clause_stack.pop_back();
    }
}

void declaration_generator::visit_catch_clause(catch_clause& clause) {
    // Nothing to do here
}

void implementation_generator::visit_catch_clause(catch_clause& clause) {
    // TODO: implement catch clause codegen
}

//
// Exception contract checking helpers
//

std::shared_ptr<aggregate> type_reference_resolver::get_exception_aggregate(const std::shared_ptr<type>& t)
{
    if (!t) return nullptr;
    // Peel reference and const wrappers only (exceptions are strictly value types)
    auto inner = t;
    while (inner && inner->get_subtype() &&
           (type::is_reference(inner) || type::is_const(inner))) {
        inner = inner->get_subtype();
    }
    if (auto st = std::dynamic_pointer_cast<struct_type>(inner)) {
        return st->get_struct();
    }
    return nullptr;
}

bool type_reference_resolver::is_exception_type_covered(
    const std::shared_ptr<aggregate>& thrown_agg,
    const std::vector<std::shared_ptr<type>>& declared_types)
{
    if (!thrown_agg) return false;
    for (const auto& decl_type : declared_types) {
        auto decl_agg = get_exception_aggregate(decl_type);
        if (!decl_agg) continue;
        // Exact match
        if (thrown_agg == decl_agg) return true;
        // Thrown type derives from declared type (caught by base class handler)
        if (thrown_agg->is_derived_from(decl_agg)) return true;
    }
    return false;
}

bool type_reference_resolver::is_exception_caught_by_try_catch(
    const std::shared_ptr<aggregate>& thrown_agg) const
{
    // Check all enclosing try-catch scopes (innermost first)
    for (auto it = _try_catch_stack.rbegin(); it != _try_catch_stack.rend(); ++it) {
        if (is_exception_type_covered(thrown_agg, it->caught_types)) {
            return true;
        }
    }
    return false;
}

void type_reference_resolver::check_throw_contract(
    const std::shared_ptr<type>& thrown_type,
    const lex::opt_any_lexeme& lexeme)
{
    if (_function_stack.empty()) return;
    auto& current_func = _function_stack.back();
    if (!current_func) return;

    // Only enforce the contract if the current function has a throws clause
    if (!current_func->has_throws_spec()) return;

    auto thrown_agg = get_exception_aggregate(thrown_type);
    if (!thrown_agg) return; // Non-struct throw — cannot check further

    // FatalError-derived types are unchecked — they don't need throws declarations
    {
        std::shared_ptr<aggregate> fatal_class;
        auto root_ns = _unit.get_root_namespace();
        if (root_ns) {
            auto k_ns = root_ns->get_child_namespace("k");
            if (k_ns) fatal_class = k_ns->get_aggregate("FatalError");
        }
        if (!fatal_class) {
            k::name fe_name(false, {"k", "FatalError"});
            fatal_class = _unit.get_or_create_imported_aggregate(fe_name, _context);
        }
        if (fatal_class && (thrown_agg == fatal_class || thrown_agg->is_derived_from(fatal_class))) {
            return; // Unchecked — no contract enforcement
        }
    }

    // Check if caught by an enclosing try-catch
    if (is_exception_caught_by_try_catch(thrown_agg)) return;

    // Check if declared in the function's throws spec
    if (is_exception_type_covered(thrown_agg, current_func->get_throws_spec())) return;

    // Not declared and not caught — error
    throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_THROW_UNDECLARED_EXCEPTION),
                lexeme,
                "Function '{}' throws type '{}' which is not declared in its throws clause",
                {current_func->get_short_name(), thrown_agg->get_short_name()});
}

std::vector<std::shared_ptr<type>> type_reference_resolver::resolve_raw_function_throws(
    const function& fn, const lex::opt_any_lexeme& lexeme)
{
    std::vector<std::shared_ptr<type>> exceptions;
    exceptions.reserve(fn.get_throws_spec_raw().size());
    for (const auto& raw_name : fn.get_throws_spec_raw()) {
        auto throws_type = resolve_type_by_name(k::name::from(raw_name), fn);
        if (!throws_type) {
            auto agg = scope_lookup::lookup_structure_or_import(
                _unit, _context, std::const_pointer_cast<element>(fn.shared_as<const element>()), raw_name);
            if (agg) {
                throws_type = agg->get_struct_type();
                if (!throws_type) {
                    auto st = std::make_shared<struct_type>(agg->get_short_name(), agg);
                    _context->add_struct(st);
                    agg->set_struct_type(st);
                    throws_type = std::move(st);
                }
            }
        }
        if (!throws_type || type::contains_unresolved(throws_type)) {
            throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_THROWS_TYPE_NOT_FOUND),
                lexeme, "Cannot resolve type '{}' in throws clause of function '{}'",
                {raw_name, fn.get_short_name()});
        }

        auto agg = get_exception_aggregate(type::canonical(throws_type));
        auto root = _unit.get_root_namespace();
        auto k_ns = root ? root->get_child_namespace("k") : nullptr;
        auto throwable = k_ns ? k_ns->get_aggregate("Throwable") : nullptr;
        if (!throwable) {
            throwable = _unit.get_or_create_imported_aggregate(k::name(false, {"k", "Throwable"}), _context);
        }
        if (!agg || (throwable && agg != throwable && !agg->is_derived_from(throwable))) {
            throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_THROWS_NOT_EXCEPTION_TYPE),
                lexeme, "Type '{}' in throws clause of function '{}' does not derive from ::k::Throwable",
                {raw_name, fn.get_short_name()});
        }
        exceptions.push_back(std::move(throws_type));
    }
    return exceptions;
}

void type_reference_resolver::analyse_generated_copy_throws(constructor& copy) {
    copy.set_analysing_copy_throws(true);
    auto finish = k::make_scope_exit([&copy] { copy.set_analysing_copy_throws(false); });

    std::vector<std::shared_ptr<type>> effect;
    bool unknown = false;
    auto owner = copy.get_owner();
    // The generated copy applies the leaf constructors its plan selected, exactly as emission does.
    plan_generated_copy(copy.shared_as<constructor>());
    promote_generated_copy_plan(copy.shared_as<constructor>());
    const auto plan_it = _context->_generated_copy_plans.find(&copy);
    for (const auto& step : owner ? memberwise_copy_steps(*owner) : std::vector<memberwise_copy_step>{}) {
        if (!step.construct || plan_it == _context->_generated_copy_plans.end()) continue;
        auto leaf_plan = plan_it->second.find(step.key);
        auto callee = leaf_plan != plan_it->second.end() ? leaf_plan->second.callee : nullptr;
        if (!callee || callee->is_deleted()) continue;
        infer_generated_copy_throws(*callee);
        unknown = unknown || callee->is_throws_spec_unknown();
        auto thrown = callee->get_throws_spec();
        if (callee->get_throws_spec_raw().size() > thrown.size()) {
            auto raw = resolve_raw_function_throws(*callee, std::nullopt);
            thrown.insert(thrown.end(), raw.begin(), raw.end());
        }
        for (const auto& exception : thrown) {
            const bool known = std::any_of(effect.begin(), effect.end(), [&](const auto& other) {
                return type::are_equal(type::canonical(other), type::canonical(exception));
            });
            if (!known) effect.push_back(exception);
        }
    }

    if (!copy.copy_throws_declared()) {
        copy.set_throws_spec(std::move(effect));
        copy.set_throws_spec_unknown(unknown);
    } else if (!copy.is_throws_spec_unknown()) {
        // An explicit clause is authoritative: the copies it emits must be covered by it.
        auto declared = copy.get_throws_spec();
        if (copy.get_throws_spec_raw().size() > declared.size()) {
            auto raw = resolve_raw_function_throws(copy, owner ? owner->get_first_lexeme() : lex::opt_any_lexeme{});
            declared.insert(declared.end(), raw.begin(), raw.end());
        }
        for (const auto& exception : effect) {
            auto exception_agg = get_exception_aggregate(type::canonical(exception));
            if (exception_agg && is_exception_type_covered(exception_agg, declared)) continue;
            throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_UNCAUGHT_EXCEPTION),
                owner ? owner->get_first_lexeme() : lex::opt_any_lexeme{},
                "Generated copy constructor of '{}' may throw '{}' which is not declared in its throws clause",
                {owner ? owner->get_short_name() : std::string{},
                 exception_agg ? exception_agg->get_short_name() : exception->to_string()});
        }
    }
    copy.set_copy_throws_analysed(true);
}

void type_reference_resolver::infer_generated_copy_throws(const function& called_func) {
    std::shared_ptr<constructor> copy;
    std::shared_ptr<function> assignment;
    if (auto ctor = dynamic_cast<const constructor*>(&called_func)) {
        if (!ctor->analyses_copy_throws()) return;
        copy = std::const_pointer_cast<constructor>(
            std::static_pointer_cast<const constructor>(ctor->shared_as<const element>()));
    } else if (called_func.is_compiler_generated() && called_func.get_short_name() == "__operator_aS_") {
        auto owner = called_func.get_owner();
        copy = owner ? generated_assignment_copy_source(*owner, called_func) : nullptr;
        if (!copy || !copy->analyses_copy_throws()) return;
        assignment = std::const_pointer_cast<function>(
            std::static_pointer_cast<const function>(called_func.shared_as<const element>()));
    } else {
        return;
    }
    if (copy->is_analysing_copy_throws()) return;
    if (!copy->copy_throws_analysed()) analyse_generated_copy_throws(*copy);
    // The generated assignment emits exactly this constructor, so it carries the same contract.
    if (assignment) {
        auto contract = copy->get_throws_spec();
        if (copy->get_throws_spec_raw().size() > contract.size()) {
            auto raw = resolve_raw_function_throws(*copy, std::nullopt);
            contract.insert(contract.end(), raw.begin(), raw.end());
        }
        assignment->set_throws_spec(std::move(contract));
        assignment->set_throws_spec_unknown(copy->is_throws_spec_unknown());
    }
}

void type_reference_resolver::check_call_contract(
    const function& called_func,
    const lex::opt_any_lexeme& lexeme,
    const element* use_site)
{
    infer_generated_copy_throws(called_func);
    if (check_imported_generic_constructor_contract(called_func, lexeme, use_site)) return;
    if (_function_stack.empty()) return;
    auto& current_func = _function_stack.back();
    if (!current_func) return;

    // Only check if the called function has a throws spec
    if (!called_func.has_throws_spec()) return;

    const auto& raw_types = called_func.get_throws_spec_raw();
    const auto& resolved_types = called_func.get_throws_spec();
    if (!raw_types.empty() && raw_types.size() != resolved_types.size()) {
        // A call can precede the callee's type-reference visit.
        auto exceptions = resolve_raw_function_throws(called_func, lexeme);
        exceptions.insert(exceptions.end(), resolved_types.begin(), resolved_types.end());
        check_call_exception_types(called_func, exceptions, lexeme);
        return;
    }

    check_call_exception_types(called_func, resolved_types, lexeme);
}

void type_reference_resolver::check_call_exception_types(
    const function& called_func,
    const std::vector<std::shared_ptr<type>>& exceptions,
    const lex::opt_any_lexeme& lexeme)
{
    if (_function_stack.empty() || !_function_stack.back()) {
        if (!exceptions.empty()) {
            throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_UNCAUGHT_EXCEPTION),
                lexeme, "Cannot check exception contract of '{}' outside a function",
                {called_func.get_fq_name()});
        }
        return;
    }
    auto& current_func = _function_stack.back();

    // For each exception type declared by the called function, check if it's handled
    for (const auto& exc_type : exceptions) {
        auto exc_agg = get_exception_aggregate(type::canonical(exc_type));
        if (!exc_agg) {
            throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_THROWS_TYPE_NOT_FOUND),
                lexeme, "Cannot resolve exception type '{}' in contract of '{}'",
                {exc_type ? exc_type->to_string() : std::string("<unknown>"), called_func.get_fq_name()});
        }

        // Caught by enclosing try-catch?
        if (is_exception_caught_by_try_catch(exc_agg)) continue;

        // Propagated via the current function's throws clause?
        if (current_func->has_throws_spec() &&
            is_exception_type_covered(exc_agg, current_func->get_throws_spec())) continue;

        // Not handled — error
        throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_UNCAUGHT_EXCEPTION),
                    lexeme,
                    "Call to '{}' may throw '{}' which is neither caught nor declared in the throws clause of '{}'",
                    {called_func.get_short_name(), exc_agg->get_short_name(), current_func->get_short_name()});
    }
}

void type_reference_resolver::check_union_lifecycle_constructor_contract(
    const constructor& ctor, const lex::opt_any_lexeme& lexeme) {
    infer_generated_copy_throws(ctor);
    if (ctor.is_throws_spec_unknown()) {
        throw_error(static_cast<unsigned int>(k::diag::exception_diag::ERR_UNCAUGHT_EXCEPTION),
            lexeme, "Union lifecycle constructor '{}' has an unknown exception contract; regenerate its KDI descriptor",
            {ctor.get_fq_name()});
    }
    check_call_contract(ctor, lexeme);
}

void type_reference_resolver::check_union_payload_copy_contract(
    const std::shared_ptr<type>& payload, bool source_const,
    const lex::opt_any_lexeme& lexeme,
    const std::shared_ptr<function>& access_context,
    bool enforce_contract) {
    std::set<const struct_type*> visited_mutable;
    std::set<const struct_type*> visited_const;
    std::function<void(const std::shared_ptr<type>&, bool)> check =
        [&](const auto& value, bool value_const) {
        // A const qualifier at any level (array, element, alternative) makes the source const
        // for everything below it: a const source never reaches a mutable-only copy.
        value_const = value_const || type::is_const(value) || type::is_const(type::canonical(value));
        auto bare = type::canonical(type::remove_const(type::canonical(value)));
        if (auto array = std::dynamic_pointer_cast<sized_array_type>(bare)) {
            check(array->get_subtype(), value_const);
            return;
        }
        auto st = std::dynamic_pointer_cast<struct_type>(bare);
        auto& visited = value_const ? visited_const : visited_mutable;
        if (!st || !visited.insert(st.get()).second) return;
        auto agg = st->get_struct();
        if (!agg) {
            if (auto un = find_union_by_struct_type(_unit.get_root_namespace(), st)) {
                for (const auto* alt : un->all_alternatives_ptrs()) {
                    if (alt) {
                        const bool alt_const = value_const || alt->is_const
                            || type::is_const(type::canonical(alt->resolved_type));
                        check(alt->resolved_type, alt_const);
                    }
                }
            }
            return;
        }

        ensure_template_type_ready(st, *agg);
        auto wrapper_copy = agg->get_copy_constructor();
        if ((!wrapper_copy || wrapper_copy->is_compiler_generated())) {
            if (auto un = scalar_union_wrapper(agg, _unit.get_root_namespace())) {
                check(un->get_struct_type(), value_const);
                return;
            }
        }

        // The selection is shared with the emission and never depends on which recipes were
        // materialized; the candidate is only promoted (its body typed) when this edge reaches it.
        const auto selected = plan_union_payload_copy(agg, value_const).callee;
        if (!selected || selected->is_deleted()) return;
        std::vector<std::shared_ptr<function>> access_stack;
        if (access_context) access_stack.push_back(access_context);
        else if (!_function_stack.empty() && _function_stack.back())
            access_stack.push_back(_function_stack.back());
        if (!scope_lookup::is_struct_member_accessible(selected->get_visibility(), *agg, agg, access_stack)
            && !scope_lookup::is_friend_of(*agg, access_stack, _unit)) return;
        promote_union_payload_copy(agg, value_const);
        if (enforce_contract)
            check_union_lifecycle_constructor_contract(
                *_context->_union_payload_copy_plans.at(std::make_pair(static_cast<const aggregate*>(agg.get()), value_const)).callee,
                lexeme);
    };
    check(payload, source_const);
}

//
// If-then-else
//

void symbol_resolver::visit_if_else_statement(if_else_statement& stmt)
{
    if(stmt.has_cond_var()) {
        for(auto& var : stmt.get_cond_vars()) {
            var->accept(*this);
        }
    }
    if(stmt.has_cond_var_with_test() || !stmt.has_cond_var()) {
        stmt.get_test_expr()->accept(*this);
    }

    stmt.get_then_stmt()->accept(*this);

    // Resolve else statement
    if(auto expr = stmt.get_else_stmt()) {
        expr->accept(*this);
    }
}

void type_reference_resolver::visit_if_else_statement(if_else_statement& stmt)
{
    if(stmt.has_cond_var()) {
        // Resolve all condition variables (type + init)
        for(auto& var : stmt.get_cond_vars()) {
            var->accept(*this);
        }

        if(stmt.has_cond_var_with_test()) {
            // if(var; test) form: resolve and cast the separate test expression to bool.
            // No bool-castability check on the variable itself — the test expression determines branching.
            auto expr = stmt.get_test_expr();
            expr->accept(*this);
            auto cast = adapt_type(expr, _context->from_type(primitive_type::BOOL));
            if(!cast) {
                throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_IF_COND_NOT_BOOL),
                    lex::any_lexeme(stmt.get_ast_if_else_stmt()->if_kw), "If test expression type must be convertible to bool");
            } else if(cast != expr) {
                stmt.set_test_expr(cast);
            }
        } else if(stmt.is_multi_var_softfail()) {
            // Multi-var soft-fail form: each addressor variable is null-checked.
            // Non-addressor variables are allowed (they just don't get null-checked).
            // No explicit bool-castability check needed — null-check is implicit.
        } else {
            // Classic if-let: the boolean test is derived from the variable's type at codegen time.
            // For non-nullable addressors (ref &, link +), the soft-fail mechanism
            // handles branching — no explicit bool cast needed.
            // For all other types, adapt_type to bool is done at codegen.
            // We just verify the type is convertible to bool here.
            auto var_type = stmt.get_cond_var()->get_type();
            if(var_type) {
                bool is_ref_or_link = std::dynamic_pointer_cast<reference_type>(var_type) != nullptr
                                   || std::dynamic_pointer_cast<link_type>(var_type) != nullptr;
                if(!is_ref_or_link) {
                    // Check convertibility to bool: primitives, pointers, owners, views,
                    // and aggregates with bool cast operator are ok.
                    bool can_cast = false;
                    if(std::dynamic_pointer_cast<primitive_type>(var_type)) can_cast = true;
                    else if(std::dynamic_pointer_cast<enum_type>(var_type)) can_cast = true;
                    else if(std::dynamic_pointer_cast<pointer_type>(var_type)) can_cast = true;
                    else if(std::dynamic_pointer_cast<owner_type>(var_type)) can_cast = true;
                    else if(std::dynamic_pointer_cast<view_type>(var_type)) can_cast = true;
                    else if(auto st_type = std::dynamic_pointer_cast<struct_type>(var_type)) {
                        // Check for bool cast operator via resolver
                        auto bool_type = _context->from_type(primitive_type::BOOL);
                        auto cast_fn = resolve_cast_operator_overload(st_type->get_struct(), bool_type);
                        if(cast_fn) can_cast = true;
                    }
                    if(!can_cast) {
                        throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_IF_COND_NOT_BOOL),
                            lex::any_lexeme(stmt.get_ast_if_else_stmt()->if_kw), "If condition variable type must be convertible to bool");
                    }
                }
            }
        }
    } else {
        // Resolve and cast test
        {
            auto expr = stmt.get_test_expr();
            expr->accept(*this);
            auto cast = adapt_type(expr, _context->from_type(primitive_type::BOOL));
            if(!cast) {
                throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_IF_COND_NOT_BOOL),
                    lex::any_lexeme(stmt.get_ast_if_else_stmt()->if_kw), "If test expression type must be convertible to bool");
            } else if(cast != expr ) {
                // Casted, assign casted expression as return expr.
                stmt.set_test_expr(cast);
            } else {
                // Compatible type, no need to cast.
            }
        }
    }

    // Resolve then statement
    stmt.get_then_stmt()->accept(*this);

    // Resolve else statement
    if(auto expr = stmt.get_else_stmt()) {
        expr->accept(*this);
    }
}

void declaration_generator::visit_if_else_statement(if_else_statement& stmt) {
    if(stmt.has_cond_var()) {
        for(auto& var : stmt.get_cond_vars()) {
            var->accept(*this);
        }
    }
    if(stmt.has_cond_var_with_test() || !stmt.has_cond_var()) {
        // Visit test_expr for declarations (e.g. lambdas or nested constructs)
    }
    stmt.get_then_stmt()->accept(*this);
    if(stmt.get_else_stmt()) {
        stmt.get_else_stmt()->accept(*this);
    }
}

/**
 * Generate LLVM IR for an if-else statement.
 *
 * Steps:
 *   1. Create then/else/merge basic blocks (before condition evaluation).
 *   2. Set up _null_failure_bb so that link null-checks in the condition
 *      soft-fail to else (or continue) instead of trapping.
 *   3. Evaluate the condition expression.
 *   4. Restore _null_failure_bb (supports nesting).
 *   5. Emit conditional branch.
 *   6. Visit then-block, emit cleanup for cond var, emit branch to merge.
 *   7. Visit else-block (if present), emit cleanup for cond var, emit branch to merge.
 *   8. Set insertion point to merge block.
 */
void implementation_generator::visit_if_else_statement(if_else_statement& stmt) {
    auto if_lexeme = get_statement_debug_lexeme(stmt);
    set_debug_location(if_lexeme);

    bool has_else = (bool)stmt.get_else_stmt();
    bool has_cond_var = stmt.has_cond_var();
    bool has_cond_var_with_test = stmt.has_cond_var_with_test();
    bool is_multi_softfail = stmt.is_multi_var_softfail();
    // Single-var soft-fail: single addressor var without test expression
    bool is_single_softfail = has_cond_var && !has_cond_var_with_test && !is_multi_softfail;

    // Step 1: Create then/else/merge basic blocks BEFORE evaluating the condition,
    // so that _null_failure_bb can reference them during condition codegen.
    llvm::Function* func = _builder->GetInsertBlock()->getParent();
    llvm::BasicBlock* then_block = llvm::BasicBlock::Create(**_context, "if-then", func);
    llvm::BasicBlock* else_block = has_else ? llvm::BasicBlock::Create(**_context, "if-else") : nullptr;
    llvm::BasicBlock* cont_block = llvm::BasicBlock::Create(**_context, "if-continue");

    // The destination for soft-fail branches (else or continue)
    llvm::BasicBlock* fail_dest = has_else ? else_block : cont_block;

    auto* saved_null_failure_bb = _null_failure_bb;
    auto* saved_union_failure_bb = _union_failure_bb;

    std::vector<std::shared_ptr<variable_statement>> cond_cleanup_vars;
    if (has_cond_var) {
        for (const auto& var : stmt.get_cond_vars()) {
            auto vt = type::canonical(type::remove_const(type::canonical(var->get_type())));
            if (auto st = std::dynamic_pointer_cast<struct_type>(vt)) {
                auto agg = st->get_struct();
                auto un = agg ? nullptr : find_union_for_struct_type(_unit, st);
                if ((agg && agg->get_destructor()) || (un && un->has_nontrivial_destructor_alternative()))
                    cond_cleanup_vars.push_back(var);
            } else if (type::is_owner(vt) || type::is_sized_array(vt)) {
                cond_cleanup_vars.push_back(var);
            } else if (auto callable = std::dynamic_pointer_cast<callable_type>(vt)) {
                if (callable->is_owner()) cond_cleanup_vars.push_back(var);
            }
        }
    }

    // Protect the entire condition, not just the then body. Slots and flags
    // are neutralized at function entry and armed as initialization succeeds.
    if (!cond_cleanup_vars.empty()) {
        if (!func->hasPersonalityFn()) {
            auto personality = _context->module().getOrInsertFunction(
                "__gxx_personality_v0", llvm::FunctionType::get(_builder->getInt32Ty(), true));
            func->setPersonalityFn(llvm::cast<llvm::Constant>(personality.getCallee()));
        }
        if (!_exc_ptr_slot) {
            llvm::IRBuilder<> entry(&func->getEntryBlock(), func->getEntryBlock().begin());
            _exc_ptr_slot = entry.CreateAlloca(llvm::PointerType::get(entry.getContext(), 0),
                                               nullptr, "exc_ptr_cleanup_slot");
            _exc_sel_slot = entry.CreateAlloca(entry.getInt32Ty(), nullptr, "exc_sel_cleanup_slot");
        }
        cleanup_lpad_context ctx{};
        ctx.lpad_bb = llvm::BasicBlock::Create(**_context, "if_cond_cleanup_lpad");
        ctx.cleanup_code_bb = llvm::BasicBlock::Create(**_context, "if_cond_cleanup_unwind");
        const unsigned cleanup_depth = _cleanup_lpad_stack.empty() ? 0 : _cleanup_lpad_stack.top().depth;
        const unsigned catch_depth = _landing_pad_stack.empty() ? 0 : _landing_pad_stack.top().depth;
        if (cleanup_depth > catch_depth) {
            ctx.continuation = cleanup_lpad_context::CHAIN_TO_OUTER_CLEANUP;
            ctx.chain_target_bb = _cleanup_lpad_stack.top().cleanup_code_bb;
        } else if (catch_depth > 0) {
            ctx.continuation = cleanup_lpad_context::CHAIN_TO_CATCH_DISPATCH;
            ctx.chain_target_bb = _landing_pad_stack.top().dispatch_bb;
            ctx.catch_exc_alloca = _landing_pad_stack.top().exc_ptr_alloca;
            ctx.catch_exc_sel_alloca = _landing_pad_stack.top().exc_sel_alloca;
        } else {
            ctx.continuation = cleanup_lpad_context::RESUME;
        }
        ctx.depth = ++_lpad_depth_counter;
        _cleanup_lpad_stack.push(ctx);
    }

    if(is_multi_softfail || has_cond_var_with_test) {
        // =====================================================================
        // Condition variable(s) with pattern-like soft-fail semantics:
        //   - if(var1; var2; ...) [multi-var soft-fail without trailing test]
        //   - if(var1; var2; ...; test) [with trailing test]
        //   - if(var; test) [single var with trailing test]
        // Each addressor var gets a null-check after init. On null or union
        // alternative mismatch, cleanup previously-initialized vars in reverse,
        // then jump to else/cont (skipping subsequent vars and skipping trailing test).
        // =====================================================================
        auto& vars = stmt.get_cond_vars();

        for(size_t i = 0; i < vars.size(); ++i) {
            auto& var = vars[i];

            // Create a cleanup trampoline for failure at this variable.
            // It cleans up vars 0..i-1 (already initialized) in reverse, then jumps to fail_dest.
            // For ref/link, _null_failure_bb is set to this trampoline so the
            // existing soft-fail mechanism in visit_variable_statement uses it.
            llvm::BasicBlock* trampoline = nullptr;
            if(i > 0) {
                trampoline = llvm::BasicBlock::Create(**_context, "if-softfail-cleanup-" + std::to_string(i));
                // Build the trampoline: cleanup vars [i-1 .. 0] then branch to fail_dest
                // We'll fill it in after emitting the var, but create it now for _null_failure_bb
            }

            // Determine if this variable type is an addressor
            auto var_type = var->get_type();
            bool is_addressor = type::is_any_indirection(var_type);
            bool is_ref_or_link = std::dynamic_pointer_cast<reference_type>(var_type) != nullptr
                               || std::dynamic_pointer_cast<link_type>(var_type) != nullptr;

            // Set _null_failure_bb for ref/link soft-fail during init
            if(is_ref_or_link) {
                _null_failure_bb = trampoline ? trampoline : fail_dest;
            } else {
                // For non-ref/link, don't set soft-fail — null assignment would be fatal
                // (which is correct for ptr/view/owner: we'll check explicitly after init)
                _null_failure_bb = saved_null_failure_bb;
            }

            // Union alternative access mismatch in condition variable initializers
            // should soft-fail like null-addressor checks in if-let mode.
            _union_failure_bb = trampoline ? trampoline : fail_dest;

            // Emit the variable declaration
            var->accept(*this);

            // For ref/link: if we reach here, init succeeded (soft-fail would have jumped away)
            // For ptr/view/owner: emit explicit null-check
            if(is_addressor && !is_ref_or_link) {
                auto var_it = _context->_variables.find(var);
                if(var_it != _context->_variables.end()) {
                    llvm::AllocaInst* alloca = var_it->second;
                    auto& llvm_ctx = _builder->getContext();
                    auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
                    llvm::Value* loaded = _builder->CreateLoad(ptr_ty, alloca, "softfail_null_check");
                    set_debug_location(if_lexeme);
                    auto* is_null = _builder->CreateICmpEQ(loaded,
                        llvm::ConstantPointerNull::get(ptr_ty), "softfail_is_null");

                    llvm::BasicBlock* ok_bb = llvm::BasicBlock::Create(**_context, "softfail-ok-" + std::to_string(i), func);

                    // Create a trampoline for failure AT this var (cleanup vars 0..i in reverse)
                    llvm::BasicBlock* this_fail_bb = llvm::BasicBlock::Create(**_context, "if-softfail-at-" + std::to_string(i));
                    set_debug_location(if_lexeme);
                    _builder->CreateCondBr(is_null, this_fail_bb, ok_bb);

                    // Fill the this_fail_bb: cleanup vars [i..0] then jump to fail_dest
                    func->insert(func->end(), this_fail_bb);
                    _builder->SetInsertPoint(this_fail_bb);
                    for(int j = (int)i; j >= 0; --j) {
                        emit_scope_variable_cleanup({vars[j]}, "if_cond_var_cleanup", true);
                    }
                    set_debug_location(if_lexeme);
                    _builder->CreateBr(fail_dest);

                    _builder->SetInsertPoint(ok_bb);
                }
            }

            // Fill the trampoline (if any): cleanup vars 0..i-1 then jump to fail destination.
            // This is used by ref/link null-softfail and by union discriminant softfail.
            if(trampoline) {
                auto* saved_bb = _builder->GetInsertBlock();
                func->insert(func->end(), trampoline);
                _builder->SetInsertPoint(trampoline);
                for(int j = (int)i - 1; j >= 0; --j) {
                    emit_scope_variable_cleanup({vars[j]}, "if_cond_var_cleanup", true);
                }
                set_debug_location(if_lexeme);
                _builder->CreateBr(fail_dest);
                _builder->SetInsertPoint(saved_bb);
            }
        }

        // All vars initialized successfully
        _null_failure_bb = saved_null_failure_bb;
        _union_failure_bb = saved_union_failure_bb;

        if(has_cond_var_with_test) {
            // Evaluate separate test expression
            _value = nullptr;
            stmt.get_test_expr()->accept(*this);
            auto test_value = _value;
            _value = nullptr;

            emit_expression_temporaries_cleanup(get_statement_debug_lexeme(stmt));

            // If test evaluates to false, cleanup all vars and jump to fail_dest
            llvm::BasicBlock* test_failed_bb = llvm::BasicBlock::Create(**_context, "if-test-failed", func);
            set_debug_location(if_lexeme);
            _builder->CreateCondBr(test_value, then_block, test_failed_bb);

            _builder->SetInsertPoint(test_failed_bb);
            for(int j = (int)vars.size() - 1; j >= 0; --j) {
                emit_scope_variable_cleanup({vars[j]}, "if_cond_var_cleanup", true);
            }
            set_debug_location(if_lexeme);
            _builder->CreateBr(fail_dest);
        } else {
            // Multi-var without test: all vars succeeded → go to then
            set_debug_location(if_lexeme);
            _builder->CreateBr(then_block);
        }

    } else if(is_single_softfail) {
        // =====================================================================
        // Classic if-let: single var, no test expression
        // =====================================================================
        _null_failure_bb = fail_dest;
        _union_failure_bb = fail_dest;

        stmt.get_cond_var()->accept(*this);

        auto var_type = stmt.get_cond_var()->get_type();
        bool is_ref_or_link = std::dynamic_pointer_cast<reference_type>(var_type) != nullptr
                           || std::dynamic_pointer_cast<link_type>(var_type) != nullptr;

        if(is_ref_or_link) {
            // Soft-fail mechanism handled null → else. If we're here, success → then.
            _null_failure_bb = saved_null_failure_bb;
            _union_failure_bb = saved_union_failure_bb;
            _builder->CreateBr(then_block);
        } else if(std::dynamic_pointer_cast<pointer_type>(var_type)
               || std::dynamic_pointer_cast<owner_type>(var_type)
               || std::dynamic_pointer_cast<view_type>(var_type)) {
            // Pointer/owner/view: explicit null-check → soft-fail
            _null_failure_bb = saved_null_failure_bb;
            _union_failure_bb = saved_union_failure_bb;
            auto var_it = _context->_variables.find(stmt.get_cond_var());
            llvm::AllocaInst* alloca = var_it->second;
            auto& llvm_ctx = _builder->getContext();
            auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
            llvm::Value* loaded = _builder->CreateLoad(ptr_ty, alloca, "if_cond_ptr_load");
            auto* test_value = _builder->CreateICmpNE(loaded,
                llvm::ConstantPointerNull::get(ptr_ty), "if_cond_ne_null");

            emit_expression_temporaries_cleanup(get_statement_debug_lexeme(stmt));

            set_debug_location(if_lexeme);
            if(has_else) {
                _builder->CreateCondBr(test_value, then_block, else_block);
            } else {
                _builder->CreateCondBr(test_value, then_block, cont_block);
            }
        } else {
            _null_failure_bb = saved_null_failure_bb;
            _union_failure_bb = saved_union_failure_bb;

            // Generate bool cast from the variable value (primitive, aggregate, etc.)
            auto var_it = _context->_variables.find(stmt.get_cond_var());
            llvm::AllocaInst* alloca = var_it->second;

            llvm::Value* test_value = nullptr;
            if(auto prim_type = std::dynamic_pointer_cast<primitive_type>(var_type)) {
                llvm::Type* llvm_t = _context->get_llvm_type(var_type);
                llvm::Value* loaded = _builder->CreateLoad(llvm_t, alloca, "if_cond_load");
                if(prim_type->is_float()) {
                    test_value = _builder->CreateFCmpONE(loaded,
                        llvm::ConstantFP::get(llvm_t, 0.0), "if_cond_ne_zero");
                } else {
                    test_value = _builder->CreateICmpNE(loaded,
                        llvm::ConstantInt::get(llvm_t, 0), "if_cond_ne_zero");
                }
            } else if(auto en_type = std::dynamic_pointer_cast<enum_type>(var_type)) {
                llvm::Type* llvm_t = _context->get_llvm_type(var_type);
                llvm::Value* loaded = _builder->CreateLoad(llvm_t, alloca, "if_cond_enum_load");
                test_value = _builder->CreateICmpNE(loaded,
                    llvm::ConstantInt::get(llvm_t, 0), "if_cond_enum_ne_zero");
            } else if(auto st_type = std::dynamic_pointer_cast<struct_type>(var_type)) {
                auto agg = st_type->get_struct();
                auto funcs = agg->get_functions("__operator_cv_bool");
                if(!funcs.empty()) {
                    auto cast_fn = funcs[0];
                    auto fn_it = _context->_functions.find(cast_fn);
                    if(fn_it != _context->_functions.end()) {
                        auto receiver = project_redirect_receiver(*_builder, alloca, *cast_fn,
                            _context->module().getDataLayout());
                        test_value = create_call_or_invoke(
                            fn_it->second->getFunctionType(), fn_it->second, {receiver}, "if_cond_bool_cast");
                    }
                }
            }

            if(!test_value) {
                test_value = _builder->getTrue();
            }

            emit_expression_temporaries_cleanup(get_statement_debug_lexeme(stmt));

            set_debug_location(if_lexeme);
            if (has_else) {
                _builder->CreateCondBr(test_value, then_block, else_block);
            } else {
                auto* test_failed_bb = llvm::BasicBlock::Create(**_context, "if-test-failed", func);
                _builder->CreateCondBr(test_value, then_block, test_failed_bb);
                _builder->SetInsertPoint(test_failed_bb);
                emit_scope_variable_cleanup(cond_cleanup_vars, "if_cond_var_cleanup", true);
                _builder->CreateBr(fail_dest);
            }
        }
    } else {
        // =====================================================================
        // Classic form: if(expr) — no cond vars
        // =====================================================================
        _null_failure_bb = fail_dest;
        _union_failure_bb = saved_union_failure_bb;

        _value = nullptr;
        stmt.get_test_expr()->accept(*this);
        auto test_value = _value;
        _value = nullptr;

        _null_failure_bb = saved_null_failure_bb;
        _union_failure_bb = saved_union_failure_bb;

        emit_expression_temporaries_cleanup(get_statement_debug_lexeme(stmt));

        set_debug_location(if_lexeme);
        if(has_else) {
            _builder->CreateCondBr(test_value, then_block, else_block);
        } else {
            _builder->CreateCondBr(test_value, then_block, cont_block);
        }
    }

    // Step 6: Visit then-block, emit cleanup for cond vars, emit branch to merge
    set_debug_location(get_statement_debug_lexeme(stmt));
    _builder->SetInsertPoint(then_block);
    if (has_cond_var) {
        _cleanup_vars_stack.push(stmt.get_cond_vars());
        _cleanup_scope_depth_stack.push(_lpad_depth_counter);
    }

    stmt.get_then_stmt()->accept(*this);
    if(has_cond_var) {
        _cleanup_vars_stack.pop();
        _cleanup_scope_depth_stack.pop();
    }
    if (!_builder->GetInsertBlock()->getTerminator()) {
        emit_scope_variable_cleanup(cond_cleanup_vars, "if_cond_var_cleanup", true);
        set_debug_location(if_lexeme);
        _builder->CreateBr(cont_block);
    }

    // A classic non-addressor condition remains live in the else branch.
    // Pattern soft-fail/test paths have already cleaned their condition vars.
    const bool cond_live_in_else = is_single_softfail
        && !type::is_any_indirection(type::canonical(
            type::remove_const(type::canonical(stmt.get_cond_var()->get_type()))));
    if (has_else) {
        std::optional<cleanup_lpad_context> suspended_cleanup;
        if (!cond_live_in_else && !cond_cleanup_vars.empty()) {
            suspended_cleanup = _cleanup_lpad_stack.top();
            _cleanup_lpad_stack.pop();
        }
        if (auto ast_if = stmt.get_ast_if_else_stmt(); ast_if && ast_if->else_kw) {
            set_debug_location(lex::any_lexeme{*ast_if->else_kw});
        } else {
            set_debug_location(if_lexeme);
        }
        func->insert(func->end(), else_block);
        _builder->SetInsertPoint(else_block);
        if (cond_live_in_else) {
            _cleanup_vars_stack.push(stmt.get_cond_vars());
            _cleanup_scope_depth_stack.push(_lpad_depth_counter);
        }
        stmt.get_else_stmt()->accept(*this);
        if (cond_live_in_else) {
            _cleanup_vars_stack.pop();
            _cleanup_scope_depth_stack.pop();
        }
        if (!_builder->GetInsertBlock()->getTerminator()) {
            if (cond_live_in_else) {
                emit_scope_variable_cleanup(cond_cleanup_vars, "if_cond_var_cleanup", true);
            }
            if (auto ast_if = stmt.get_ast_if_else_stmt(); ast_if && ast_if->else_kw) {
                set_debug_location(lex::any_lexeme{*ast_if->else_kw});
            } else {
                set_debug_location(if_lexeme);
            }
            _builder->CreateBr(cont_block);
        }
        if (suspended_cleanup) _cleanup_lpad_stack.push(*suspended_cleanup);
    }

    if (!cond_cleanup_vars.empty()) {
        auto ctx = _cleanup_lpad_stack.top();
        _cleanup_lpad_stack.pop();
        auto& llvm_ctx = _context->llvm_context();
        auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
        auto* i32_ty = _builder->getInt32Ty();
        auto* lpad_type = llvm::StructType::get(llvm_ctx, {ptr_ty, i32_ty});

        func->insert(func->end(), ctx.lpad_bb);
        _builder->SetInsertPoint(ctx.lpad_bb);
        const bool has_local_handler = !_landing_pad_stack.empty() && _landing_pad_stack.top().has_handler;
        auto* lpad = _builder->CreateLandingPad(lpad_type, has_local_handler ? 1 : 0, "if_cond_exception");
        lpad->setCleanup(true);
        if (has_local_handler) lpad->addClause(llvm::ConstantPointerNull::get(ptr_ty));
        _builder->CreateStore(_builder->CreateExtractValue(lpad, 0), _exc_ptr_slot);
        _builder->CreateStore(_builder->CreateExtractValue(lpad, 1), _exc_sel_slot);
        _builder->CreateBr(ctx.cleanup_code_bb);

        func->insert(func->end(), ctx.cleanup_code_bb);
        _builder->SetInsertPoint(ctx.cleanup_code_bb);
        auto pending_metadata = save_pending_exception_metadata();
        emit_scope_variable_cleanup(cond_cleanup_vars, "if_cond_unwind", true);
        restore_pending_exception_metadata(pending_metadata);
        if (ctx.continuation == cleanup_lpad_context::CHAIN_TO_OUTER_CLEANUP) {
            _builder->CreateBr(ctx.chain_target_bb);
        } else {
            auto* exc = _builder->CreateLoad(ptr_ty, _exc_ptr_slot);
            auto* sel = _builder->CreateLoad(i32_ty, _exc_sel_slot);
            if (ctx.continuation == cleanup_lpad_context::CHAIN_TO_CATCH_DISPATCH) {
                if (ctx.catch_exc_alloca) _builder->CreateStore(exc, ctx.catch_exc_alloca);
                if (ctx.catch_exc_sel_alloca) _builder->CreateStore(sel, ctx.catch_exc_sel_alloca);
                _builder->CreateBr(ctx.chain_target_bb);
            } else {
                auto* resume = _builder->CreateInsertValue(llvm::UndefValue::get(lpad_type), exc, 0);
                resume = _builder->CreateInsertValue(resume, sel, 1);
                _builder->CreateResume(resume);
            }
        }
    }

    // Step 8: Set insertion point to merge block
    func->insert(func->end(), cont_block);
    _builder->SetInsertPoint(cont_block);
}

//
// Switch, case and default
//

void symbol_resolver::visit_switch_statement(switch_statement& stmt)
{
    for(auto& var : stmt.get_cond_vars()) {
        var->accept(*this);
    }
    // An omitted selector is bound to the final header variable by the type-reference resolver.
    if(!stmt.is_selector_omitted()) {
        stmt.get_selector_expr()->accept(*this);
    }
    stmt.rebuild_binding_scopes();
    stmt.get_body_stmt()->accept(*this);
}

/** Reading of an ambiguous 'case a : T : stmt' label name. */
enum class label_name_kind { value, runtime, undecided };

/**
 * Classifies the symbol of an ambiguous label. Enum entries are values. A parameter or a non-const variable is
 * never a constant. A const variable is a value only once the type resolution folded its initializer (the
 * authoritative constant evaluation), so it is undecided until then.
 */
static label_name_kind classify_label_symbol(const symbol_expression& sym, bool folded)
{
    if (sym.is_enum_entry()) return label_name_kind::value;
    auto var = sym.get_variable_def();
    if (!var || !var->is_const() || std::dynamic_pointer_cast<parameter>(var)) return label_name_kind::runtime;
    if (var->is_constant()) return label_name_kind::value;
    return folded ? label_name_kind::runtime : label_name_kind::undecided;
}

void symbol_resolver::visit_case_statement(case_statement& stmt)
{
    if (stmt.get_value_expr()) {
        // A bare name may be a type: leave it unresolved and let the type resolution decide.
        const bool saved = _defer_unresolved_symbols;
        _defer_unresolved_symbols = stmt.get_label_type() != nullptr;
        try {
            stmt.get_value_expr()->accept(*this);
        } catch (...) {
            _defer_unresolved_symbols = saved;
            throw;
        }
        _defer_unresolved_symbols = saved;
    }
    if (stmt.get_alternative()) {
        // 'case a : T : stmt' read as a label 'a' followed by the declaration 'T : stmt' or as a binding 'a' to
        // the type 'T': the label reading holds when 'a' names an existing value or type.
        bool existing = false;
        if (auto sym = std::dynamic_pointer_cast<symbol_expression>(stmt.get_value_expr())) {
            auto elem = sym->shared_as<element>();
            const auto text = sym->get_name().to_string();
            if (sym->is_resolved()) {
                const auto kind = classify_label_symbol(*sym, false);
                if (kind == label_name_kind::undecided) {
                    // Neither reading is resolved yet: the type reference resolver decides once constants are folded.
                    stmt.defer_decision();
                    return;
                }
                existing = kind == label_name_kind::value;
            } else {
                existing = scope_lookup::lookup_structure_or_import(_unit, _context, elem, text)
                    || scope_lookup::lookup_enumeration(elem, text)
                    || scope_lookup::lookup_alias(elem, sym->get_name());
            }
        }
        if (existing) {
            stmt.drop_alternative();
        } else {
            stmt.adopt_alternative();
            if (auto sw = stmt.get_switch()) sw->rebuild_binding_scopes();
        }
    }
    stmt.get_nested_stmt()->accept(*this);
}

void symbol_resolver::visit_default_statement(default_statement& stmt)
{
    stmt.get_nested_stmt()->accept(*this);
}

namespace {

/** Integral shape of a switch selector: a primitive integer/bool/char, possibly through an enum. */
struct switch_selector_info {
    std::shared_ptr<primitive_type> prim;
    std::shared_ptr<enumeration> enum_def;
};

std::optional<switch_selector_info> classify_switch_selector(std::shared_ptr<type> t)
{
    // Strip const and references, then aliases, then const again.
    for (int guard = 0; t && guard < 16; ++guard) {
        t = type::remove_const(t);
        if (auto ref = std::dynamic_pointer_cast<reference_type>(t)) {
            t = ref->get_subtype();
        } else {
            break;
        }
    }
    t = type::remove_const(type::canonical(t));
    if (auto prim = std::dynamic_pointer_cast<primitive_type>(t)) {
        if (prim->is_float()) return std::nullopt;
        return switch_selector_info{prim, nullptr};
    }
    if (auto en = std::dynamic_pointer_cast<enum_type>(t)) {
        if (en->is_object_backed() || !en->get_underlying_type() || en->get_underlying_type()->is_float()) return std::nullopt;
        return switch_selector_info{en->get_underlying_type(), en->get_enumeration()};
    }
    return std::nullopt;
}

/** True when the statement, once its case/default labels are unwrapped, declares a local variable. */
bool declares_local_variable(std::shared_ptr<statement> stmt)
{
    while(stmt) {
        if(std::dynamic_pointer_cast<variable_statement>(stmt)) return true;
        if(auto c = std::dynamic_pointer_cast<case_statement>(stmt)) stmt = c->get_nested_stmt();
        else if(auto d = std::dynamic_pointer_cast<default_statement>(stmt)) stmt = d->get_nested_stmt();
        else return false;
    }
    return false;
}

/** True when jumping to the label bypasses no initialization nor enters a try body (into_try tells which). */
bool jump_target_check(const std::shared_ptr<statement>& label, const std::shared_ptr<switch_statement>& sw,
                       bool& into_try)
{
    into_try = false;
    std::shared_ptr<statement> child = label;
    for (auto cur = label->get_parent_stmt(); cur && cur != sw; child = cur, cur = cur->get_parent_stmt()) {
        if (std::dynamic_pointer_cast<try_catch_statement>(cur) || std::dynamic_pointer_cast<catch_clause>(cur)) {
            into_try = true;
            return false;
        }
        if (auto blk = std::dynamic_pointer_cast<block>(cur)) {
            // Variables of a block are always direct children, initialized in order.
            for (auto& sibling : blk->get_statements()) {
                if (sibling == child) break;
                if (declares_local_variable(sibling)) return false;
            }
        } else if (auto for_stmt = std::dynamic_pointer_cast<for_statement>(cur)) {
            if (child == for_stmt->get_nested_stmt() && for_stmt->get_decl_stmt()) return false;
        } else if (auto foreach_stmt = std::dynamic_pointer_cast<foreach_statement>(cur)) {
            if (child == foreach_stmt->get_nested_stmt()) return false;
        } else if (auto if_stmt = std::dynamic_pointer_cast<if_else_statement>(cur)) {
            if (if_stmt->has_cond_var() && (child == if_stmt->get_then_stmt() || child == if_stmt->get_else_stmt())) return false;
        }
    }
    return true;
}

} // namespace

void type_reference_resolver::resolve_case_label_type(case_statement& label, bool bare_name)
{
    auto label_lexeme = lex::any_lexeme(label.get_ast_case_stmt()->case_kw);
    auto label_type = label.get_label_type();
    if(label_type && !type::is_resolved(label_type)) {
        const element* scope_elem = !_function_stack.empty()
            ? static_cast<const element*>(_function_stack.back().get())
            : static_cast<const element*>(_unit.get_root_namespace().get());
        std::shared_ptr<type> resolved;
        if(scope_elem) {
            resolved = resolve_type_chain(label_type, scope_elem);
        }
        if(!resolved || type::contains_unresolved(resolved)) {
            resolved = _context->resolve_type(label_type);
        }
        if(!resolved || !type::is_resolved(resolved) || type::contains_unresolved(resolved)) {
            if(bare_name) {
                // Keeps the historical diagnostic of an unknown name in a case label.
                throw_error(static_cast<unsigned int>(k::diag::symbol_diag::ERR_UNRESOLVED_IDENTIFIER),
                    label_lexeme, "Undefined symbol '{}': no variable, parameter, function or type with this name is visible in the current scope",
                    {label_type->to_string()});
            }
            throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_TYPE_UNRESOLVED),
                label_lexeme, "Cannot resolve the type of case label: '{}' is not a known type",
                {label_type->to_string()});
        }
        label_type = resolved;
        label.set_label_type(label_type);
    }
}

namespace {

/** Classify how a type label is tested against a selector of the given static type. */
case_statement::type_match classify_type_match(const std::shared_ptr<type>& selector_type,
                                               const std::shared_ptr<type>& label_type)
{
    // Split an indirection into its pointee and whether it may be null; false for a plain type.
    auto decompose = [](const std::shared_ptr<type>& t, std::shared_ptr<type>& pointee, bool& nullable) -> bool {
        if(auto ref = std::dynamic_pointer_cast<reference_type>(t)) {
            pointee = ref->get_referenced_type(); nullable = false; return true;
        }
        if(auto ptr = std::dynamic_pointer_cast<pointer_type>(t)) {
            pointee = ptr->get_pointed_type(); nullable = true; return true;
        }
        if(auto lnk = std::dynamic_pointer_cast<link_type>(t)) {
            pointee = lnk->get_linked_type(); nullable = false; return true;
        }
        if(auto view = std::dynamic_pointer_cast<view_type>(t)) {
            pointee = view->get_viewed_type(); nullable = true; return true;
        }
        if(auto drn = std::dynamic_pointer_cast<drain_type>(t)) {
            pointee = drn->get_drained_type(); nullable = false; return true;
        }
        return false;
    };
    auto plain = [](const std::shared_ptr<type>& t) { return type::remove_const(type::canonical(t)); };
    auto is_const_pointee = [](const std::shared_ptr<type>& t) {
        return type::is_const(t) || type::is_const(type::canonical(t));
    };
    // Owners and drains are never moved nor converted by a type test.
    auto is_ownership = [](const std::shared_ptr<type>& t) { return type::is_owner(t) || type::is_drain(t); };

    auto sel = plain(selector_type);
    std::shared_ptr<type> sel_pointee;
    bool sel_nullable = false;
    const bool sel_indirect = decompose(sel, sel_pointee, sel_nullable);
    if(!sel_indirect) {
        sel_pointee = sel;
    }
    const bool sel_value_struct = !sel_indirect && std::dynamic_pointer_cast<struct_type>(sel);
    const bool sel_is_drain = std::dynamic_pointer_cast<drain_type>(sel) != nullptr;
    // A callable is converted as a value: through a reference or directly, never through a pointer.
    const bool sel_callable_value = !sel_indirect || std::dynamic_pointer_cast<reference_type>(sel);
    // The slot of an owner variable: its pointer can be observed without moving it.
    const bool sel_owner_slot = std::dynamic_pointer_cast<reference_type>(sel) && type::is_owner(plain(sel_pointee));

    auto tgt = plain(label_type);
    std::shared_ptr<type> tgt_pointee;
    bool tgt_nullable = false;
    if(!decompose(tgt, tgt_pointee, tgt_nullable)) {
        // A bare type is the reference to that type.
        tgt_pointee = tgt;
    }

    const bool tgt_is_drain = std::dynamic_pointer_cast<drain_type>(tgt) != nullptr;
    const bool tgt_reference_or_drain = tgt == tgt_pointee || tgt_is_drain
        || std::dynamic_pointer_cast<reference_type>(tgt) != nullptr;
    const bool tgt_callable_value = tgt == tgt_pointee || std::dynamic_pointer_cast<reference_type>(tgt);

    auto src_core = plain(sel_pointee);
    auto tgt_core = plain(tgt_pointee);
    auto selector_pointee_for_const = sel_pointee;

    case_statement::type_match match;
    match.target_nullable = tgt_nullable;
    match.source_nullable = sel_nullable;
    // A type test never converts nor constructs: labels the selector cannot be cast to never match.
    auto no_match = [&]() { match.kind = case_statement::type_match_kind::never; };
    bool decided = false;
    if(sel_owner_slot) {
        const bool owner_identity = src_core == tgt_core || src_core->to_string() == tgt_core->to_string();
        if(owner_identity) {
            match.kind = case_statement::type_match_kind::always;
            decided = true;
        } else if(is_ownership(tgt_core)) {
            // Transferring ownership would move the owned object: never done by a type test.
            no_match();
            decided = true;
        } else {
            // Observe the owned object through a non-moving read of the owner slot, as the cast to
            // an observer does.
            auto owned = std::dynamic_pointer_cast<owner_type>(src_core)->get_owned_type();
            selector_pointee_for_const = owned;
            src_core = plain(owned);
            match.source_nullable = true;
            match.load_owner = true;
        }
    }
    const bool identical = src_core == tgt_core || src_core->to_string() == tgt_core->to_string();
    auto src_st = std::dynamic_pointer_cast<struct_type>(src_core);
    auto tgt_st = std::dynamic_pointer_cast<struct_type>(tgt_core);
    auto src_ct = std::dynamic_pointer_cast<callable_type>(src_core);
    auto tgt_ct = std::dynamic_pointer_cast<callable_type>(tgt_core);
    if(decided) {
        // Already classified as an owner identity or an ownership transfer.
    } else if(tgt_is_drain && !sel_is_drain) {
        no_match(); // Only a drain grants the permission to drain.
    } else if(sel_is_drain && !identical
              && !(tgt_reference_or_drain && src_st && tgt_st && src_st->get_struct() && tgt_st->get_struct()
                   && src_st->get_struct()->is_derived_from(tgt_st->get_struct()))) {
        // A drain converts to a pointer, link or view of the same type only; only a reference or a drain
        // can also be a struct upcast. A downcast of a drain is never tested.
        no_match();
    } else if(identical) {
        match.kind = case_statement::type_match_kind::always;
        if(src_st && tgt_st) {
            match.source_struct = src_st;
            match.target_struct = tgt_st;
        }
    } else if(src_st && tgt_st) {
        auto src_agg = src_st->get_struct();
        auto tgt_agg = tgt_st->get_struct();
        if(!src_agg || !tgt_agg) {
            no_match(); // A union only matches itself.
        } else if(src_agg == tgt_agg || src_agg->is_derived_from(tgt_agg)) {
            match.kind = case_statement::type_match_kind::always;
            match.source_struct = src_st;
            match.target_struct = tgt_st;
        } else if((tgt_agg->is_derived_from(src_agg) && tgt_agg->has_rtti())
                  || ((src_agg->is_interface() || tgt_agg->is_interface())
                      && src_agg->has_rtti() && tgt_agg->has_rtti())) {
            match.kind = case_statement::type_match_kind::dynamic;
            match.source_struct = src_st;
            match.target_struct = tgt_st;
        } else {
            no_match();
        }
    } else if(src_ct && tgt_ct && sel_callable_value && tgt_callable_value) {
        // Callable conversions are variant: the same compatibility as a regular callable cast applies,
        // and only a conversion without adjustment matches.
        if(callable_conversion_compatible(*src_ct, *tgt_ct).ok()) {
            match.kind = case_statement::type_match_kind::always;
            match.callable_null_test = src_ct->is_nullable() && !tgt_ct->is_nullable();
        } else {
            no_match();
        }
    } else {
        no_match();
    }
    if(match.kind == case_statement::type_match_kind::dynamic && sel_value_struct) {
        // The dynamic type of a value is its static type: a derived label never matches.
        match.kind = case_statement::type_match_kind::never;
    }
    if(is_const_pointee(sel_pointee) || is_const_pointee(selector_pointee_for_const)) {
        if(!is_const_pointee(tgt_pointee)) {
            // A type test never drops const: such a label never matches.
            match.kind = case_statement::type_match_kind::never;
        }
    }
    return match;
}

} // namespace

void type_reference_resolver::classify_switch_type_labels(switch_statement& sw,
        const std::shared_ptr<type>& selector_type, const lex::any_lexeme&)
{
    for(auto& label : sw.get_case_labels()) {
        if(!label->is_type_label()) continue;
        label->set_type_match(classify_type_match(selector_type, label->get_label_type()));
    }
}

void type_reference_resolver::prepare_case_binding(case_statement& label)
{
    auto label_lexeme = lex::any_lexeme(label.get_ast_case_stmt()->case_kw);
    auto layout = label.get_binding_layout();
    if(!layout || layout->place == case_statement::binding_layout_info::placement::not_in_body) {
        throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_BINDING_PLACEMENT), label_lexeme,
            "A type-case binding label must be located in the body of its switch statement, directly or in a nested "
            "block, 'if', loop or 'try' statement, not inside an expression");
    }
    auto label_type = label.get_label_type();
    auto tgt = type::remove_const(type::canonical(label_type));
    std::shared_ptr<type> pointee;
    bool indirect = true;
    if(auto ref = std::dynamic_pointer_cast<reference_type>(tgt)) pointee = ref->get_referenced_type();
    else if(auto ptr = std::dynamic_pointer_cast<pointer_type>(tgt)) pointee = ptr->get_pointed_type();
    else if(auto lnk = std::dynamic_pointer_cast<link_type>(tgt)) pointee = lnk->get_linked_type();
    else if(auto view = std::dynamic_pointer_cast<view_type>(tgt)) pointee = view->get_viewed_type();
    else if(type::is_owner(tgt) || type::is_drain(tgt)) {
        throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_BINDING_UNSUPPORTED_TARGET), label_lexeme,
            "A type-case binding cannot take ownership: bind a pointer, link, view or reference "
            "('case name : Type* :', 'case name : Type :' for a reference)");
    } else {
        pointee = tgt;
        indirect = false;
    }
    // A binding designates the selected object: a class, struct, interface, primitive, array, union or callable.
    if(!pointee || type::is_owner(type::remove_const(type::canonical(pointee)))
       || type::is_drain(type::remove_const(type::canonical(pointee)))) {
        throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_BINDING_UNSUPPORTED_TARGET), label_lexeme,
            "A type-case binding cannot take ownership: bind a pointer, link, view or reference to a non-owner type, got '{}'",
            {label_type->to_string()});
    }
    auto var = label.get_binding_var();
    var->set_type(indirect ? label_type : std::static_pointer_cast<type>(type::make_pinned_reference(label_type)));
    var->set_const(false);
}

void type_reference_resolver::check_case_bindings(switch_statement& sw, const std::shared_ptr<type>& selector_type)
{
    using layout_t = case_statement::binding_layout_info;
    auto labels = sw.get_case_labels();
    if(std::none_of(labels.begin(), labels.end(), [](const std::shared_ptr<case_statement>& l) { return l->has_binding(); })) {
        return;
    }

    // Static labels are identified first: a label whose cast cannot fail rebuilds its object from the saved
    // selector at each entry. A binding needs the selector to designate an object.
    for(auto& label : labels) {
        label->set_object_slot(false);
        label->set_fall_store(false);
        if(!label->is_type_label()) continue;
        auto match = label->get_type_match();
        if(label->has_binding() && (!selector_type || !match)) {
            throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_BINDING_UNSUPPORTED_SELECTOR),
                lex::any_lexeme(label->get_ast_case_stmt()->case_kw),
                "A type-case binding requires a switch selector designating an object, got '{}'",
                {selector_type ? selector_type->to_string() : "<unknown>"});
        }
        // A selector read through an owner slot is observed again at each use, so it is never taken as static.
        label->set_binding_static(match && match->kind == case_statement::type_match_kind::always
            && !match->load_owner && !match->callable_null_test
            && (!match->source_nullable || match->target_nullable));
    }

    // A label nested in the statement of a binding can be jumped to directly: the binding is then rebuilt there
    // from the saved selector, which only a static binding allows.
    for(auto& label : labels) {
        auto layout = label->get_binding_layout();
        if(label->has_binding() && !label->is_binding_static() && layout
           && layout->place == layout_t::placement::label_in_body) {
            throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_BINDING_PLACEMENT),
                lex::any_lexeme(label->get_ast_case_stmt()->case_kw),
                "The statement of the type-case binding '{}' contains another label of the switch, but the cast to '{}' "
                "can fail: the binding would not be defined when that label is jumped to; "
                "the binding must be statically guaranteed (the selector type converts to it, not nullable to non-null)",
                {label->get_binding_name(), label->get_label_type()->to_string()});
        }
    }

    // 'sound' labels hold, whatever the path entering them, a pointer to the selected object in their slot
    // (or, for a null label, the selector is known to be null): the labels falling through from them can rely on it.
    std::set<const case_statement*> sound;
    std::map<const case_statement*, bool> proven_fall;
    for(auto& label : labels) {
        auto layout = label->get_binding_layout();
        const bool entered_by_dispatch_only = !layout || layout->fall_in == layout_t::entry::none;
        if(label->is_null_label()) {
            if(entered_by_dispatch_only) sound.insert(label.get());
            continue;
        }
        if(!label->is_type_label()) continue;
        if(label->is_binding_static() || entered_by_dispatch_only) {
            sound.insert(label.get());
            continue;
        }

        // Control can fall into the label from another statement: the cast must provably succeed from what the
        // preceding label proved, i.e. its saved pointer.
        auto source = layout->fall_in == layout_t::entry::from_binding ? layout->source.lock() : nullptr;
        bool proven = false;
        if(source && sound.contains(source.get())) {
            if(source->is_null_label()) {
                // Only a nullable label receives the null selector.
                proven = label->get_type_match() && label->get_type_match()->target_nullable;
            } else if(source->is_type_label() && source->get_object_type()) {
                auto fall = classify_type_match(source->get_object_type(), label->get_label_type());
                proven = fall.kind == case_statement::type_match_kind::always
                    && !fall.load_owner && !fall.callable_null_test
                    && (!fall.source_nullable || fall.target_nullable);
            }
        }
        proven_fall[label.get()] = proven;
        if(proven) {
            sound.insert(label.get());
            continue;
        }
        if(!label->has_binding()) continue;
        throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_BINDING_UNSAFE_FALLTHROUGH),
            lex::any_lexeme(label->get_ast_case_stmt()->case_kw),
            "Control can fall through into the type-case binding '{}', but the cast to '{}' cannot be proven to succeed: "
            "the selector type does not guarantee it, and the preceding type label does not either "
            "(it must convert statically: derived to base, same const-ness, not nullable to non-null, "
            "and itself entered only by the dispatch or by a proven fallthrough); "
            "end the preceding statements with 'break', 'return', 'throw' or 'continue'",
            {label->get_binding_name(), label->get_label_type()->to_string()});
    }

    // Slots: bindings, and transitively the proven non-static type labels they fall from.
    for(auto it = labels.rbegin(); it != labels.rend(); ++it) {
        auto& label = *it;
        if(label->has_binding()) label->set_object_slot(true);
        if(!label->has_object_slot() || label->is_binding_static()) continue;
        auto layout = label->get_binding_layout();
        if(!layout || layout->fall_in != layout_t::entry::from_binding) continue;
        auto found = proven_fall.find(label.get());
        if(found == proven_fall.end() || !found->second) continue;
        label->set_fall_store(true);
        if(auto source = layout->source.lock(); source && source->is_type_label()) source->set_object_slot(true);
    }
}

void type_reference_resolver::visit_switch_statement(switch_statement& stmt)
{
    auto ast = stmt.get_ast_switch_stmt();
    auto switch_lexeme = lex::any_lexeme(ast->switch_kw);
    stmt.clear_labels();
    stmt.rebuild_binding_scopes();

    // Header variables are initialized once, in order, before the selector: each one sees the previous ones.
    for(auto& var : stmt.get_cond_vars()) {
        var->accept(*this);
    }

    // Resolve the selector, evaluated once at runtime.
    if(stmt.is_selector_omitted()) {
        // The selector is a reference to the final header variable: it is never copied nor moved.
        if(stmt.get_cond_vars().empty()) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_SWITCH_STMT_NEEDS_SELECTOR), switch_lexeme,
                "'switch' statement requires a selector expression between the parentheses: 'switch (value) ...'");
        }
        stmt.set_selector_expr(symbol_expression::from_variable(stmt.get_cond_vars().back()));
    }
    auto selector = stmt.get_selector_expr();
    selector->accept(*this);
    if(!stmt.get_owner_var() && selector->get_type()
       && type::is_owner(type::canonical(type::remove_const(selector->get_type())))) {
        // A temporary owner selector is held by a hidden owner variable, destroyed when the switch ends:
        // the labels then observe the owned object without moving it.
        auto owner_var = stmt.append_owner_var("$switch_owner");
        owner_var->set_type(selector->get_type());
        owner_var->set_const(false);
        static_cast<variable_definition&>(*owner_var).set_init_expr(selector);
        owner_var->accept(*this);
        selector = symbol_expression::from_variable(owner_var);
        selector->accept(*this);
        stmt.set_selector_expr(selector);
    }
    if(!stmt.get_owner_var() && stmt.has_binding_labels() && selector->get_type()) {
        // A binding aliases the selected object: a value selector (a variable, a reference or a temporary,
        // not an indirection nor an owner) is bound once to a hidden variable, a reference for an lvalue and
        // the materialized temporary otherwise, destroyed when the switch ends. The selector is then read
        // through that variable, and the bindings refer to the variable itself rather than to a loaded copy.
        auto selector_type_now = type::remove_const(type::canonical(selector->get_type()));
        auto object_type = selector_type_now;
        if(auto ref = std::dynamic_pointer_cast<reference_type>(selector_type_now)) {
            object_type = type::remove_const(type::canonical(ref->get_subtype()));
        }
        const bool indirection = type::is_pointer(object_type) || type::is_link(object_type)
            || type::is_view(object_type) || type::is_drain(object_type);
        if(!indirection && !type::is_owner(object_type) && !type::is_null(object_type)) {
            auto hidden = stmt.append_owner_var("$switch_selector");
            hidden->set_type(selector->get_type());
            hidden->set_const(false);
            // References and values are initialised through a constructor invocation holding the selector.
            static_cast<variable_definition&>(*hidden).set_init_expr(
                constructor_invocation_expression::make_shared(hidden, {selector}));
            hidden->accept(*this);
            selector = symbol_expression::from_variable(hidden);
            selector->accept(*this);
            stmt.set_selector_expr(selector);
            auto object = symbol_expression::from_variable(hidden);
            object->accept(*this);
            stmt.set_selector_object_expr(object);
        }
    }
    auto info = classify_switch_selector(selector->get_type());
    const lex::any_lexeme selector_lexeme = selector->get_interest_lexeme() ? *selector->get_interest_lexeme() : switch_lexeme;
    if(type::is_reference(type::remove_const(selector->get_type()))) {
        // Load the referenced value, except for a referenced class/struct (the address is the selector)
        // and for non-integral values that are not indirections (rejected below).
        auto target = type::remove_const(selector->get_type());
        auto ref = std::dynamic_pointer_cast<reference_type>(target);
        auto inner = type::remove_const(type::canonical(ref->get_subtype()));
        const bool loads_indirection = type::is_pointer(inner) || type::is_link(inner) || type::is_view(inner);
        if(info || loads_indirection) {
            auto cast = adapt_type(selector, ref->get_subtype());
            if(cast && cast != selector) {
                stmt.set_selector_expr(cast);
                selector = cast;
            }
        }
    }
    const auto selector_type = selector->get_type();

    // Integral promotion: types narrower than int are promoted to int, case values
    // are converted to (and checked against) the promoted type.
    std::shared_ptr<primitive_type> promoted;
    if(info) {
        promoted = info->prim;
        auto int_prim = std::dynamic_pointer_cast<primitive_type>(_context->from_type(primitive_type::INT));
        const bool needs_promotion = int_prim && (promoted->is_boolean() || promoted->type_size() < int_prim->type_size());
        if(needs_promotion) {
            promoted = int_prim;
            auto cast = adapt_type(selector, int_prim);
            if(cast && cast != selector) {
                stmt.set_selector_expr(cast);
            }
        }
    }

    // Resolve the body; labels register themselves on this switch.
    stmt.get_body_stmt()->accept(*this);

    // 'case null' is a value label tested against pointer and view selectors.
    const auto plain_selector = type::remove_const(type::canonical(selector_type));
    const bool nullable_selector = type::is_pointer(plain_selector) || type::is_view(plain_selector);
    bool any_value_label = false;
    bool any_type_label = false;
    bool any_null_label = false;
    for(auto& label : stmt.get_case_labels()) {
        label->set_null_label(false);
        if(label->is_type_label()) {
            any_type_label = true;
            continue;
        }
        auto value_expr = label->get_value_expr();
        const bool is_null_value = (value_expr->is_constant() && value_expr->get_constant_value().is_null())
            || (value_expr->get_type() && type::is_null(value_expr->get_type()));
        if(is_null_value && nullable_selector) {
            label->set_null_label(true);
            any_null_label = true;
        } else {
            any_value_label = true;
        }
    }
    if(!info && (any_value_label || !(any_type_label || any_null_label))) {
        throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_SWITCH_SELECTOR_NOT_INTEGRAL),
            selector_lexeme,
            "Switch selector must have an integral type (integer, char, bool or integral enum) to use value cases, "
            "or a class/interface value, reference or indirection to use type cases ('case null' needs a pointer or view), got '{}'",
            {selector_type ? selector_type->to_string() : "<unknown>"});
    }

    // Classify type labels against the selector.
    if(any_type_label) {
        classify_switch_type_labels(stmt, selector_type, selector_lexeme);
        check_case_bindings(stmt, selector_type);
    }

    // Validate labels: constants, conversions, duplicates and jump targets.
    const auto prim = promoted;
    const size_t bits = !prim ? 0 : (prim->is_boolean() ? 1 : prim->type_size());
    std::map<std::string, std::shared_ptr<case_statement>> seen;
    bool seen_null = false;
    for(auto& label : stmt.get_case_labels()) {
        if(label->is_type_label()) continue;
        if(label->is_null_label()) {
            if(seen_null) {
                throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_DUPLICATE_VALUE),
                    lex::any_lexeme(label->get_ast_case_stmt()->case_kw), "Duplicate case value null in switch statement");
            }
            seen_null = true;
            continue;
        }
        auto value_expr = label->get_value_expr();
        auto label_lexeme = lex::any_lexeme(label->get_ast_case_stmt()->case_kw);
        auto value_lexeme = value_expr->get_interest_lexeme() ? *value_expr->get_interest_lexeme() : label_lexeme;

        if(!value_expr->is_constant()) {
            throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_VALUE_NOT_CONSTANT),
                value_lexeme, "Case value must be a compile-time constant expression");
        }
        const auto& cv = value_expr->get_constant_value();

        if(cv.is_enum()) {
            const auto& ev = cv.get_enum();
            if(info && info->enum_def && ev.enum_def != info->enum_def) {
                throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_VALUE_ENUM_MISMATCH),
                    value_lexeme, "Case value belongs to enum '{}' but the switch selector is of enum '{}'",
                    {ev.enum_def ? ev.enum_def->get_short_name() : "<unknown>", info->enum_def->get_short_name()});
            }
        }
        auto exact = k::model::to_apint(cv);
        if(!exact) {
            throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_VALUE_NOT_INTEGRAL),
                value_lexeme, "Case value must be an integral constant (integer, char, bool or enum entry)");
        }

        const bool target_signed = !(prim->is_boolean() || prim->is_unsigned());
        llvm::SmallString<48> value_text;
        exact->value.toString(value_text, 10, exact->is_signed);
        if(!exact->fits_in(static_cast<unsigned>(bits), target_signed)) {
            throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_VALUE_OUT_OF_RANGE),
                value_lexeme, "Case value {} is out of range of the promoted switch selector type '{}'",
                {std::string(value_text.str()), prim->to_string()});
        }

        const llvm::APInt value_bits = exact->resized(static_cast<unsigned>(bits));
        label->set_value_bits(value_bits);

        llvm::SmallString<40> key;
        value_bits.toString(key, 10, false);
        if(!seen.emplace(std::string(key.str()), label).second) {
            throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_CASE_DUPLICATE_VALUE),
                value_lexeme, "Duplicate case value {} in switch statement",
                {std::string(value_text.str())});
        }
    }

    // Jumps must not bypass initializations nor enter try/catch/finally bodies.
    auto check_jump = [&](const std::shared_ptr<statement>& label, const lex::any_lexeme& lexeme) {
        bool into_try = false;
        if(!jump_target_check(label, stmt.shared_as<switch_statement>(), into_try)) {
            if(into_try) {
                throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_SWITCH_JUMP_INTO_TRY), lexeme,
                    "Switch label cannot be located inside a try, catch or finally body of the switch: the jump would enter it");
            }
            throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_SWITCH_JUMP_BYPASSES_INIT), lexeme,
                "Switch label jumps over the initialization of a variable still in scope at the label");
        }
    };
    for(auto& label : stmt.get_case_labels()) {
        check_jump(label, lex::any_lexeme(label->get_ast_case_stmt()->case_kw));
    }
    if(auto def = stmt.get_default_label()) {
        check_jump(def, lex::any_lexeme(def->get_ast_default_stmt()->default_kw));
    }
}

void type_reference_resolver::visit_case_statement(case_statement& stmt)
{
    auto sw = stmt.get_switch();
    if(!sw) {
        throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_CASE_LABEL_NOT_IN_SWITCH),
            lex::any_lexeme(stmt.get_ast_case_stmt()->case_kw), "'case' label is not inside a switch statement of the same function");
    }
    if(stmt.get_alternative()) {
        // Only labels of instantiated bodies get here: the symbol resolver never visits them. The label reading
        // holds when the name is a resolved value or a resolvable type, otherwise the binding reading is used.
        // A label expression that is no longer a bare symbol was substituted by a template value argument.
        bool existing = stmt.get_value_expr() && !std::dynamic_pointer_cast<symbol_expression>(stmt.get_value_expr());
        if(auto sym = std::dynamic_pointer_cast<symbol_expression>(stmt.get_value_expr())) {
            existing = sym->is_resolved() && classify_label_symbol(*sym, true) == label_name_kind::value;
            if(!existing && !sym->is_resolved() && stmt.get_label_type()) {
                const element* scope_elem = !_function_stack.empty()
                    ? static_cast<const element*>(_function_stack.back().get())
                    : static_cast<const element*>(_unit.get_root_namespace().get());
                auto resolved = scope_elem ? resolve_type_chain(stmt.get_label_type(), scope_elem) : nullptr;
                existing = resolved && type::is_resolved(resolved) && !type::contains_unresolved(resolved);
            }
        }
        if(existing) {
            const bool deferred = stmt.is_decision_deferred();
            stmt.drop_alternative();
            if(deferred) {
                symbol_resolver resolver(*this, _context, _unit);
                stmt.get_nested_stmt()->accept(resolver);
                for(auto& sibling : sw->label_region(stmt)) sibling->accept(resolver);
            }
        } else {
            const bool deferred = stmt.is_decision_deferred();
            stmt.adopt_alternative();
            sw->rebuild_binding_scopes();
            symbol_resolver resolver(*this, _context, _unit);
            stmt.get_nested_stmt()->accept(resolver);
            if(deferred) {
                for(auto& sibling : sw->label_region(stmt)) sibling->accept(resolver);
            }
        }
    }
    bool bare_name = false;
    if(stmt.get_value_expr() && stmt.get_label_type()) {
        bare_name = true;
        // A bare name read both ways: a name resolved to a variable or an enum entry is a value, otherwise a type.
        auto sym = std::dynamic_pointer_cast<symbol_expression>(stmt.get_value_expr());
        if(!sym || sym->is_resolved()) {
            stmt.set_label_type(nullptr);
        } else {
            stmt.clear_value_expr();
        }
    }
    if(stmt.get_value_expr()) {
        stmt.get_value_expr()->accept(*this);
    } else {
        resolve_case_label_type(stmt, bare_name);
    }
    if(stmt.has_binding()) {
        prepare_case_binding(stmt);
    }
    sw->add_case_label(stmt.shared_as<case_statement>());
    stmt.get_nested_stmt()->accept(*this);
}

void type_reference_resolver::visit_default_statement(default_statement& stmt)
{
    auto sw = stmt.get_switch();
    if(!sw) {
        throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_LABEL_NOT_IN_SWITCH),
            lex::any_lexeme(stmt.get_ast_default_stmt()->default_kw), "'default' label is not inside a switch statement of the same function");
    }
    if(sw->get_default_label()) {
        throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_SWITCH_DUPLICATE_DEFAULT),
            lex::any_lexeme(stmt.get_ast_default_stmt()->default_kw), "Switch statement has more than one 'default' label");
    }
    sw->set_default_label(stmt.shared_as<default_statement>());
    stmt.get_nested_stmt()->accept(*this);
}

void declaration_generator::visit_switch_statement(switch_statement& stmt) {
    for(auto& var : stmt.get_cond_vars()) {
        var->accept(*this);
    }
    stmt.get_body_stmt()->accept(*this);
}

void declaration_generator::visit_case_statement(case_statement& stmt) {
    stmt.get_nested_stmt()->accept(*this);
}

void declaration_generator::visit_default_statement(default_statement& stmt) {
    stmt.get_nested_stmt()->accept(*this);
}

/**
 * Generate LLVM IR for a switch statement.
 *
 * Steps:
 *   1. Evaluate the selector once.
 *   2. Pre-create one basic block per label and emit an LLVM switch to them.
 *   3. Visit the body: each label falls through from the previous code and
 *      starts its block. Code before the first label is unreachable.
 *   4. 'break' targets the end block (pushed on the loop-exit stacks, but not
 *      on the continue ones, so 'continue' still reaches the enclosing loop).
 */
void implementation_generator::visit_switch_statement(switch_statement& stmt) {
    auto switch_lexeme = get_statement_debug_lexeme(stmt);
    set_debug_location(switch_lexeme);

    llvm::Function* func = _builder->GetInsertBlock()->getParent();

    // Header variables and a temporary owner selector (held by a hidden owner variable) are protected during
    // the whole switch, the owner being the last initialized and so the first destroyed.
    // The slots and flags are neutralized at function entry and armed as each initialization succeeds.
    auto owner_var = stmt.get_owner_var();
    std::vector<std::shared_ptr<variable_statement>> header_cleanup_vars;
    auto needs_cleanup = [&](const std::shared_ptr<variable_statement>& var) {
        auto vt = type::canonical(type::remove_const(type::canonical(var->get_type())));
        if(auto st = std::dynamic_pointer_cast<struct_type>(vt)) {
            auto agg = st->get_struct();
            auto un = agg ? nullptr : find_union_for_struct_type(_unit, st);
            return (agg && agg->get_destructor()) || (un && un->has_nontrivial_destructor_alternative());
        } else if(type::is_owner(vt) || type::is_sized_array(vt)) {
            return true;
        } else if(auto callable = std::dynamic_pointer_cast<callable_type>(vt)) {
            return callable->is_owner();
        }
        return false;
    };
    for(const auto& var : stmt.get_cond_vars()) {
        if(needs_cleanup(var)) header_cleanup_vars.push_back(var);
    }
    // The hidden selector variable: an owner, or the temporary of a value selector bound by a binding.
    if(owner_var && needs_cleanup(owner_var)) header_cleanup_vars.push_back(owner_var);

    if(!header_cleanup_vars.empty()) {
        if(!func->hasPersonalityFn()) {
            auto personality = _context->module().getOrInsertFunction(
                "__gxx_personality_v0", llvm::FunctionType::get(_builder->getInt32Ty(), true));
            func->setPersonalityFn(llvm::cast<llvm::Constant>(personality.getCallee()));
        }
        if(!_exc_ptr_slot) {
            llvm::IRBuilder<> entry(&func->getEntryBlock(), func->getEntryBlock().begin());
            _exc_ptr_slot = entry.CreateAlloca(llvm::PointerType::get(entry.getContext(), 0),
                                               nullptr, "exc_ptr_cleanup_slot");
            _exc_sel_slot = entry.CreateAlloca(entry.getInt32Ty(), nullptr, "exc_sel_cleanup_slot");
        }
        cleanup_lpad_context ctx{};
        ctx.lpad_bb = llvm::BasicBlock::Create(**_context, "switch_owner_cleanup_lpad");
        ctx.cleanup_code_bb = llvm::BasicBlock::Create(**_context, "switch_owner_cleanup_unwind");
        const unsigned cleanup_depth = _cleanup_lpad_stack.empty() ? 0 : _cleanup_lpad_stack.top().depth;
        const unsigned catch_depth = _landing_pad_stack.empty() ? 0 : _landing_pad_stack.top().depth;
        if(cleanup_depth > catch_depth) {
            ctx.continuation = cleanup_lpad_context::CHAIN_TO_OUTER_CLEANUP;
            ctx.chain_target_bb = _cleanup_lpad_stack.top().cleanup_code_bb;
        } else if(catch_depth > 0) {
            ctx.continuation = cleanup_lpad_context::CHAIN_TO_CATCH_DISPATCH;
            ctx.chain_target_bb = _landing_pad_stack.top().dispatch_bb;
            ctx.catch_exc_alloca = _landing_pad_stack.top().exc_ptr_alloca;
            ctx.catch_exc_sel_alloca = _landing_pad_stack.top().exc_sel_alloca;
        } else {
            ctx.continuation = cleanup_lpad_context::RESUME;
        }
        ctx.depth = ++_lpad_depth_counter;
        _cleanup_lpad_stack.push(ctx);

        for(const auto& var : stmt.get_cond_vars()) {
            var->accept(*this);
        }
        if(owner_var) owner_var->accept(*this);
        // Registered before _loop_cleanup_depth is captured: 'break' leaves the variables to the end of the
        // switch, while return and continue of an enclosing loop destroy them through the depth stacks.
        _cleanup_vars_stack.push(header_cleanup_vars);
        _cleanup_scope_depth_stack.push(_lpad_depth_counter);
    } else {
        for(const auto& var : stmt.get_cond_vars()) {
            var->accept(*this);
        }
        // A hidden selector variable without cleanup (the reference to a selector lvalue).
        if(owner_var) owner_var->accept(*this);
    }

    _value = nullptr;
    stmt.get_selector_expr()->accept(*this);
    llvm::Value* selector_value = _value;
    _value = nullptr;
    // The selected object itself, which a binding designates: the selector for an indirection or a reference to a
    // class, otherwise the hidden selector variable.
    llvm::Value* binding_object = selector_value;
    if(stmt.get_selector_object_expr()) {
        stmt.get_selector_object_expr()->accept(*this);
        binding_object = _value;
        _value = nullptr;
    }
    emit_expression_temporaries_cleanup(switch_lexeme);

    auto case_labels = stmt.get_case_labels();
    const bool has_type_labels = std::any_of(case_labels.begin(), case_labels.end(),
        [](const std::shared_ptr<case_statement>& label) { return label->is_type_label() || label->is_null_label(); });
    auto default_label = stmt.get_default_label();

    // Hidden slots of the type-case bindings and of the type labels they can be entered from by fallthrough,
    // neutralized from the function entry.
    for(auto& label : case_labels) {
        if(!label->has_object_slot()) continue;
        llvm::IRBuilder<> entry(&func->getEntryBlock(), func->getEntryBlock().begin());
        auto* ptr_ty = llvm::PointerType::get(entry.getContext(), 0);
        auto* slot = entry.CreateAlloca(ptr_ty, nullptr, "case.object." + std::to_string(_case_binding_slots.size()));
        entry.CreateStore(llvm::ConstantPointerNull::get(ptr_ty), slot);
        _case_binding_slots[label.get()] = slot;
    }
    _switch_binding_objects.push_back(binding_object);

    llvm::BasicBlock* end_block = llvm::BasicBlock::Create(**_context, "switch-end");
    llvm::BasicBlock* default_block = default_label ? llvm::BasicBlock::Create(**_context, "switch-default") : end_block;

    std::map<const statement*, llvm::BasicBlock*> label_blocks;
    if(default_label) label_blocks[default_label.get()] = default_block;

    set_debug_location(switch_lexeme);
    if(!has_type_labels) {
        auto* switch_inst = _builder->CreateSwitch(selector_value, default_block, case_labels.size());
        for(auto& label : case_labels) {
            auto* block = llvm::BasicBlock::Create(**_context, "switch-case");
            label_blocks[label.get()] = block;
            switch_inst->addCase(llvm::ConstantInt::get(**_context, *label->get_value_bits()), block);
        }
    } else {
        // Labels are tested one after the other, in source order: the first match wins.
        for(auto& label : case_labels) {
            label_blocks[label.get()] = llvm::BasicBlock::Create(**_context, "switch-case");
        }
        if(case_labels.empty()) {
            _builder->CreateBr(default_block);
        }
        for(size_t i = 0; i < case_labels.size(); ++i) {
            auto& label = case_labels[i];
            const bool last = i + 1 == case_labels.size();
            llvm::Value* matched = nullptr;
            if(label->is_null_label()) {
                matched = _builder->CreateICmpEQ(selector_value,
                    llvm::ConstantPointerNull::get(llvm::PointerType::get(**_context, 0)), "switch-null-test");
            } else if(label->is_type_label()) {
                llvm::Value* adjusted = nullptr;
                const bool has_slot = _case_binding_slots.contains(label.get());
                matched = emit_case_type_test(*label->get_type_match(), selector_value, switch_lexeme,
                                              has_slot ? &adjusted : nullptr, binding_object);
                if(has_slot && adjusted) {
                    // Saved before the branch: only read once the label is entered.
                    _builder->CreateStore(adjusted, _case_binding_slots[label.get()]);
                }
            } else {
                matched = _builder->CreateICmpEQ(selector_value,
                    llvm::ConstantInt::get(**_context, *label->get_value_bits()), "switch-value-test");
            }
            llvm::BasicBlock* next_block = last ? default_block
                : llvm::BasicBlock::Create(**_context, "switch-test");
            _builder->CreateCondBr(matched, label_blocks[label.get()], next_block);
            if(!last) {
                func->insert(func->end(), next_block);
                _builder->SetInsertPoint(next_block);
            }
        }
    }

    // Code located before the first label is unreachable.
    llvm::BasicBlock* dead_block = llvm::BasicBlock::Create(**_context, "switch-unreachable");
    func->insert(func->end(), dead_block);
    _builder->SetInsertPoint(dead_block);

    _switch_label_blocks.push_back({});
    _switch_label_blocks.back() = label_blocks;
    _switch_placed_labels.push_back({});

    _loop_exit_blocks.push(end_block);
    _loop_cleanup_depth.push(_cleanup_vars_stack.size());
    _loop_finally_depth.push(_finally_stack.size());

    stmt.get_body_stmt()->accept(*this);

    _loop_finally_depth.pop();
    _loop_cleanup_depth.pop();
    _loop_exit_blocks.pop();

    // Labels never reached by the body traversal still need a valid block.
    for(auto& [label, block] : _switch_label_blocks.back()) {
        if(_switch_placed_labels.back().contains(label)) continue;
        if(!_builder->GetInsertBlock()->getTerminator()) _builder->CreateBr(block);
        func->insert(func->end(), block);
        _builder->SetInsertPoint(block);
    }
    _switch_placed_labels.pop_back();
    _switch_label_blocks.pop_back();
    _switch_binding_objects.pop_back();

    if(!_builder->GetInsertBlock()->getTerminator()) {
        set_debug_location(switch_lexeme);
        _builder->CreateBr(end_block);
    }
    func->insert(func->end(), end_block);
    _builder->SetInsertPoint(end_block);

    if(!header_cleanup_vars.empty()) {
        // End of the switch: convergence of the normal exit, the fallthrough and 'break'.
        emit_scope_variable_cleanup(_cleanup_vars_stack.top(), "switch_owner_cleanup", true);
        _cleanup_vars_stack.pop();
        _cleanup_scope_depth_stack.pop();

        auto ctx = _cleanup_lpad_stack.top();
        _cleanup_lpad_stack.pop();
        auto* after_block = llvm::BasicBlock::Create(**_context, "switch-owner-released", func);
        _builder->CreateBr(after_block);

        auto& llvm_ctx = _context->llvm_context();
        auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
        auto* i32_ty = _builder->getInt32Ty();
        auto* lpad_type = llvm::StructType::get(llvm_ctx, {ptr_ty, i32_ty});

        func->insert(func->end(), ctx.lpad_bb);
        _builder->SetInsertPoint(ctx.lpad_bb);
        const bool has_local_handler = !_landing_pad_stack.empty() && _landing_pad_stack.top().has_handler;
        auto* lpad = _builder->CreateLandingPad(lpad_type, has_local_handler ? 1 : 0, "switch_owner_exception");
        lpad->setCleanup(true);
        if(has_local_handler) lpad->addClause(llvm::ConstantPointerNull::get(ptr_ty));
        _builder->CreateStore(_builder->CreateExtractValue(lpad, 0), _exc_ptr_slot);
        _builder->CreateStore(_builder->CreateExtractValue(lpad, 1), _exc_sel_slot);
        _builder->CreateBr(ctx.cleanup_code_bb);

        func->insert(func->end(), ctx.cleanup_code_bb);
        _builder->SetInsertPoint(ctx.cleanup_code_bb);
        auto pending_metadata = save_pending_exception_metadata();
        emit_scope_variable_cleanup(header_cleanup_vars, "switch_owner_unwind", true);
        restore_pending_exception_metadata(pending_metadata);
        if(ctx.continuation == cleanup_lpad_context::CHAIN_TO_OUTER_CLEANUP) {
            _builder->CreateBr(ctx.chain_target_bb);
        } else {
            auto* exc = _builder->CreateLoad(ptr_ty, _exc_ptr_slot);
            auto* sel = _builder->CreateLoad(i32_ty, _exc_sel_slot);
            if(ctx.continuation == cleanup_lpad_context::CHAIN_TO_CATCH_DISPATCH) {
                if(ctx.catch_exc_alloca) _builder->CreateStore(exc, ctx.catch_exc_alloca);
                if(ctx.catch_exc_sel_alloca) _builder->CreateStore(sel, ctx.catch_exc_sel_alloca);
                _builder->CreateBr(ctx.chain_target_bb);
            } else {
                auto* resume = _builder->CreateInsertValue(llvm::UndefValue::get(lpad_type), exc, 0);
                resume = _builder->CreateInsertValue(resume, sel, 1);
                _builder->CreateResume(resume);
            }
        }
        _builder->SetInsertPoint(after_block);
    }
}

llvm::Value* implementation_generator::emit_binding_upcast(llvm::Value* ptr, const std::shared_ptr<struct_type>& src,
                                                            const std::shared_ptr<struct_type>& tgt, bool nullable)
{
    auto src_agg = src ? src->get_struct() : nullptr;
    auto tgt_agg = tgt ? tgt->get_struct() : nullptr;
    if(!src_agg || !tgt_agg || src_agg == tgt_agg) return ptr;

    auto& llvm_ctx = _builder->getContext();
    if(!nullable) {
        return emit_class_upcast(_builder.get(), _context.get(), src_agg.get(), src.get(), tgt_agg.get(), ptr);
    }
    auto* func = _builder->GetInsertBlock()->getParent();
    auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
    auto* null_ptr = llvm::ConstantPointerNull::get(ptr_ty);
    auto* entry_block = _builder->GetInsertBlock();
    auto* up_block = llvm::BasicBlock::Create(llvm_ctx, "switch-upcast", func);
    auto* done_block = llvm::BasicBlock::Create(llvm_ctx, "switch-upcast-done", func);
    _builder->CreateCondBr(_builder->CreateICmpEQ(ptr, null_ptr, "switch-upcast-null"), done_block, up_block);
    _builder->SetInsertPoint(up_block);
    auto* up = emit_class_upcast(_builder.get(), _context.get(), src_agg.get(), src.get(), tgt_agg.get(), ptr);
    auto* up_end = _builder->GetInsertBlock();
    _builder->CreateBr(done_block);
    _builder->SetInsertPoint(done_block);
    auto* result = _builder->CreatePHI(ptr_ty, 2, "switch-upcast-result");
    result->addIncoming(null_ptr, entry_block);
    result->addIncoming(up, up_end);
    return result;
}

/**
 * Emit the run-time test of a type label; the result is an i1 telling whether the selector matches.
 * When requested, 'adjusted' receives the pointer to the label type object (null when the test fails).
 */
llvm::Value* implementation_generator::emit_case_type_test(const case_statement::type_match& match,
                                                           llvm::Value* selector_value,
                                                           const lex::opt_any_lexeme& lexeme,
                                                           llvm::Value** adjusted,
                                                           llvm::Value* object)
{
    // The selected object: the selector itself unless a binding designates a hidden selector variable.
    if(!object) object = selector_value;
    auto& llvm_ctx = _builder->getContext();
    auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
    auto* null_ptr = llvm::ConstantPointerNull::get(ptr_ty);

    if(match.kind == case_statement::type_match_kind::never) {
        if(adjusted) *adjusted = null_ptr;
        return llvm::ConstantInt::getFalse(llvm_ctx);
    }
    if(match.kind == case_statement::type_match_kind::always) {
        // The cast is statically valid: only a null selector can fail it.
        if(match.callable_null_test) {
            auto* fn_ptr = extract_fn(*_builder, selector_value);
            if(adjusted) *adjusted = object;
            return _builder->CreateICmpNE(fn_ptr, null_ptr, "switch-callable-nonnull");
        }
        if(adjusted) {
            // The owner slot is read without moving the owned object.
            llvm::Value* designated = match.load_owner
                ? _builder->CreateLoad(ptr_ty, selector_value, "switch-owner-ptr") : object;
            *adjusted = emit_binding_upcast(designated, match.source_struct, match.target_struct, match.source_nullable);
        }
        if(!match.source_nullable || match.target_nullable) {
            return llvm::ConstantInt::getTrue(llvm_ctx);
        }
        if(match.load_owner) {
            selector_value = _builder->CreateLoad(ptr_ty, selector_value, "switch-owner-ptr");
        }
        return _builder->CreateICmpNE(selector_value, null_ptr, "switch-type-nonnull");
    }
    if(match.load_owner) {
        selector_value = _builder->CreateLoad(ptr_ty, selector_value, "switch-owner-ptr");
    }

    if(!match.source_nullable) {
        auto* result = emit_rtti_adjust_call(match.source_struct, match.target_struct, selector_value, lexeme);
        if(adjusted) *adjusted = result;
        return _builder->CreateICmpNE(result, null_ptr, "switch-type-match");
    }

    // A null selector matches only a nullable label type: the runtime helper is not called.
    auto* func = _builder->GetInsertBlock()->getParent();
    auto* entry_block = _builder->GetInsertBlock();
    auto* call_block = llvm::BasicBlock::Create(llvm_ctx, "switch-type-call", func);
    auto* done_block = llvm::BasicBlock::Create(llvm_ctx, "switch-type-done", func);
    auto* is_null = _builder->CreateICmpEQ(selector_value, null_ptr, "switch-type-null");
    _builder->CreateCondBr(is_null, done_block, call_block);

    _builder->SetInsertPoint(call_block);
    auto* cast_result = emit_rtti_adjust_call(match.source_struct, match.target_struct, selector_value, lexeme);
    auto* matched = _builder->CreateICmpNE(cast_result, null_ptr, "switch-type-match");
    auto* call_end = _builder->GetInsertBlock();
    _builder->CreateBr(done_block);

    _builder->SetInsertPoint(done_block);
    auto* result = _builder->CreatePHI(llvm::Type::getInt1Ty(llvm_ctx), 2, "switch-type-result");
    result->addIncoming(llvm::ConstantInt::getBool(llvm_ctx, match.target_nullable), entry_block);
    result->addIncoming(matched, call_end);
    if(adjusted) {
        auto* ptr_result = _builder->CreatePHI(ptr_ty, 2, "switch-type-adjusted");
        ptr_result->addIncoming(null_ptr, entry_block);
        ptr_result->addIncoming(cast_result, call_end);
        *adjusted = ptr_result;
    }
    return result;
}

static void enter_switch_label(llvm::IRBuilder<>& builder, llvm::LLVMContext&,
                               std::map<const statement*, llvm::BasicBlock*>& blocks,
                               std::set<const statement*>& placed, const statement* label)
{
    auto it = blocks.find(label);
    if(it == blocks.end()) return;
    llvm::Function* func = builder.GetInsertBlock()->getParent();
    if(!builder.GetInsertBlock()->getTerminator()) builder.CreateBr(it->second);
    func->insert(func->end(), it->second);
    builder.SetInsertPoint(it->second);
    placed.insert(label);
}

/** The class/struct designated by the type of a type-case binding. */
static std::shared_ptr<struct_type> binding_struct(const std::shared_ptr<type>& binding_type, bool& nullable)
{
    auto t = type::remove_const(type::canonical(binding_type));
    std::shared_ptr<type> pointee = t;
    nullable = false;
    if(auto ref = std::dynamic_pointer_cast<reference_type>(t)) pointee = ref->get_referenced_type();
    else if(auto ptr = std::dynamic_pointer_cast<pointer_type>(t)) { pointee = ptr->get_pointed_type(); nullable = true; }
    else if(auto lnk = std::dynamic_pointer_cast<link_type>(t)) pointee = lnk->get_linked_type();
    else if(auto view = std::dynamic_pointer_cast<view_type>(t)) { pointee = view->get_viewed_type(); nullable = true; }
    return std::dynamic_pointer_cast<struct_type>(type::remove_const(type::canonical(pointee)));
}

void implementation_generator::emit_case_binding_fallthrough(case_statement& label) {
    auto layout = label.get_binding_layout();
    if(!layout || layout->fall_in != case_statement::binding_layout_info::entry::from_binding) return;
    if(_builder->GetInsertBlock()->getTerminator()) return;
    auto source = layout->source.lock();
    auto dst_slot = _case_binding_slots.find(&label);
    if(!source || dst_slot == _case_binding_slots.end()) return;
    auto* ptr_ty = llvm::PointerType::get(_builder->getContext(), 0);
    if(source->is_null_label()) {
        // The proof only accepts a nullable label here: the selector is known to be null.
        _builder->CreateStore(llvm::ConstantPointerNull::get(ptr_ty), dst_slot->second);
        return;
    }
    auto src_slot = _case_binding_slots.find(source.get());
    if(src_slot == _case_binding_slots.end()) return;

    // The type resolver proved the conversion static: no run-time test, the pointer of the
    // preceding label (never the modifiable visible binding) is converted to the base subobject.
    llvm::Value* ptr = _builder->CreateLoad(ptr_ty, src_slot->second, "case.binding.fall");
    bool src_nullable = false, dst_nullable = false;
    auto src_struct = binding_struct(source->get_object_type(), src_nullable);
    auto dst_struct = binding_struct(label.get_object_type(), dst_nullable);
    ptr = emit_binding_upcast(ptr, src_struct, dst_struct, src_nullable);
    _builder->CreateStore(ptr, dst_slot->second);
}

void implementation_generator::emit_case_static_slot(case_statement& label) {
    auto slot = _case_binding_slots.find(&label);
    if(slot == _case_binding_slots.end() || !label.is_binding_static() || !label.get_type_match()
       || _switch_binding_objects.empty()) {
        return;
    }
    // The cast cannot fail on any path: it is rebuilt from the saved selector at each entry, the dispatch
    // and every fallthrough alike, and recorded for the labels that rely on this one.
    const auto& match = *label.get_type_match();
    auto* object = emit_binding_upcast(_switch_binding_objects.back(), match.source_struct, match.target_struct,
                                       match.source_nullable);
    _builder->CreateStore(object, slot->second);
}

void implementation_generator::emit_case_binding_refresh(case_statement& label) {
    auto slot = _case_binding_slots.find(&label);
    auto var = _context->_variables.find(label.get_binding_var());
    if(slot == _case_binding_slots.end() || var == _context->_variables.end()) return;
    emit_case_static_slot(label);
    auto* ptr_ty = llvm::PointerType::get(_builder->getContext(), 0);
    _builder->CreateStore(_builder->CreateLoad(ptr_ty, slot->second, "case.binding.value"), var->second);
}

void implementation_generator::emit_case_binding_variable(case_statement& label) {
    auto slot = _case_binding_slots.find(&label);
    auto var = label.get_binding_var();
    if(slot == _case_binding_slots.end() || !var) return;

    auto* ptr_ty = llvm::PointerType::get(_builder->getContext(), 0);

    auto* func = _builder->GetInsertBlock()->getParent();
    llvm::IRBuilder<> entry(&func->getEntryBlock(), func->getEntryBlock().begin());
    auto* alloca = entry.CreateAlloca(ptr_ty, nullptr, var->get_short_name());
    entry.CreateStore(llvm::ConstantPointerNull::get(ptr_ty), alloca);
    _context->_variables[var] = alloca;
    _builder->CreateStore(_builder->CreateLoad(ptr_ty, slot->second, "case.binding.value"), alloca);
}

/**
 * A label nested in the statement of static bindings is entered by the dispatch with those bindings to be
 * rebuilt, whereas the normal flow keeps their current (possibly modified) value: the dispatch jumps to a stub
 * block refreshing them, which then joins the label block shared with the flow.
 */
void implementation_generator::emit_case_dispatch_refresh(const statement& label) {
    std::vector<case_statement*> outers;
    for(auto& [outer, depth] : _case_binding_regions) {
        if(depth == _switch_label_blocks.size()) outers.push_back(outer);
    }
    auto it = _switch_label_blocks.back().find(&label);
    if(outers.empty() || it == _switch_label_blocks.back().end()) return;

    auto* label_block = it->second;
    auto* saved = _builder->GetInsertBlock();
    auto* func = saved->getParent();
    auto* stub = llvm::BasicBlock::Create(**_context, "switch-case-entry", func);
    label_block->replaceAllUsesWith(stub);
    _builder->SetInsertPoint(stub);
    for(auto* outer : outers) emit_case_binding_refresh(*outer);
    _builder->CreateBr(label_block);
    _builder->SetInsertPoint(saved);
}

void implementation_generator::visit_case_statement(case_statement& stmt) {
    if(!_switch_label_blocks.empty()) {
        emit_case_dispatch_refresh(stmt);
        if(stmt.has_fall_store()) emit_case_binding_fallthrough(stmt);
        enter_switch_label(*_builder, **_context, _switch_label_blocks.back(), _switch_placed_labels.back(), &stmt);
    }
    emit_case_static_slot(stmt);
    if(stmt.has_binding()) emit_case_binding_variable(stmt);
    const bool region = stmt.has_binding() && stmt.is_binding_static() && stmt.get_binding_layout()
        && stmt.get_binding_layout()->place == case_statement::binding_layout_info::placement::label_in_body;
    if(region) _case_binding_regions.emplace_back(&stmt, _switch_label_blocks.size());
    stmt.get_nested_stmt()->accept(*this);
    if(region) _case_binding_regions.pop_back();
}

void implementation_generator::visit_default_statement(default_statement& stmt) {
    if(!_switch_label_blocks.empty()) {
        emit_case_dispatch_refresh(stmt);
        enter_switch_label(*_builder, **_context, _switch_label_blocks.back(), _switch_placed_labels.back(), &stmt);
    }
    stmt.get_nested_stmt()->accept(*this);
}

//
// While
//

void symbol_resolver::visit_while_statement(while_statement& stmt)
{
    stmt.get_test_expr()->accept(*this);
    stmt.get_nested_stmt()->accept(*this);
}

void type_reference_resolver::visit_while_statement(while_statement& stmt)
{
    // Resolve and cast test
    {
        auto expr = stmt.get_test_expr();
        expr->accept(*this);
        auto cast = adapt_type(expr, _context->from_type(primitive_type::BOOL));
        if(!cast) {
            throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_WHILE_COND_NOT_BOOL),
                lex::any_lexeme(stmt.get_ast_while_stmt()->while_kw), "While test expression type must be convertible to bool");
        } else if(cast != expr ) {
            // Casted, assign casted expression as return expr.
            stmt.set_test_expr(cast);
        } else {
            // Compatible type, no need to cast.
        }
    }

    // Resolve nested statement
    stmt.get_nested_stmt()->accept(*this);
}

void declaration_generator::visit_while_statement(while_statement& stmt) {
    stmt.get_nested_stmt()->accept(*this);
}

/**
 * Generate LLVM IR for a while loop.
 *
 * Steps:
 *   1. Create cond/body/after basic blocks.
 *   2. Evaluate condition, branch to body or after.
 *   3. Visit body block, branch back to cond.
 *   4. Set insertion point to after block.
 */
void implementation_generator::visit_while_statement(while_statement& stmt) {
    auto while_lexeme = get_statement_debug_lexeme(stmt);
    set_debug_location(while_lexeme);

    // Step 1: Create cond/body/after basic blocks
    // Retrieve current block and create nested and continue blocks
    llvm::Function* func = _builder->GetInsertBlock()->getParent();
    llvm::BasicBlock* while_block = llvm::BasicBlock::Create(**_context, "while-condition");
    llvm::BasicBlock* nested_block = llvm::BasicBlock::Create(**_context, "while-nested");
    llvm::BasicBlock* cont_block = llvm::BasicBlock::Create(**_context, "while-continue");

    // While test block
    set_debug_location(while_lexeme);
    _builder->CreateBr(while_block);
    func->insert(func->end(), while_block);
    _builder->SetInsertPoint(while_block);

    // Condition expression
    _value = nullptr;
    stmt.get_test_expr()->accept(*this);
    auto test_value = _value;
    _value = nullptr;

    // Step 2: Evaluate condition, branch to body or after
    // Destroy any struct temporaries created during condition evaluation
    emit_expression_temporaries_cleanup(get_statement_debug_lexeme(stmt));

    // Step 3: Visit body block, branch back to cond
    // Do branching
    set_debug_location(while_lexeme);
    _builder->CreateCondBr(test_value, nested_block, cont_block);

    // Step 4: Set insertion point to after block
    // Nest block
    func->insert(func->end(), nested_block);
    _builder->SetInsertPoint(nested_block);

    std::unique_ptr<debug_scope_guard> body_debug_scope;
    if (!std::dynamic_pointer_cast<block>(stmt.get_nested_stmt())) {
        body_debug_scope = std::make_unique<debug_scope_guard>(_debug_info.get(), _builder.get(), _current_debug_scope,
            get_statement_debug_lexeme(stmt));
    }

    // Push loop exit context for break statements
    _loop_exit_blocks.push(cont_block);
    _loop_continue_blocks.push(while_block);
    _loop_cleanup_depth.push(_cleanup_vars_stack.size());
    _loop_finally_depth.push(_finally_stack.size());
    _continue_cleanup_depth.push(_cleanup_vars_stack.size());
    _continue_finally_depth.push(_finally_stack.size());

    stmt.get_nested_stmt()->accept(*this);

    body_debug_scope.reset();

    // Pop loop exit context
    _continue_finally_depth.pop();
    _continue_cleanup_depth.pop();
    _loop_finally_depth.pop();
    _loop_cleanup_depth.pop();
    _loop_continue_blocks.pop();
    _loop_exit_blocks.pop();

    // Go back to test
    set_debug_location(while_lexeme);
    _builder->CreateBr(while_block);

    // Generate "continuation" block
    func->insert(func->end(), cont_block);
    _builder->SetInsertPoint(cont_block);
}

//
// For
//

void symbol_resolver::visit_for_statement(for_statement& stmt)
{
    // Resolve variable decl, if any
    if(auto decl = stmt.get_decl_stmt()) {
        decl->accept(*this);
    }

    // Resolve and cast test
    if(auto expr = stmt.get_test_expr()) {
        expr->accept(*this);
    }

    // Resolve step
    if(auto step = stmt.get_step_expr()) {
        step->accept(*this);
    }

    // Resolve nested statement
    stmt.get_nested_stmt()->accept(*this);
}

void type_reference_resolver::visit_for_statement(for_statement& stmt)
{
    // Resolve variable decl, if any
    if(auto decl = stmt.get_decl_stmt()) {
        decl->accept(*this);
    }

    // Resolve and cast test
    if(auto expr = stmt.get_test_expr()) {
        expr->accept(*this);
        auto cast = adapt_type(expr, _context->from_type(primitive_type::BOOL));
        if(!cast) {
            throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_FOR_COND_NOT_BOOL),
                lex::any_lexeme(stmt.get_ast_for_stmt()->for_kw), "For test expression type must be convertible to bool");
        } else if(cast != expr ) {
            // Casted, assign casted expression as return expr.
            stmt.set_test_expr(cast);
        } else {
            // Compatible type, no need to cast.
        }
    }

    // Resolve step
    if(auto step = stmt.get_step_expr()) {
        step->accept(*this);
    }

    // Resolve nested statement
    stmt.get_nested_stmt()->accept(*this);
}

void declaration_generator::visit_for_statement(for_statement& stmt) {
    stmt.get_nested_stmt()->accept(*this);
}

//
// Foreach statement
//

namespace {

/**
 * Search 'agg' itself, then its full transitive base hierarchy, for a concrete
 * template instantiation whose origin template short name is 'base_name'.
 *
 * Note: template instantiations are placed as children of whichever scope
 * first triggers their instantiation (not necessarily the origin template's
 * own namespace), so their fully-qualified name cannot be used to verify they
 * really originate from the K standard library. This is therefore a
 * name-based heuristic: it assumes no unrelated user-defined template uses
 * the exact same short name ("Iterator", "ConstIterator", "Sequence",
 * "MutableSequence") for an unrelated purpose — consistent with how the rest
 * of the foreach ITERATOR/SEQUENCE detection identifies these library types.
 *
 * Returns the matching aggregate (which may be 'agg' itself or one of its
 * bases), or nullptr if no match is found.
 */
std::shared_ptr<aggregate> find_libk_tpl_base(const std::shared_ptr<aggregate>& agg, const std::string& base_name) {
    auto matches = [&](const std::shared_ptr<aggregate>& a) {
        return a && a->has_tpl_args() && a->get_tpl_base_name() == base_name;
    };
    if (!agg) return nullptr;
    if (matches(agg)) return agg;
    for (auto& bs : agg->get_all_bases()) {
        if (matches(bs.base)) return bs.base;
    }
    return {};
}

} // anonymous namespace

std::shared_ptr<type> type_reference_resolver::lookup_method_return_type(
        const std::shared_ptr<aggregate>& agg,
        const std::string& method_name,
        const lex::opt_any_lexeme& lexeme) {
    auto fns = scope_lookup::lookup_functions(agg, method_name);
    if (fns.empty() || !fns.front()) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F05A), lexeme,
            "Internal error: expected method '{}' not found on type '{}'; "
            "the K standard library's Iterator/ConstIterator/Sequence/MutableSequence "
            "interfaces are expected to declare it",
            {method_name, agg ? agg->get_fq_name() : std::string("?")});
    }
    return fns.front()->get_return_type();
}

void symbol_resolver::visit_foreach_statement(foreach_statement& stmt)
{
    // Resolve the loop variable's declared type name references.
    if (auto loop_var = stmt.get_loop_var()) {
        loop_var->accept(*this);
    }

    // Resolve the source expression.
    if (auto source = stmt.get_source_expr()) {
        source->accept(*this);
    }

    // Resolve nested statement.
    stmt.get_nested_stmt()->accept(*this);
}

/**
 * Resolve a foreach statement.
 *
 * Steps:
 *   1. Resolve the loop variable's declared type and reject owner/drain (a
 *      foreach loop never takes ownership of the source's elements).
 *   2. Resolve the source expression's type.
 *   3. Determine the concrete iteration kind from the (dereferenced,
 *      const-stripped) source type. Phase 1 only supports ARRAY; ITERATOR and
 *      SEQUENCE are added in later phases.
 *   4. ARRAY: synthesize the hidden source variable ('$source : <array>& =
 *      source_expr', bound once from a clone of source_expr), the hidden index
 *      variable ('$index : uint = 0'), the test expression ('$index <
 *      $source.size'), the step expression ('$index++'), and the
 *      current-element expression ('$source[$index]'), which becomes the loop
 *      variable's init_expr. Reading the array through '$source' instead of
 *      cloning source_expr a second time for the test and a third time for the
 *      subscript ensures source_expr is evaluated exactly once, not once per
 *      iteration. Delegating the loop variable's resolution to the generic
 *      visit_variable_definition dispatch (via loop_var->accept(*this)) reuses
 *      all existing const-promotion, addresser-matching, and
 *      copy-vs-reference-bind validation for free.
 *   5. Resolve the nested statement.
 */
void type_reference_resolver::visit_foreach_statement(foreach_statement& stmt)
{
    auto loop_var = stmt.get_loop_var();
    auto source_expr = stmt.get_source_expr();

    lex::opt_any_lexeme for_lexeme;
    if (auto ast = stmt.get_ast_foreach_stmt()) {
        for_lexeme = lex::any_lexeme{ast->for_kw};
    }

    if (!loop_var || !source_expr) {
        throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FOREACH_STMT_BAD_SCOPE), for_lexeme,
            "Internal error: foreach statement is missing its loop variable or source expression");
    }

    // Step 1: resolve the loop variable's declared type first, so we can
    // reject owner/drain before doing any further synthesis work.
    resolve_variable_type(*loop_var, for_lexeme);
    auto loop_var_type = loop_var->get_type();

    if (type::is_owner(loop_var_type)) {
        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_FOREACH_VAR_OWNER_FORBIDDEN), for_lexeme,
            "Foreach loop variable cannot be an owner ('!'): a foreach loop cannot take ownership of the source's elements");
    }
    if (type::is_drain(loop_var_type)) {
        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_FOREACH_VAR_DRAIN_FORBIDDEN), for_lexeme,
            "Foreach loop variable cannot be a drain ('#'): a foreach loop cannot take ownership of the source's elements");
    }

    // Step 2: resolve the source expression's type.
    source_expr->accept(*this);

    // Step 3: determine the concrete iteration kind.
    auto source_type = source_expr->get_type();
    auto unwrapped = source_type;
    if (type::is_reference(unwrapped)) {
        unwrapped = unwrapped->get_subtype();
        if (type::is_reference(unwrapped)) {
            unwrapped = unwrapped->get_subtype();
        }
    }
    // Capture constness before stripping it: a const source (e.g. 'const Vector<int>&')
    // must use constIterator()/ConstIterator's next(), never the mutable iterator()/next(),
    // even if the aggregate also implements MutableSequence/Iterator.
    bool source_is_const = type::is_const(unwrapped);
    unwrapped = type::remove_const(unwrapped);

    // Determine the "aggregate-bearing" type for ITERATOR/SEQUENCE detection.
    // Iterator<T>/ConstIterator<T>/Sequence<T>/MutableSequence<T> are interfaces
    // with no by-value representation: any variable holding one is necessarily
    // an indirection (owner, link, view, or pointer) — unwrap exactly one such
    // layer to reach the underlying struct type. Arrays are never wrapped this
    // way, so this does not affect ARRAY detection below.
    auto agg_source = unwrapped;
    if (type::is_owner(agg_source) || type::is_link(agg_source) || type::is_view(agg_source) || type::is_pointer(agg_source)) {
        auto pointee = agg_source->get_subtype();
        source_is_const = source_is_const || type::is_const(pointee);
        agg_source = type::remove_const(pointee);
    }

    auto unwrapped_struct = std::dynamic_pointer_cast<struct_type>(agg_source);
    auto agg = unwrapped_struct ? unwrapped_struct->get_struct() : nullptr;

    if (type::is_array(unwrapped)) {
        stmt.set_kind(foreach_kind::ARRAY);

        // Step 4a: hidden source variable '$source : <array>& = source_expr',
        // bound exactly once, before the loop begins. The size test (Step 4c)
        // and the per-iteration subscript (Step 4e) both read the array
        // through this hidden reference instead of separately cloning
        // source_expr, so any runtime side effect of evaluating source_expr
        // (e.g. constructing a temporary array literal via array_init_expression)
        // happens exactly once rather than once per iteration.
        auto source_var_def = stmt.append_variable("$source");
        auto source_var = std::dynamic_pointer_cast<variable_statement>(source_var_def);
        std::shared_ptr<type> source_arr_type = source_is_const ? unwrapped->get_const() : unwrapped;
        auto array_ref_type = source_arr_type->get_reference();
        source_var->set_type(array_ref_type);
        source_var->set_const(false);
        static_cast<variable_definition&>(*source_var).set_init_expr(
            constructor_invocation_expression::make_shared(source_var, {source_expr->clone()}));
        source_var->accept(*this);
        stmt.set_source_var(source_var);

        // Step 4b: hidden index variable '$index : uint = 0'.
        auto index_var_def = stmt.append_variable("$index");
        auto index_var = std::dynamic_pointer_cast<variable_statement>(index_var_def);
        auto uint_type = _context->from_type(primitive_type::UNSIGNED_INT);
        index_var->set_type(uint_type);
        index_var->set_const(false);
        // Primitives expect init_expr to be a constructor_invocation_expression
        // wrapping the value (see model_builder::visit_variable_decl); a bare
        // value_expression is not recognised by validate_primitive_variable.
        auto zero = value_expression::from_value(static_cast<unsigned int>(0));
        static_cast<variable_definition&>(*index_var).set_init_expr(
            constructor_invocation_expression::make_shared(index_var, {zero}));
        index_var->accept(*this);

        // Step 4c: test expression '$index < $source.size'.
        auto size_symbol = symbol_expression::from_identifier(name("size"));
        auto size_member = member_of_object_expression::make_shared(symbol_expression::from_variable(source_var), size_symbol);
        auto test_expr = lesser_expression::make_shared(symbol_expression::from_variable(index_var), size_member);
        test_expr->accept(*this);
        auto bool_type = _context->from_type(primitive_type::BOOL);
        auto test_cast = adapt_type(test_expr, bool_type);
        if (test_cast) {
            test_expr = test_cast;
        }
        stmt.set_test_expr(test_expr);

        // Step 4d: step expression '$index++'.
        auto step_expr = postfix_increment_expression::make_shared(symbol_expression::from_variable(index_var));
        step_expr->accept(*this);
        stmt.set_step_expr(step_expr);

        // Step 4e: current-element expression '$source[$index]', bound as the
        // loop variable's init_expr. Resolving the loop variable through the
        // generic visit_variable_definition dispatch handles const-promotion,
        // addresser-matching, and copy-vs-reference-bind semantics for free.
        auto current_expr = subscript_expression::make_shared(symbol_expression::from_variable(source_var), symbol_expression::from_variable(index_var));
        stmt.set_current_expr(current_expr);
        // Mirror model_builder::visit_variable_decl's init_expr shaping: indirection
        // types (pointer/link/view — owner/drain are already forbidden above) store
        // the raw address-valued expression directly, while every other category
        // (primitive, struct, reference, enum, ...) expects init_expr to be a
        // constructor_invocation_expression wrapping the value as a single argument;
        // this is what validate_primitive/struct/reference_variable() below expect.
        if (type::is_pointer(loop_var_type) || type::is_link(loop_var_type) || type::is_view(loop_var_type)) {
            static_cast<variable_definition&>(*loop_var).set_init_expr(current_expr);
        } else {
            static_cast<variable_definition&>(*loop_var).set_init_expr(
                constructor_invocation_expression::make_shared(loop_var, {current_expr}));
        }
        loop_var->accept(*this);
    } else if (agg && (find_libk_tpl_base(agg, "Iterator") || find_libk_tpl_base(agg, "ConstIterator")
                       || find_libk_tpl_base(agg, "MutableSequence") || find_libk_tpl_base(agg, "Sequence"))) {
        // Step 3b: ITERATOR (direct ::k::Iterator<T>/::k::ConstIterator<T> source) or
        // SEQUENCE (::k::Sequence<T>/::k::MutableSequence<T> source, sugar over ITERATOR).
        //
        // 'iter_agg' is the concrete Iterator<T>/ConstIterator<T> aggregate whose next()
        // is called every iteration. 'make_iter_source' produces a fresh expression
        // (evaluating the iterator exactly once, then re-reading that same hidden
        // variable/the user's source variable) to call next() on — safe to invoke twice
        // (initial + step) since re-reading a variable is idempotent, unlike re-invoking
        // 'iterator()'/'constIterator()' which would create a second, independent iterator.
        std::shared_ptr<aggregate> iter_agg;
        std::function<std::shared_ptr<expression>()> make_iter_source;

        if (find_libk_tpl_base(agg, "Iterator") || find_libk_tpl_base(agg, "ConstIterator")) {
            stmt.set_kind(foreach_kind::ITERATOR);
            iter_agg = agg;
            make_iter_source = [source_expr]() { return source_expr->clone(); };
        } else {
            stmt.set_kind(foreach_kind::SEQUENCE);
            bool is_mutable_seq = static_cast<bool>(find_libk_tpl_base(agg, "MutableSequence"));
            // A const source (e.g. 'const Vector<int>&') can only call const member
            // functions, so it must use the Sequence base's 'constIterator()' even
            // when the concrete aggregate also implements MutableSequence's mutable
            // 'iterator()' — matching the source_is_const check already applied above
            // for the ITERATOR/next() dispatch.
            const std::string method_name = (is_mutable_seq && !source_is_const) ? "iterator" : "constIterator";

            // Hidden owner variable holding the fresh iterator obtained by calling
            // 'source_expr.iterator()'/'source_expr.constIterator()' exactly once,
            // before the loop begins.
            auto iter_ret_type = lookup_method_return_type(agg, method_name, for_lexeme);
            auto iterator_var_def = stmt.append_variable("$iterator");
            auto iterator_var = std::dynamic_pointer_cast<variable_statement>(iterator_var_def);
            iterator_var->set_type(iter_ret_type);
            iterator_var->set_const(false);
            auto iterator_call = function_invocation_expression::make_shared(
                member_of_object_expression::make_shared(source_expr->clone(), symbol_expression::from_identifier(name(method_name))),
                {});
            // Owner variable: init_expr is stored raw, not wrapped (see
            // model_builder::visit_variable_decl's shaping for owner/pointer/link/view).
            static_cast<variable_definition&>(*iterator_var).set_init_expr(iterator_call);
            iterator_var->accept(*this);
            stmt.set_iterator_var(iterator_var);

            auto owner_iter_type = std::dynamic_pointer_cast<owner_type>(type::remove_const(iter_ret_type));
            auto iter_struct_type = owner_iter_type
                ? std::dynamic_pointer_cast<struct_type>(type::remove_const(owner_iter_type->get_owned_type()))
                : nullptr;
            iter_agg = iter_struct_type ? iter_struct_type->get_struct() : nullptr;
            make_iter_source = [iterator_var]() { return symbol_expression::from_variable(iterator_var); };
        }

        // Step 4a: hidden driver variable '$current : <next()'s return type> = iter_source.next()'.
        auto next_ret_type = lookup_method_return_type(iter_agg, "next", for_lexeme);
        auto current_var_def = stmt.append_variable("$current");
        auto current_var = std::dynamic_pointer_cast<variable_statement>(current_var_def);
        current_var->set_type(next_ret_type);
        current_var->set_const(false);
        auto first_next_call = function_invocation_expression::make_shared(
            member_of_object_expression::make_shared(make_iter_source(), symbol_expression::from_identifier(name("next"))),
            {});
        // next() returns a struct by value: init_expr must be a constructor_invocation_expression
        // wrapping the value, matching validate_struct_variable's expectations.
        static_cast<variable_definition&>(*current_var).set_init_expr(
            constructor_invocation_expression::make_shared(current_var, {first_next_call}));
        current_var->accept(*this);

        // Step 4b: test expression '$current.hasValue()'.
        auto has_value_call = function_invocation_expression::make_shared(
            member_of_object_expression::make_shared(symbol_expression::from_variable(current_var), symbol_expression::from_identifier(name("hasValue"))),
            {});
        has_value_call->accept(*this);
        auto bool_type = _context->from_type(primitive_type::BOOL);
        auto test_cast = adapt_type(has_value_call, bool_type);
        stmt.set_test_expr(test_cast ? test_cast : has_value_call);

        // Step 4c: step expression '$current = iter_source.next()'.
        auto next_call = function_invocation_expression::make_shared(
            member_of_object_expression::make_shared(make_iter_source(), symbol_expression::from_identifier(name("next"))),
            {});
        auto step_expr = simple_assignation_expression::make_shared(symbol_expression::from_variable(current_var), next_call);
        step_expr->accept(*this);
        stmt.set_step_expr(step_expr);

        // Step 4d: current-element expression '$current.get()', bound as the loop
        // variable's init_expr. This has the same shape (a reference to T) as ARRAY's
        // 'source[$index]', so the same generic variable-definition dispatch handles
        // const-promotion, addresser-matching, and copy-vs-reference-bind semantics.
        auto current_expr = function_invocation_expression::make_shared(
            member_of_object_expression::make_shared(symbol_expression::from_variable(current_var), symbol_expression::from_identifier(name("get"))),
            {});
        stmt.set_current_expr(current_expr);
        if (type::is_pointer(loop_var_type) || type::is_link(loop_var_type) || type::is_view(loop_var_type)) {
            static_cast<variable_definition&>(*loop_var).set_init_expr(current_expr);
        } else {
            static_cast<variable_definition&>(*loop_var).set_init_expr(
                constructor_invocation_expression::make_shared(loop_var, {current_expr}));
        }
        loop_var->accept(*this);
    } else {
        throw_error(static_cast<unsigned int>(k::diag::type_diag::ERR_FOREACH_SOURCE_NOT_ITERABLE), for_lexeme,
            "Foreach source expression must be an array, a ::k::Iterator/::k::ConstIterator, or a "
            "::k::Sequence/::k::MutableSequence; got type '{}'",
            {source_type ? source_type->to_string() : std::string("?")});
    }

    // Step 5: resolve the nested statement.
    stmt.get_nested_stmt()->accept(*this);
}

void declaration_generator::visit_foreach_statement(foreach_statement& stmt) {
    stmt.get_nested_stmt()->accept(*this);
}

/**
 * Generate LLVM IR for a foreach statement (ARRAY, ITERATOR, or SEQUENCE variant).
 *
 * Structure (mirrors visit_for_statement, with a per-iteration
 * construct/destruct of the loop variable instead of a single decl living for
 * the whole loop):
 *
 *   entry:
 *     [SEQUENCE only] $iterator = source.iterator()/constIterator()
 *     [ARRAY only] $source = source_expr   (bound once, before the loop)
 *     $index / $current = <initial driver value>   (ARRAY: 0; ITERATOR/SEQUENCE: iter.next())
 *     br condition
 *   condition:
 *     %t = $index < $source.size   /   $current.hasValue()
 *     condbr %t, nested, continue
 *   nested:
 *     construct loop_var from $source[$index]   /   $current.get()
 *     <nested_stmt>
 *     destroy loop_var
 *     br step
 *   step:
 *     $index++   /   $current = iter.next()
 *     br condition
 *   continue:
 *     [SEQUENCE only] destroy $iterator
 *     ...
 *
 * The hidden $iterator variable (SEQUENCE only) is constructed once before the
 * loop and lives for the whole loop's duration: its cleanup scope is pushed
 * onto _cleanup_vars_stack BEFORE _loop_cleanup_depth is captured, so per-
 * iteration break/continue cleanup never touches it; it is explicitly
 * destroyed once at the very start of cont_block, which is the convergence
 * point of BOTH normal loop exit (condition false) and 'break' (jumps
 * directly to cont_block) — giving it the same cleanup guarantee already
 * established for the per-iteration loop variable.
 *
 * The hidden $source variable (ARRAY only) is likewise constructed once before
 * the loop, from a clone of source_expr, so that a non-idempotent source
 * expression (e.g. a temporary array literal) is evaluated exactly once rather
 * than once per iteration (previously source_expr was cloned separately for
 * the size test and for the per-iteration subscript). Being a plain reference,
 * it owns nothing and needs no cleanup scope.
 */
void implementation_generator::visit_foreach_statement(foreach_statement& stmt)
{
    if (stmt.get_kind() != foreach_kind::ARRAY && stmt.get_kind() != foreach_kind::ITERATOR
        && stmt.get_kind() != foreach_kind::SEQUENCE) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F059),
            lex::opt_any_lexeme{},
            "Internal error: foreach codegen only supports the ARRAY, ITERATOR, and SEQUENCE variants");
    }

    auto lexeme = get_statement_debug_lexeme(stmt);
    set_debug_location(lexeme);

    llvm::Function* func = _builder->GetInsertBlock()->getParent();
    llvm::BasicBlock* cond_block = llvm::BasicBlock::Create(**_context, "foreach-condition");
    llvm::BasicBlock* nested_block = llvm::BasicBlock::Create(**_context, "foreach-nested");
    llvm::BasicBlock* step_block = llvm::BasicBlock::Create(**_context, "foreach-step");
    llvm::BasicBlock* cont_block = llvm::BasicBlock::Create(**_context, "foreach-continue");

    // SEQUENCE only: construct the hidden owned iterator once, before the loop,
    // and register its cleanup scope now (before _loop_cleanup_depth is
    // captured below) so break/continue per-iteration cleanup does not
    // destroy it.
    bool has_iterator_scope = false;
    if (auto iterator_var = stmt.get_iterator_var()) {
        iterator_var->accept(*this);
        _cleanup_vars_stack.push({iterator_var});
        _cleanup_scope_depth_stack.push(_lpad_depth_counter);
        has_iterator_scope = true;
    }

    // ARRAY only: construct the hidden reference variable bound once to the
    // source array, before the loop begins. Built manually here (instead of
    // delegating to the generic variable_statement codegen path) because that
    // path's "reference to a *sized* array" case performs a value COPY into a
    // freshly allocated buffer (see gen_expr_construct.cpp's "int[N]& :
    // copy-initialise" branch, which supports truncating/zero-padding between
    // mismatched sizes) rather than a true address-of alias -- which would
    // silently defeat mutation-through-reference for a foreach loop variable
    // declared as a reference type. Instead we store the address of the
    // (already resolved, evaluated exactly once) source array directly,
    // mirroring the plain-reference ("T&") binding path. It never owns
    // anything, so it needs no cleanup scope, unlike $iterator above.
    if (auto source_var = stmt.get_source_var()) {
        llvm::IRBuilder<> entry_build(&func->getEntryBlock(), func->getEntryBlock().begin());
        llvm::Type* source_llvm_type = _context->get_llvm_type(source_var->get_type());
        llvm::AllocaInst* source_alloca = entry_build.CreateAlloca(source_llvm_type, nullptr, "$source");
        _context->_variables.insert({source_var, source_alloca});

        auto source_init = std::dynamic_pointer_cast<constructor_invocation_expression>(source_var->get_init_expr());
        _value = nullptr;
        if (source_init && !source_init->empty()) {
            source_init->argument(0)->accept(*this);
        }
        if (_value) {
            _builder->CreateStore(_value, source_alloca);
        }
        _value = nullptr;
        emit_expression_temporaries_cleanup(lexeme);
    }

    // Initialize the hidden driver variable ($index = 0, or $current = iter.next()).
    stmt.get_index_var()->accept(*this);

    set_debug_location(lexeme);
    _builder->CreateBr(cond_block);

    func->insert(func->end(), cond_block);
    _builder->SetInsertPoint(cond_block);

    // Condition: $index < source.size
    _value = nullptr;
    stmt.get_test_expr()->accept(*this);
    llvm::Value* test_value = _value;
    _value = nullptr;
    emit_expression_temporaries_cleanup(lexeme);

    set_debug_location(lexeme);
    _builder->CreateCondBr(test_value, nested_block, cont_block);

    func->insert(func->end(), nested_block);
    _builder->SetInsertPoint(nested_block);

    // Construct the loop variable from the current element (source[$index]).
    stmt.get_loop_var()->accept(*this);

    // Push a cleanup "scope" for the loop var, recording the depth BEFORE the
    // push so that emit_early_exit_cleanup (used by break/continue/return)
    // treats the loop variable's scope as being inside the loop and destroys
    // it correctly on early exit.
    size_t depth_before_loopvar = _cleanup_vars_stack.size();
    _cleanup_vars_stack.push({stmt.get_loop_var()});
    _cleanup_scope_depth_stack.push(_lpad_depth_counter);

    std::unique_ptr<debug_scope_guard> body_debug_scope;
    if (!std::dynamic_pointer_cast<block>(stmt.get_nested_stmt())) {
        body_debug_scope = std::make_unique<debug_scope_guard>(_debug_info.get(), _builder.get(), _current_debug_scope,
            get_statement_debug_lexeme(stmt));
    }

    _loop_exit_blocks.push(cont_block);
    _loop_continue_blocks.push(step_block);
    _loop_cleanup_depth.push(depth_before_loopvar);
    _loop_finally_depth.push(_finally_stack.size());
    _continue_cleanup_depth.push(depth_before_loopvar);
    _continue_finally_depth.push(_finally_stack.size());

    stmt.get_nested_stmt()->accept(*this);

    body_debug_scope.reset();

    _continue_finally_depth.pop();
    _continue_cleanup_depth.pop();
    _loop_finally_depth.pop();
    _loop_cleanup_depth.pop();
    _loop_continue_blocks.pop();
    _loop_exit_blocks.pop();

    // Normal fall-through: destroy the loop variable for this iteration.
    emit_scope_variable_cleanup(_cleanup_vars_stack.top(), "foreach_loopvar_cleanup");
    _cleanup_vars_stack.pop();
    _cleanup_scope_depth_stack.pop();

    set_debug_location(lexeme);
    _builder->CreateBr(step_block);

    func->insert(func->end(), step_block);
    _builder->SetInsertPoint(step_block);

    // Step: $index++
    _value = nullptr;
    stmt.get_step_expr()->accept(*this);
    _value = nullptr;
    emit_expression_temporaries_cleanup(lexeme);

    set_debug_location(lexeme);
    _builder->CreateBr(cond_block);

    func->insert(func->end(), cont_block);
    _builder->SetInsertPoint(cont_block);

    // SEQUENCE only: destroy the hidden owned iterator now. This is the
    // convergence point of both normal loop exit and 'break', so it uniformly
    // covers both without needing per-exit-path duplication.
    if (has_iterator_scope) {
        emit_scope_variable_cleanup(_cleanup_vars_stack.top(), "foreach_iterator_cleanup");
        _cleanup_vars_stack.pop();
        _cleanup_scope_depth_stack.pop();
    }
}

/**
 * Generate LLVM IR for a for loop.
 *
 * Steps:
 *   1. Visit init statement/expression.
 *   2. Create cond/body/step/after basic blocks.
 *   3. Evaluate condition, branch to body or after.
 *   4. Visit body block, branch to step.
 *   5. Visit step expression, branch to cond.
 *   6. Set insertion point to after block.
 */
void implementation_generator::visit_for_statement(for_statement& stmt) {
    auto for_lexeme = get_statement_debug_lexeme(stmt);
    set_debug_location(for_lexeme);

    // Step 1: Visit init statement/expression
    // Retrieve current block and create nested and continue blocks
    llvm::Function* func = _builder->GetInsertBlock()->getParent();
    llvm::BasicBlock* for_block = llvm::BasicBlock::Create(**_context, "for-condition");
    llvm::BasicBlock* nested_block = llvm::BasicBlock::Create(**_context, "for-nested");
    llvm::BasicBlock* step_block = llvm::BasicBlock::Create(**_context, "for-step");
    llvm::BasicBlock* cont_block = llvm::BasicBlock::Create(**_context, "for-continue");

    // Generate variable decl, if any
    if(auto decl = stmt.get_decl_stmt()) {
        decl->accept(*this);
    }

    // If test block
    set_debug_location(for_lexeme);
    _builder->CreateBr(for_block);
    func->insert(func->end(), for_block);
    _builder->SetInsertPoint(for_block);

    // Condition expression
    if(auto test_expr = stmt.get_test_expr()) {
        _value = nullptr;
        stmt.get_test_expr()->accept(*this);
        auto test_value = _value;
        _value = nullptr;

        // Destroy any struct temporaries created during condition evaluation
        emit_expression_temporaries_cleanup(get_statement_debug_lexeme(stmt));

        // Do branching
        set_debug_location(for_lexeme);
        _builder->CreateCondBr(test_value, nested_block, cont_block);
    } else {
        set_debug_location(for_lexeme);
        _builder->CreateBr(nested_block);
    }


    // Nest block
    func->insert(func->end(), nested_block);
    _builder->SetInsertPoint(nested_block);

    std::unique_ptr<debug_scope_guard> body_debug_scope;
    if (!std::dynamic_pointer_cast<block>(stmt.get_nested_stmt())) {
        body_debug_scope = std::make_unique<debug_scope_guard>(_debug_info.get(), _builder.get(), _current_debug_scope,
            get_statement_debug_lexeme(stmt));
    }

    // Push loop context for break/continue statements
    // continue jumps to step_block, break jumps to cont_block
    _loop_exit_blocks.push(cont_block);
    _loop_continue_blocks.push(step_block);
    _loop_cleanup_depth.push(_cleanup_vars_stack.size());
    _loop_finally_depth.push(_finally_stack.size());
    _continue_cleanup_depth.push(_cleanup_vars_stack.size());
    _continue_finally_depth.push(_finally_stack.size());

    stmt.get_nested_stmt()->accept(*this);

    body_debug_scope.reset();

    // Pop loop context
    _continue_finally_depth.pop();
    _continue_cleanup_depth.pop();
    _loop_finally_depth.pop();
    _loop_cleanup_depth.pop();
    _loop_continue_blocks.pop();
    _loop_exit_blocks.pop();

    // Fall through to step block
    set_debug_location(for_lexeme);
    _builder->CreateBr(step_block);

    // Step block
    func->insert(func->end(), step_block);
    _builder->SetInsertPoint(step_block);

    // Step, if any
    if(auto step = stmt.get_step_expr()) {
        _value = nullptr;
        step->accept(*this);
        _value = nullptr;

        // Destroy any struct temporaries created during step evaluation
        emit_expression_temporaries_cleanup(get_statement_debug_lexeme(stmt));
    }

    // Go back to test
    set_debug_location(for_lexeme);
    _builder->CreateBr(for_block);

    // Generate "continuation" block
    func->insert(func->end(), cont_block);
    _builder->SetInsertPoint(cont_block);
}

//
// Expression statement
//

void symbol_resolver::visit_expression_statement(expression_statement& stmt)
{
    if(auto expr = stmt.get_expression()) {
        expr->accept(*this);
    }
}

void type_reference_resolver::visit_expression_statement(expression_statement& stmt)
{
    if(auto expr = stmt.get_expression()) {
        _replacement_expr = nullptr;
        expr->accept(*this);
        if (_replacement_expr) {
            stmt.set_expression(_replacement_expr);
            expr = _replacement_expr;
            _replacement_expr = nullptr;
        }

        // Warning 0x5010: if the expression produces an owner type and its result
        // is not assigned (bare expression statement), the allocated object will be
        // immediately discarded.  This covers both 'new Foo();' and a function call
        // returning T! used as a statement.
        if (type::is_owner(expr->get_type())) {
            warn(static_cast<unsigned int>(k::diag::statement_diag::WARN_UNUSED_EXPR_RESULT), expr->first_lexeme(),
                "Result of expression producing owner type '{}' is immediately discarded — "
                "the allocated object will be deleted right after construction",
                {expr->get_type()->to_string()});
        }
    }
}

void declaration_generator::visit_expression_statement(expression_statement& stmt) {
    // Nothing to do here (nothing in expressions)
}

void implementation_generator::visit_expression_statement(expression_statement& stmt) {
    if(auto expr = stmt.get_expression()) {
        expr->accept(*this);

        // If the expression produces an owner type (e.g. bare 'new Foo();' or a function
        // call returning T!), the result is unassigned.  Immediately destroy and free
        // the allocated object so it does not leak.
        if (_value && type::is_owner(expr->get_type())) {
            auto own_type = std::dynamic_pointer_cast<owner_type>(expr->get_type());
            if (own_type) {
                auto alloc_type = own_type->get_owned_type();
                emit_owner_object_destroy(_builder.get(), get_module(),
                    _context->_functions, _value, alloc_type, make_virtual_call_emitter());
                _value = nullptr;
            }
        }

        // Destroy any struct temporaries created during expression evaluation
        emit_expression_temporaries_cleanup(get_statement_debug_lexeme(stmt));
    }

    // Base constructors installed their own vptrs: restore the current
    // construction view after every base initializer, not only the last one.
    bool base_initializer = false;
    if (_current_function
        && (current_variant() == ctor_variant_mode::base_object
            || current_variant() == ctor_variant_mode::complete)) {
        if (auto invocation = std::dynamic_pointer_cast<constructor_invocation_expression>(stmt.get_expression())) {
            if (auto var = invocation->constructed_symbol();
                var && var->get_variable_def()) {
                const auto& name = var->get_variable_def()->get_short_name();
                base_initializer = name.rfind("__base_", 0) == 0
                                || name.rfind("__vbase_", 0) == 0;
            }
        }
    }
    if ((base_initializer || &stmt == _vptr_reinstall_after) && _current_function) {
        _vptr_reinstall_after = nullptr;
        emit_constructor_vptr_reinstall(*_current_function);
    }
}

//
// Variable statement
//

void symbol_resolver::visit_variable_statement(variable_statement& var)
{
    visit_named_element(var);

    if (auto expr = var.get_init_expr()) {
        expr->accept(*this);
    }
}

/**
 * Resolve a variable statement (local variable declaration with optional init).
 *
 * Steps:
 *   1. Delegate type and init expression resolution to visit_variable_definition.
 *   2. Track struct-typed and owner-typed variables for block-scoped cleanup.
 */
void type_reference_resolver::visit_variable_statement(variable_statement& var)
{
    // Step 1: Delegate type and init expression resolution to visit_variable_definition
    // For local variables, first try to resolve qualified types using the statement's
    // element context (which allows walking up the scope chain).
    if (!type::is_resolved(var.get_type())) {
        if (auto ufrt = std::dynamic_pointer_cast<unresolved_callable_type>(var.get_type())) {
            // Function reference type (*(int), ^(int), ~()): resolve using the variable's
            // element context for scope-based type lookup.
            auto resolved = resolve_callable_type(ufrt, static_cast<const element&>(var));
            if (resolved && type::is_resolved(resolved)) {
                var.set_type(resolved);
            }
        } else {
        auto unres_type = std::dynamic_pointer_cast<unresolved_type>(var.get_type());
        if (unres_type && !unres_type->has_template_args()) {
            std::shared_ptr<type> resolved;
            if (unres_type->type_id().has_root_prefix()) {
                resolved = resolve_type_from_root(unres_type->type_id().without_root_prefix());
            } else {
                // var is a statement (element), so walk up from it
                resolved = resolve_type_by_name(unres_type->type_id(), static_cast<const element&>(var));
            }
            // Fallback: try imported aggregates
            if (!resolved || !type::is_resolved(resolved)) {
                if (auto imported_agg = _unit.get_or_create_imported_aggregate(
                        unres_type->type_id(), _context)) {
                    resolved = imported_agg->get_struct_type();
                }
            }
            // Fallback: try imported enums
            if (!resolved || !type::is_resolved(resolved)) {
                if (auto imported_en = _unit.get_or_create_imported_enum(
                        unres_type->type_id(), _context)) {
                    resolved = imported_en->get_enum_type();
                }
            }
            if (resolved && type::is_resolved(resolved)) {
                var.set_type(resolved);
            }
        }
        } // end else (not unresolved_callable_type)
    }
    visit_variable_definition(var);
}

void declaration_generator::visit_variable_statement(variable_statement& stmt) {
    // Nothing to do here (nothing in expressions)
}

/**
 * Generate LLVM IR for a local variable declaration.
 *
 * Steps:
 *   1. Allocate stack space (alloca) for the variable.
 *   2. For NRVO candidates: alias alloca to sret pointer.
 *   3. Evaluate init expression (if any).
 *   4. For struct types with constructor: call constructor.
 *   5. For primitives: store init value.
 *   6. For owner/pointer/link/view: store init value.
 *   7. Emit expression temporaries cleanup.
 *   8. Track variable for block-scoped cleanup.
 */
void implementation_generator::visit_variable_statement(variable_statement& var) {
    lex::opt_any_lexeme var_lexeme;
    if (auto ast_decl = var.get_ast_variable_decl()) {
        var_lexeme = lex::any_lexeme{ast_decl->name};
    }
    set_debug_location(var_lexeme);

    // Create the alloca at beginning of the function ...
    auto* func = _builder->GetInsertBlock()->getParent();
    llvm::IRBuilder<> build(&func->getEntryBlock(),func->getEntryBlock().begin());

    // Aliases are pure renamings with no representation of their own: code
    // generation always works on the canonical type.
    std::shared_ptr<k::model::type> var_type = k::model::type::canonical(var.get_type());
    llvm::Type *  type = _context->get_llvm_type(var_type);

    // Step 1: Allocate stack space (alloca) for the variable
    // NRVO: if this variable is the NRVO candidate, we still create a normal alloca here.
    // After the function body is fully generated, visit_function will RAUW (Replace All
    // Uses With) this alloca with _sret_ptr and erase it — achieving zero-copy NRVO
    // while keeping AllocaInst* in the _variables map during code generation.
    llvm::AllocaInst* alloca;
    bool is_nrvo_var = (_nrvo_candidate && var.shared_as<variable_statement>() == _nrvo_candidate && _sret_ptr);

    // Step 2: For NRVO candidates: alias alloca to sret pointer
    alloca = build.CreateAlloca(type, nullptr, var.get_short_name());
    _context->_variables.insert({var.shared_as<variable_statement>(), alloca});

    // Neutralise the slot from function entry, before any code can run.
    // A cleanup landing pad reached *before* this declaration still walks the
    // whole scope, so a slot left uninitialised would be mistaken for a live
    // owner and freed, corrupting unrelated memory.
    if (k::model::type::is_owner(var_type)
        || k::model::type::is_pointer(var_type)
        || k::model::type::is_link(var_type)
        || k::model::type::is_view(var_type)) {
        build.CreateStore(
            llvm::ConstantPointerNull::get(llvm::PointerType::get(build.getContext(), 0)),
            alloca);
    } else if (auto ct = std::dynamic_pointer_cast<callable_type>(var_type)) {
        // A fat callable slot is `{ ptr, ptr }`, an unbound member reference is a
        // bare `ptr`: zero exactly the slot's allocated type.
        build.CreateStore(llvm::Constant::getNullValue(type), alloca);
    } else if (k::model::type::is_sized_array(var_type)) {
        // Unwinding before the declaration must see an empty constructed prefix.
        build.CreateStore(llvm::ConstantAggregateZero::get(type), alloca);
    } else if (auto st = std::dynamic_pointer_cast<struct_type>(var_type); st && st->get_union()) {
        build.CreateStore(llvm::ConstantAggregateZero::get(type), alloca);
        auto* discriminant = build.CreateStructGEP(type, alloca, 0);
        build.CreateStore(build.getInt32(-1), discriminant);
    }

    // Create construction flags before any exception can reach this scope.
    bool has_dtor_flag = false;
    if (auto st_type = std::dynamic_pointer_cast<struct_type>(k::model::type::remove_const(var_type))) {
        auto agg = st_type->get_struct();
        auto un = agg ? nullptr : find_union_for_struct_type(_unit, st_type);
        if ((agg && agg->get_destructor())
            || (un && un->has_nontrivial_destructor_alternative())) {
            auto* i1_ty = llvm::Type::getInt1Ty(build.getContext());
            auto* flag_alloca = build.CreateAlloca(i1_ty, nullptr, var.get_short_name() + ".constructed");
            // Cleared in the entry block for the same reason as owner slots above.
            build.CreateStore(llvm::ConstantInt::getFalse(build.getContext()), flag_alloca);
            _builder->CreateStore(llvm::ConstantInt::getFalse(build.getContext()), flag_alloca);
            _dtor_flags[var.shared_as<variable_statement>()] = flag_alloca;
            has_dtor_flag = true;
        }
    }

    // But initialize at the decl place
    auto init = var.get_init_expr();
    if (k::model::type::is_owner(var_type)
        || k::model::type::is_pointer(var_type)
        || k::model::type::is_link(var_type)
        || k::model::type::is_view(var_type)) {
        // ...existing owner/pointer/link/pin init code...
        auto& llvm_ctx = _builder->getContext();
        auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
        _builder->CreateStore(llvm::ConstantPointerNull::get(ptr_ty), alloca);
        if (init != nullptr) {
            _value = nullptr;
            init->accept(*this);
            if (_value) {
                auto init_type = k::model::type::canonical(init->get_type());
                llvm::Value* addr_val = _value;
                if (k::model::type::is_reference(init_type)) {
                    auto sub = std::dynamic_pointer_cast<k::model::reference_type>(init_type);
                    auto inner = sub->get_subtype();
                    // Unwrap a possible 'const' qualifier before checking for
                    // indirection: a reference to a const pointer-like type
                    // (e.g. 'const T&' where T is itself a pointer) still needs
                    // the extra dereference to obtain the actual pointer value.
                    if (k::model::type::is_any_indirection(k::model::type::remove_const(inner))) {
                        llvm::Type* inner_llvm = _context->get_llvm_type(inner);
                        addr_val = _builder->CreateLoad(inner_llvm, _value, "indir_init_load");
                    }
                }
                // For link/reference variables initialized from a nullable source,
                // emit a null-check with soft-fail when _null_failure_bb is set.
                if ((k::model::type::is_link(var_type) || k::model::type::is_reference(var_type))
                    && _null_failure_bb) {
                    auto* cur_fn = _builder->GetInsertBlock()->getParent();
                    auto* ok_bb = llvm::BasicBlock::Create(_builder->getContext(), "link_init_ok", cur_fn);
                    auto* is_null = _builder->CreateICmpEQ(
                        addr_val,
                        llvm::ConstantPointerNull::get(ptr_ty),
                        "link_init_null_check");
                    _builder->CreateCondBr(is_null, _null_failure_bb, ok_bb);
                    _builder->SetInsertPoint(ok_bb);
                }
                _builder->CreateStore(addr_val, alloca);
            }
        }
    } else if (init != nullptr) {
        // Set _sret_destination for sret-returning function calls so they write
        // directly into this variable's alloca (no intermediate copy)
        bool set_sret_dest = !is_nrvo_var && needs_sret_return(var_type);
        if (set_sret_dest) {
            _sret_destination = alloca;
        }

        _value = nullptr;
        init->accept(*this);

        if (set_sret_dest) {
            _sret_destination = nullptr; // ensure cleanup even if init didn't consume it
        }

        // constructor_invocation_expression handles the store for all types.

        // Set construction flag after successful initialization
        if (has_dtor_flag) {
            auto flag_it = _dtor_flags.find(var.shared_as<variable_statement>());
            if (flag_it != _dtor_flags.end()) {
                _builder->CreateStore(llvm::ConstantInt::getTrue(_builder->getContext()), flag_it->second);
            }
        }
    } else if (k::model::type::is_sized_array(var_type)) {
        auto sized_arr = std::dynamic_pointer_cast<k::model::sized_array_type>(var_type);
        auto* struct_llvm = sized_arr->get_llvm_struct_type();
        _builder->CreateStore(llvm::ConstantAggregateZero::get(struct_llvm), alloca);
        llvm::Value* size_ptr = _builder->CreateStructGEP(struct_llvm, alloca,
            k::model::sized_array_type::FIELD_SIZE, "arr_size");
        _builder->CreateStore(
            llvm::ConstantInt::get(llvm::Type::getInt32Ty(_builder->getContext()),
                sized_arr->get_size(), false),
            size_ptr);
        emit_nested_sized_array_default_headers(_builder.get(), alloca, sized_arr);
    } else {
        throw_error(static_cast<unsigned int>(k::diag::statement_diag::ERR_LOCAL_VAR_TYPE_UNRESOLVED), var_lexeme,
            "Variable '{}' has no initialisation expression; "
            "all variable declarations must have an initialiser (uninitialized variables are not yet supported)",
            {var.get_fq_name()});
    }

    // Step 3: Evaluate init expression (if any)
    if (_debug_info && _current_debug_scope) {
        _debug_info->declare_local_variable(*_builder, var, alloca, _current_debug_scope);
    }

    // Destroy any struct temporaries created during the init expression evaluation
    // Step 7: Emit expression temporaries cleanup
    emit_expression_temporaries_cleanup(var_lexeme);

}

llvm::Value* implementation_generator::union_live_state_ptr(llvm::Value* storage, union_type_def& udef) {
    auto* layout = llvm::dyn_cast<llvm::StructType>(udef.get_struct_type()->get_llvm_type());
    if (!layout || layout->getNumElements() < 2 || !layout->getElementType(0)->isIntegerTy(64)
        || !_context->module().getDataLayout().isLittleEndian()) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F024), {},
            "Union '{}' has an incompatible lifecycle layout", {udef.get_short_name()});
    }
    return _builder->CreateConstGEP1_64(_builder->getInt8Ty(), storage, 4, "union_live_state");
}

void implementation_generator::set_union_live_state(llvm::Value* storage, union_type_def& udef, bool live) {
    _builder->CreateStore(_builder->getInt32(live ? 1 : 0), union_live_state_ptr(storage, udef));
}

void implementation_generator::emit_union_copy_failure() {
    auto root = _unit.get_root_namespace();
    auto k_namespace = root && root->get_short_name() == "k" ? root
        : (root ? root->get_child_namespace("k") : nullptr);
    auto fatal = k_namespace ? k_namespace->get_aggregate("FatalError") : nullptr;
    if (!fatal) {
        fatal = _unit.get_or_create_imported_aggregate(k::name(false, {"k", "FatalError"}), _context);
    }
    std::shared_ptr<constructor> ctor;
    if (fatal) {
        for (const auto& candidate : fatal->constructors()) {
            if (candidate && candidate->get_parameter_size() == 1
                && type::are_equal(candidate->get_parameter(0)->get_type(),
                                   _context->from_type(primitive_type::INT))) {
                ctor = candidate;
                break;
            }
        }
    }
    if (!fatal || !ctor) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F031), {},
            "Cannot emit the union-copy runtime error: k::FatalError(int) is unavailable");
    }
    auto* llvm_ctor = _context->lookup_llvm_function(ctor);
    if (!llvm_ctor) {
        if (auto imported = std::dynamic_pointer_cast<imported_aggregate>(fatal)) {
            const auto* descriptor = imported->get_kdi_aggregate();
            const auto& constructors = fatal->constructors();
            for (size_t i = 0; descriptor && i < constructors.size()
                    && i < descriptor->constructors.size(); ++i) {
                if (constructors[i] != ctor) continue;
                const auto& imported_ctor = descriptor->constructors[i];
                if (!imported_ctor.llvm_def.empty() && !imported_ctor.mangled_name.empty()) {
                    llvm_ctor = _context->declare_llvm_function_from_def(
                        imported_ctor.llvm_def, imported_ctor.mangled_name);
                }
                break;
            }
        }
        if (!llvm_ctor) llvm_ctor = ensure_function_declared(*ctor);
    }
    _context->_functions[ctor] = llvm_ctor;

    // "UCOP": an unchecked failure to copy the active union alternative.
    auto code = value_expression::from_value(static_cast<int>(0x55434f50));
    auto temporary = temporary_construction_expression::make_shared(fatal->get_struct_type(), {code});
    temporary->set_type(fatal->get_struct_type()->get_reference());
    temporary->set_constructor(ctor);
    auto stmt = std::make_shared<throw_statement>(std::shared_ptr<statement>{});
    stmt->set_expression(temporary);

    auto* fn = _builder->GetInsertBlock()->getParent();
    llvm::IRBuilder<> entry(&fn->getEntryBlock(), fn->getEntryBlock().begin());
    auto* exception_storage = entry.CreateAlloca(_context->get_llvm_type(fatal->get_struct_type()),
                                                  nullptr, "union_copy_error");
    auto* saved_destination = _sret_destination;
    _sret_destination = exception_storage;
    visit_throw_statement(*stmt);
    _sret_destination = saved_destination;
    _builder->CreateUnreachable();
}

void implementation_generator::activate_default_union_alternative(
    llvm::Value* storage, union_type_def& udef) {
    auto* live = _builder->CreateLoad(_builder->getInt32Ty(), union_live_state_ptr(storage, udef));
    auto* fn = _builder->GetInsertBlock()->getParent();
    auto* activate = llvm::BasicBlock::Create(**_context, "union_default_activate", fn);
    auto* done = llvm::BasicBlock::Create(**_context, "union_default_activated", fn);
    _builder->CreateCondBr(_builder->CreateICmpEQ(live, _builder->getInt32(0)), activate, done);
    _builder->SetInsertPoint(activate);
    const auto* first = udef.get_alternative_by_global_index(0);
    auto bare = type::canonical(type::remove_const(type::canonical(first->resolved_type)));
    if (auto array = std::dynamic_pointer_cast<sized_array_type>(bare)) {
        // A zero-filled array has no elements to destroy until its size is published.
        auto* union_type = udef.get_struct_type()->get_llvm_type();
        auto* payload = _builder->CreateStructGEP(union_type, storage, 1, "union_default_payload");
        auto* count_ptr = _builder->CreateStructGEP(
            array->get_llvm_struct_type(), payload, sized_array_type::FIELD_SIZE, "union_default_count");
        _builder->CreateStore(_builder->getInt32(array->get_size()), count_ptr);
    }
    _builder->CreateStore(_builder->getInt32(2), union_live_state_ptr(storage, udef));
    _builder->CreateBr(done);
    _builder->SetInsertPoint(done);
}

void implementation_generator::emit_default_aggregate_cleanup(
    llvm::Value* storage, const std::shared_ptr<struct_type>& agg_type, bool protect_remaining) {
    auto profile = zero_state_of(agg_type, _unit.get_root_namespace());
    if (!profile.valid) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F024), {},
            "Cannot release the default state of '{}' field by field", {agg_type->to_string()});
    }
    std::vector<llvm::Value*> slots;
    for (const auto& leaf : profile.leaves) {
        llvm::Value* slot = storage;
        for (const auto& [step_type, index] : leaf.steps)
            slot = _builder->CreateStructGEP(step_type->get_llvm_type(), slot, index, "default_field");
        slots.push_back(slot);
    }
    // Stage and disarm every resource slot before running a destructor.  This
    // prevents reentrant writes through the enclosing union from corrupting a
    // slot that the cleanup pass has not visited yet.
    std::vector<llvm::Value*> staged_slots;
    llvm::IRBuilder<> entry(_builder->getContext());
    auto* fn = _builder->GetInsertBlock()->getParent();
    entry.SetInsertPoint(&fn->getEntryBlock(), fn->getEntryBlock().begin());
    call_argument_cleanup_scope remaining(*this, protect_remaining);
    for (size_t i = 0; i < slots.size(); ++i) {
        auto* staged = entry.CreateAlloca(_context->get_llvm_type(profile.leaves[i].leaf_type),
                                          nullptr, "default_resource_staging");
        auto* value = _builder->CreateLoad(
            _context->get_llvm_type(profile.leaves[i].leaf_type), slots[i]);
        _builder->CreateStore(value, staged);
        emit_transferred_value_reset(_builder.get(), slots[i], profile.leaves[i].leaf_type);
        staged_slots.push_back(staged);
        remaining.track_storage(profile.leaves[i].leaf_type, staged);
    }
    for (size_t i = slots.size(); i-- > 0;) {
        const auto& leaf_type = profile.leaves[i].leaf_type;
        if (type::is_sized_array(leaf_type)) {
            emit_default_slot_cleanup(_builder.get(), get_module(), _context->_functions,
                staged_slots[i], leaf_type, make_virtual_call_emitter());
        } else {
            emit_union_payload_cleanup(staged_slots[i], leaf_type, false, true);
        }
    }
    remaining.transfer();
}

llvm::Value* implementation_generator::emit_default_aggregate_empty(
    llvm::Value* storage, const std::shared_ptr<struct_type>& agg_type) {
    auto profile = zero_state_of(agg_type, _unit.get_root_namespace());
    if (!profile.valid) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F024), {},
            "Cannot inspect the default state of '{}' field by field", {agg_type->to_string()});
    }
    llvm::Value* empty = _builder->getTrue();
    for (const auto& leaf : profile.leaves) {
        llvm::Value* slot = storage;
        for (const auto& [step_type, index] : leaf.steps)
            slot = _builder->CreateStructGEP(step_type->get_llvm_type(), slot, index, "default_field");
        empty = _builder->CreateAnd(empty, emit_default_slot_empty(slot, leaf.leaf_type));
    }
    return empty;
}

llvm::Value* implementation_generator::emit_default_slot_empty(
    llvm::Value* slot, const std::shared_ptr<type>& slot_type) {
    auto bare = type::canonical(type::remove_const(type::canonical(slot_type)));
    auto* ptr_type = llvm::PointerType::get(_builder->getContext(), 0);
    auto load_unaligned = [&](llvm::Type* value_type, llvm::Value* ptr) {
        auto* value = _builder->CreateLoad(value_type, ptr);
        value->setAlignment(llvm::Align(1));
        return value;
    };
    if (auto callable = std::dynamic_pointer_cast<callable_type>(bare)) {
        if (!callable->is_owner()) return _builder->getTrue();
        auto* callable_llvm = _context->get_or_create_callable_llvm_type();
        auto* fn_value = load_unaligned(ptr_type, _builder->CreateStructGEP(callable_llvm, slot, 0));
        auto* ctx_value = load_unaligned(ptr_type, _builder->CreateStructGEP(callable_llvm, slot, 1));
        return _builder->CreateAnd(_builder->CreateIsNull(fn_value), _builder->CreateIsNull(ctx_value));
    }
    if (type::is_owner(bare)) {
        return _builder->CreateIsNull(load_unaligned(ptr_type, slot));
    }
    if (auto array = std::dynamic_pointer_cast<sized_array_type>(bare)) {
        // The element count is unpublished in an unconstructed aggregate: scan the declared extent.
        auto* fn = _builder->GetInsertBlock()->getParent();
        llvm::IRBuilder<> entry(&fn->getEntryBlock(), fn->getEntryBlock().begin());
        auto* all_empty = entry.CreateAlloca(entry.getInt1Ty(), nullptr, "default_array_empty");
        _builder->CreateStore(_builder->getTrue(), all_empty);
        emit_for_each_array_slot(_builder.get(), slot, array, [&](llvm::Value* element) {
            auto* element_empty = emit_default_slot_empty(element, array->get_subtype());
            _builder->CreateStore(_builder->CreateAnd(
                _builder->CreateLoad(_builder->getInt1Ty(), all_empty), element_empty), all_empty);
        });
        return _builder->CreateLoad(_builder->getInt1Ty(), all_empty);
    }
    auto st = std::dynamic_pointer_cast<struct_type>(bare);
    if (st && st->get_struct()) return emit_default_aggregate_empty(slot, st);
    auto nested = st ? find_union_by_struct_type(_unit.get_root_namespace(), st) : nullptr;
    if (!nested) {
        throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F024), {},
            "Cannot find union metadata while inspecting '{}'", {bare->to_string()});
    }
    auto* nested_type = nested->get_struct_type()->get_llvm_type();
    auto* disc = load_unaligned(_builder->getInt32Ty(), _builder->CreateStructGEP(nested_type, slot, 0));
    auto* state = load_unaligned(_builder->getInt32Ty(), union_live_state_ptr(slot, *nested));
    llvm::Value* untouched = _builder->CreateAnd(_builder->CreateICmpEQ(disc, _builder->getInt32(0)),
                                                 _builder->CreateICmpEQ(state, _builder->getInt32(0)));
    // Some default first alternatives can hold resources without being activated.
    const auto* first = nested->get_alternative_by_global_index(0);
    if (first && first->resolved_type) {
        auto first_type = type::canonical(type::remove_const(type::canonical(first->resolved_type)));
        auto first_callable = std::dynamic_pointer_cast<callable_type>(first_type);
        auto first_struct = std::dynamic_pointer_cast<struct_type>(first_type);
        auto* payload = _builder->CreateStructGEP(nested_type, slot, 1);
        if (holds_opaque_imported_state(first_type)) {
            untouched = _builder->CreateAnd(untouched, emit_storage_is_zero_filled(_builder.get(), payload,
                _context->module().getDataLayout().getTypeAllocSize(_context->get_llvm_type(first_type))));
        } else if (type::is_owner(first_type) || (first_callable && first_callable->is_owner())
                   || (first_struct && !first_struct->get_struct())) {
            untouched = _builder->CreateAnd(untouched, emit_default_slot_empty(payload, first_type));
        }
    }
    return _builder->CreateOr(_builder->CreateICmpEQ(disc, _builder->getInt32(-1)), untouched);
}

void implementation_generator::emit_union_payload_cleanup(
    llvm::Value* storage, const std::shared_ptr<type>& payload_type, bool protect_remaining,
    bool default_state) {
    auto bare = type::canonical(type::remove_const(type::canonical(payload_type)));
    if (auto owner = std::dynamic_pointer_cast<owner_type>(bare)) {
        emit_owner_cleanup_if_nonnull(_builder.get(), get_module(), _context->_functions,
            storage, owner->get_owned_type(), "union_owner", make_virtual_call_emitter());
    } else if (auto callable = std::dynamic_pointer_cast<callable_type>(bare)) {
        if (callable->is_owner()) {
            emit_owned_callable_cleanup_if_nonnull(_builder.get(), get_module(), storage,
                _context->get_or_create_callable_llvm_type(), "union_callable", make_virtual_call_emitter());
        }
    } else if (auto array = std::dynamic_pointer_cast<sized_array_type>(bare)) {
        // Unwinding would destroy the elements of an unconstructed array as live objects.
        call_argument_cleanup_scope remaining(*this, protect_remaining && !default_state);
        remaining.track_storage(bare, storage);
        auto* array_type = array->get_llvm_struct_type();
        auto* data_type = array->get_llvm_data_array_type();
        auto* count_ptr = _builder->CreateStructGEP(
            array_type, storage, sized_array_type::FIELD_SIZE, "union_array_count");
        auto* data_ptr = _builder->CreateStructGEP(
            array_type, storage, sized_array_type::FIELD_DATA, "union_array_data");
        auto* func = _builder->GetInsertBlock()->getParent();
        auto* test = llvm::BasicBlock::Create(**_context, "union_array_cleanup_test", func);
        auto* destroy = llvm::BasicBlock::Create(**_context, "union_array_cleanup_element", func);
        auto* done = llvm::BasicBlock::Create(**_context, "union_array_cleanup_done", func);
        _builder->CreateBr(test);
        _builder->SetInsertPoint(test);
        auto* count = _builder->CreateLoad(_builder->getInt32Ty(), count_ptr);
        _builder->CreateCondBr(_builder->CreateICmpNE(count, _builder->getInt32(0)), destroy, done);
        _builder->SetInsertPoint(destroy);
        auto* index = _builder->CreateSub(count, _builder->getInt32(1));
        _builder->CreateStore(index, count_ptr);
        auto* element = _builder->CreateInBoundsGEP(data_type, data_ptr,
            {_builder->getInt32(0), index}, "union_array_element");
        auto element_type = type::canonical(type::remove_const(type::canonical(array->get_subtype())));
        if (default_state && type::is_sized_array(element_type)) {
            emit_default_slot_cleanup(_builder.get(), get_module(), _context->_functions,
                element, element_type, make_virtual_call_emitter());
        } else {
            emit_union_payload_cleanup(element, array->get_subtype(), protect_remaining, default_state);
        }
        _builder->CreateBr(test);
        _builder->SetInsertPoint(done);
        remaining.transfer();
    } else if (auto st = std::dynamic_pointer_cast<struct_type>(bare)) {
        if (auto agg = st->get_struct()) {
            if (default_state) {
                emit_default_aggregate_cleanup(storage, st, protect_remaining);
            } else if (auto dtor = agg->get_destructor()) {
                if (auto* llvm_dtor = _context->lookup_llvm_function(dtor)) {
                    if (agg->has_vtable())
                        emit_virtual_destructor_call(_builder.get(), *agg, storage, make_virtual_call_emitter());
                    else
                        create_call_or_invoke(llvm_dtor->getFunctionType(), llvm_dtor, {storage});
                }
            } else if (struct_releases_fields_without_destructor(*agg)) {
                // Owners of a destructor-less struct are released field by field,
                // in reverse declaration order.
                std::vector<std::pair<unsigned, std::shared_ptr<type>>> fields;
                for (const auto& entry : agg->variables()) {
                    auto member = std::dynamic_pointer_cast<member_variable_definition>(entry.second);
                    if (!member || !type_releases_fields_without_destructor(member->get_type())) continue;
                    auto field = st->get_member(member->get_short_name());
                    if (field) fields.emplace_back(static_cast<unsigned>(field->index), member->get_type());
                }
                std::sort(fields.begin(), fields.end(),
                    [](const auto& a, const auto& b) { return a.first < b.first; });
                for (auto it = fields.rbegin(); it != fields.rend(); ++it) {
                    auto* field_ptr = _builder->CreateStructGEP(
                        st->get_llvm_type(), storage, it->first, "union_struct_field");
                    emit_union_payload_cleanup(field_ptr, it->second, protect_remaining);
                }
            }
        } else {
            auto nested = find_union_for_struct_type(_unit, st);
            if (!nested) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F024), {},
                    "Cannot find union metadata while destroying '{}'", {st->to_string()});
            }
            emit_union_cleanup(storage, *nested);
        }
    }
}

void implementation_generator::emit_union_cleanup(llvm::Value* storage, union_type_def& udef) {
    if (!udef.has_nontrivial_destructor_alternative()) return;
    auto* union_llvm_type = udef.get_struct_type()->get_llvm_type();
    auto* disc_ptr = _builder->CreateStructGEP(union_llvm_type, storage, 0, "union_dtor_disc_ptr");
    auto* disc_val = _builder->CreateLoad(llvm::Type::getInt32Ty(**_context), disc_ptr, "union_dtor_disc");

    auto* cur_fn = _builder->GetInsertBlock()->getParent();
    auto* merge_bb = llvm::BasicBlock::Create(**_context, "union_dtor_done", cur_fn);
    auto* dispatch_bb = llvm::BasicBlock::Create(**_context, "union_dtor_dispatch", cur_fn);
    auto* retest_bb = llvm::BasicBlock::Create(**_context, "union_dtor_retest", cur_fn);
    const auto* first = udef.get_alternative_by_global_index(0);
    auto first_type = first && first->resolved_type
        ? type::canonical(type::remove_const(type::canonical(first->resolved_type))) : nullptr;
    auto first_callable = std::dynamic_pointer_cast<callable_type>(first_type);
    if (has_default_nested_union(udef) || type::is_owner(first_type)
        || (first_callable && first_callable->is_owner())) {
        _builder->CreateBr(dispatch_bb);
    } else {
        auto* live = _builder->CreateLoad(_builder->getInt32Ty(), union_live_state_ptr(storage, udef));
        auto* default_unconstructed = _builder->CreateAnd(
            _builder->CreateICmpEQ(disc_val, _builder->getInt32(0)),
            _builder->CreateICmpEQ(live, _builder->getInt32(0)));
        _builder->CreateCondBr(default_unconstructed, merge_bb, dispatch_bb);
    }
    _builder->SetInsertPoint(dispatch_bb);
    const bool tracks_default = union_first_alternative_tracks_default(udef, _unit.get_root_namespace());
    auto alternatives = udef.all_alternatives_ptrs();
    disc_val = _builder->CreateLoad(llvm::Type::getInt32Ty(**_context), disc_ptr, "union_dtor_disc_retest");
    auto* switch_inst = _builder->CreateSwitch(disc_val, merge_bb, alternatives.size());
    for (const auto* alt : alternatives) {
        auto* case_bb = llvm::BasicBlock::Create(**_context,
            "union_dtor_alt" + std::to_string(alt->index), cur_fn);
        switch_inst->addCase(
            llvm::ConstantInt::get(llvm::Type::getInt32Ty(**_context), alt->index),
            case_bb);

        _builder->SetInsertPoint(case_bb);
        llvm::Value* escaped_default = nullptr;
        if (alt->index == 0 && tracks_default) {
            escaped_default = _builder->CreateICmpEQ(
                _builder->CreateLoad(_builder->getInt32Ty(), union_live_state_ptr(storage, udef)),
                _builder->getInt32(2));
        }
        _builder->CreateStore(_builder->getInt32(-1), disc_ptr);
        set_union_live_state(storage, udef, false);
        auto* storage_ptr = _builder->CreateStructGEP(union_llvm_type, storage, 1, "union_dtor_storage");
        if (escaped_default) {
            auto* default_bb = llvm::BasicBlock::Create(**_context, "union_dtor_default", cur_fn);
            auto* live_bb = llvm::BasicBlock::Create(**_context, "union_dtor_live", cur_fn);
            _builder->CreateCondBr(escaped_default, default_bb, live_bb);
            _builder->SetInsertPoint(default_bb);
            emit_union_payload_cleanup(storage_ptr, alt->resolved_type, true, true);
            _builder->CreateBr(retest_bb);
            _builder->SetInsertPoint(live_bb);
        }
        emit_union_payload_cleanup(storage_ptr, alt->resolved_type, true);
        _builder->CreateBr(retest_bb);
    }
    _builder->SetInsertPoint(retest_bb);
    disc_val = _builder->CreateLoad(llvm::Type::getInt32Ty(**_context), disc_ptr, "union_dtor_disc_reloaded");
    auto* active_bb = llvm::BasicBlock::Create(**_context, "union_dtor_reactivated", cur_fn);
    _builder->CreateCondBr(_builder->CreateICmpEQ(disc_val, _builder->getInt32(-1)), merge_bb, active_bb);
    _builder->SetInsertPoint(active_bb);
    _builder->CreateBr(dispatch_bb);
    _builder->SetInsertPoint(merge_bb);
}

void implementation_generator::emit_union_cleanup_on_reassign(llvm::Value* union_base, union_type_def& udef, size_t new_alt_idx) {
    if (!udef.has_nontrivial_destructor_alternative()) return;
    // An already-active object is assigned in place by the caller.
    auto* union_llvm_type = udef.get_struct_type()->get_llvm_type();
    auto* disc_ptr = _builder->CreateStructGEP(union_llvm_type, union_base, 0, "union_reassign_disc_ptr");
    auto* disc_val = _builder->CreateLoad(llvm::Type::getInt32Ty(**_context), disc_ptr, "union_reassign_disc");
    auto* cur_fn = _builder->GetInsertBlock()->getParent();
    auto* merge_bb = llvm::BasicBlock::Create(**_context, "union_reassign_done", cur_fn);
    auto* already_new = _builder->CreateICmpEQ(disc_val,
        llvm::ConstantInt::get(llvm::Type::getInt32Ty(**_context), new_alt_idx), "union_already_new");
    auto* need_cleanup_bb = llvm::BasicBlock::Create(**_context, "union_reassign_cleanup", cur_fn);
    auto* alt = udef.get_alternative_by_global_index(new_alt_idx);
    auto alt_type = alt ? type::canonical(type::remove_const(alt->resolved_type)) : nullptr;
    auto callable = std::dynamic_pointer_cast<callable_type>(alt_type);
    llvm::Value* skip_cleanup = already_new;
    if (new_alt_idx == 0 && union_first_alternative_tracks_default(udef, _unit.get_root_namespace())) {
        // An escaped default alternative is not an object that can be reassigned in place.
        auto* escaped = _builder->CreateICmpEQ(
            _builder->CreateLoad(_builder->getInt32Ty(), union_live_state_ptr(union_base, udef)),
            _builder->getInt32(2));
        skip_cleanup = _builder->CreateAnd(already_new, _builder->CreateNot(escaped));
    }
    if (type::is_owner(alt_type) || (callable && callable->is_owner()))
        _builder->CreateBr(need_cleanup_bb);
    else
        _builder->CreateCondBr(skip_cleanup, merge_bb, need_cleanup_bb);

    _builder->SetInsertPoint(need_cleanup_bb);
    emit_union_cleanup(union_base, udef);
    _builder->CreateBr(merge_bb);
    _builder->SetInsertPoint(merge_bb);
}

} // namespace k::model::gen
