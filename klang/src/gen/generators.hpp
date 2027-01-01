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

#ifndef KLANG_GENERATORS_HPP
#define KLANG_GENERATORS_HPP

#include <optional>
#include <stack>
#include <variant>
#include <map>
#include <set>
#include <vector>

#include <llvm/ADT/STLExtras.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>

#include <llvm/ExecutionEngine/Orc/Core.h>
#include <llvm/ExecutionEngine/Orc/IRCompileLayer.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>

#include "../model/model.hpp"
#include "../model/model_visitor.hpp"

#include "../common/logger.hpp"
#include "../lex/lexer.hpp"

#include "../compiler.hpp"
#include "debug_info.hpp"


namespace k {
class compiler;
}

namespace llvm {
class DIScope;
}

namespace k::model::gen {

/**
 * Emitter used to materialise the actual call instruction of a virtual dispatch.
 * Declared identically in gen_helpers.hpp (redundant alias declarations of the
 * same type are well-formed).
 */
using virtual_call_emitter = std::function<llvm::Value*(llvm::FunctionType*, llvm::Value*,
    const std::vector<llvm::Value*>&, const std::string&)>;

class jit;
/**
 * Returns true if a return type requires sret (structure-return) ABI:
 * i.e. non-primitive aggregate types (struct, class, interface, array).
 */
inline bool needs_sret_return(const std::shared_ptr<k::model::type>& ret_type) {
    if (!ret_type) return false;
    auto t = k::model::type::remove_const(ret_type);
    return k::model::type::is_struct(t) || k::model::type::is_array(t) || k::model::type::is_sized_array(t);
}

/**
 * Name of the internal global (pointer to `void(void* exception)`) read by the
 * generated C `main` guard when an exception reaches it. It defaults to a
 * function calling abort(); jit::add_module() replaces it with a host callback.
 */
inline constexpr const char* k_main_uncaught_handler_global = "__k_main_uncaught_handler";

/** Value returned by the generated C `main` when a host handler returns after an uncaught exception (128 + SIGABRT). */
inline constexpr int k_main_uncaught_status = 134;

class generation_error : public k::log::compiler_error {
public:
    explicit generation_error(k::log::diagnostic diag)
        : k::log::compiler_error(std::move(diag)) {}
};


/**
 * First pass of IR generation.
 * Will generate global variables and function declarations.
 * Function implementation and global variable initialization will be done later with implementation_generator.
 * Used to ensure all declarations are done and accessible, useful for nesting and out-of-order declaration.
 */
class declaration_generator : public default_model_visitor, protected k::log::logger_relay {
protected:
    k::compiler& _compiler;
    unit& _unit;

    std::shared_ptr<context> _context;

    std::unique_ptr<llvm::IRBuilder<>> _builder;

    llvm::Value* _value;

    std::stack<std::shared_ptr<aggregate>> _struct_stack;

    [[noreturn]] void throw_error(unsigned int code, const lex::opt_any_lexeme& lexeme, const std::string& message, const std::vector<std::string>& args = {}) {
        auto diag = k::log::diagnostic::make_error(code, message, args);
        if (lexeme) diag.at(*lexeme);
        logger_relay::report(diag);
        throw generation_error(std::move(diag));
    }


public:
    declaration_generator(k::log::logger& logger, k::compiler& compiler, std::shared_ptr<context> context, unit& unit);

    llvm::Module& get_module();

    void visit_unit(unit &) override;

    void visit_namespace(ns &) override;
    void visit_function(function &) override;
    void visit_aggregate(aggregate&) override;
    void visit_klass(klass&) override;
    void visit_interface(interface&) override;
    void visit_annotation_type(annotation_type&) override;
    void visit_enumeration(enumeration&) override;
    void visit_union(union_type_def&) override;
    void visit_member_variable_definition(member_variable_definition&) override;
    void visit_global_variable_definition(global_variable_definition &) override;

    /**
     * No-op: global tool functions (global ctor / dtor) are created directly
     * by the implementation_generator with InternalLinkage.  Declaring them
     * here would produce a bodyless declaration that conflicts with InternalLinkage.
     */
    void visit_global_tool_function(global_tool_function&) override;

    /**
     * Emit the @_KVT<mangled> vtable global stub and declare $impl / thunk
     * function variants for a polymorphic class aggregate.
     * Called from visit_klass for class aggregates only.
     */
    void emit_vtable_stub(klass& st);

    /**
     * Emit LLVM GlobalAlias entries for all redirected functions
     * in the given namespace and its children (aggregates, sub-namespaces).
     */
    void emit_redirect_aliases(ns& nspc);

    /**
     * Emit LLVM GlobalAlias entries for all redirected functions
     * in the given aggregate and its nested aggregates.
     */
    void emit_redirect_aliases_from_aggregate(aggregate& agg);

    /**
     * Emit a single LLVM GlobalAlias for a redirected function.
     * No-op if the function is not redirected.
     */
    void emit_redirect_alias(function& fn);

    void visit_block(block&) override;
    void visit_return_statement(return_statement&) override;
    void visit_break_statement(break_statement&) override;
    void visit_continue_statement(continue_statement&) override;
    void visit_throw_statement(throw_statement&) override;
    void visit_try_catch_statement(try_catch_statement&) override;
    void visit_catch_clause(catch_clause&) override;
    void visit_if_else_statement(if_else_statement&) override;
    void visit_while_statement(while_statement&) override;
    void visit_switch_statement(switch_statement&) override;
    void visit_case_statement(case_statement&) override;
    void visit_default_statement(default_statement&) override;
    void visit_for_statement(for_statement&) override;
    void visit_foreach_statement(foreach_statement&) override;
    void visit_expression_statement(expression_statement&) override;
    void visit_variable_statement(variable_statement&) override;

    void generate();

    /** Declare construction contexts after all class declarations are visible. */
    void declare_construction_contexts();
};

/** True for an expression that yields a freshly produced owner (call, callable call, new, move). */
bool is_fresh_owner_producer(const std::shared_ptr<expression>& source);

/** True when `member` is the callee of a method call whose result cannot alias the receiver. */
bool is_by_value_receiver_call(member_of_expression& member);


/**
 * Really achieve function implementations and global variable initialization.
 * Must be run after declaration_generator.
 */
/**
 * Which variant of a constructor or destructor of a class with virtual bases is being emitted.
 * The complete-object variant (C1/D1) owns the virtual bases of the closure; the base-object
 * variant (C2/D2) holds the canonical body and treats them as already live.
 */
enum class ctor_variant_mode { single, complete, base_object };

/** Canonical live receiver order shared by context generation and C2 emission. */
std::vector<construction_receiver_info> collect_construction_receivers(aggregate& agg);
/** Resolve local or KDI synthetic base/collector field names for codegen walks. */
std::optional<struct_type::field> find_construction_field_for_codegen(
    const std::shared_ptr<aggregate>& containing,
    const std::shared_ptr<aggregate>& target,
    const std::string& prefix, const std::string& raw_name,
    bool pointer_field);
std::string construction_context_thunk_prefix(const construction_vtable_context& context);

class implementation_generator : public default_model_visitor, protected k::log::logger_relay {
protected:
    k::compiler& _compiler;
    unit& _unit;

    std::shared_ptr<context> _context;

    std::unique_ptr<llvm::IRBuilder<>> _builder;

    llvm::Value* _value;

    // These results describe only the current, untracked raw-pointer ABI.
    struct place_result {
        llvm::Value* address;
    };
    struct value_result {
        llvm::Value* value;
    };
    struct legacy_result {
        llvm::Value* value;
    };
    using expression_result = std::variant<place_result, value_result, legacy_result>;

    struct expression_result_frame {
        const expression* target;
        std::optional<expression_result> result;
    };
    // Only the frame's target may publish into it; nested legacy visitors
    // still exchange their results through the checked raw ABI bridge.
    expression_result_frame* _expression_result_frame = nullptr;

    value_result load_place(place_result place, llvm::Type* type, const llvm::Twine& name = "");
    static value_result address_of_place(place_result place);
    static place_result dereference_address(value_result address);
    expression_result evaluate_expression(expression& expr);
    void publish_expression_result(expression& expr, expression_result result);
    llvm::Value* checked_legacy_result(const expression_result& result);
    place_result require_place(const expression_result& result, expression& source);
    value_result require_value(const expression_result& result, expression& source);

    std::unique_ptr<debug_info_emitter> _debug_info;
    llvm::DIScope* _current_debug_scope = nullptr;

    std::stack<std::shared_ptr<aggregate>> _struct_stack;
    std::shared_ptr<function> _current_function;

    /** Function whose complete-object / base-object variants are being emitted, and the active one. */
    const function* _variant_target = nullptr;
    ctor_variant_mode _variant_mode = ctor_variant_mode::single;

    /** Variant being emitted for the function currently generated. */
    ctor_variant_mode current_variant() const {
        return _current_function && _variant_target == _current_function.get()
            ? _variant_mode : ctor_variant_mode::single;
    }

    /** Stack of active cleanup BasicBlocks, one per block with destructible local variables. */
    std::stack<llvm::BasicBlock*> _cleanup_blocks;
    /** Parallel stack: for each cleanup block, the list of variable_statements to destroy (declaration order). */
    std::stack<std::vector<std::shared_ptr<variable_statement>>> _cleanup_vars_stack;
    /** Innermost exception-context depth belonging to each cleanup scope. */
    std::stack<unsigned> _cleanup_scope_depth_stack;

    /** Stack of loop or switch exit blocks for 'break' statements. */
    std::stack<llvm::BasicBlock*> _loop_exit_blocks;

    /** Stack of loop continue blocks for 'continue' statements. */
    std::stack<llvm::BasicBlock*> _loop_continue_blocks;

    /**
     * Stack: cleanup stack depth at each loop or switch entry (for scoped cleanup on break).
     * Loops and switches push here; only loops push to the continue stacks below.
     */
    std::stack<size_t> _loop_cleanup_depth;

    /** Per active switch: label statement -> pre-created basic block. */
    std::vector<std::map<const statement*, llvm::BasicBlock*>> _switch_label_blocks;

    /** Per active switch: labels whose block has been inserted in the function. */
    std::vector<std::set<const statement*>> _switch_placed_labels;

    /**
     * Hidden slot of each type-case binding label: the adjusted pointer of the successful cast,
     * stored by the label dispatch or by the fallthrough from the preceding binding label.
     * The user-visible binding variable is only a copy of it.
     */
    std::map<const case_statement*, llvm::AllocaInst*> _case_binding_slots;
    /** Static binding labels whose statement is being generated, with the depth of their switch. */
    std::vector<std::pair<case_statement*, size_t>> _case_binding_regions;

    /** Per active switch: the selected object a binding designates (the selector itself, or the hidden variable). */
    std::vector<llvm::Value*> _switch_binding_objects;

    /** Stack: cleanup stack depth at each loop entry (for scoped cleanup on continue). */
    std::stack<size_t> _continue_cleanup_depth;

    /** Parallel stack: for each cleanup block, the list of owner-typed PARAMETERS to destroy (function body only). */
    std::stack<std::vector<std::shared_ptr<parameter>>> _owner_params_stack;

    /** Stack of struct-typed by-value parameters that need destructor calls at function exit. */
    std::stack<std::vector<std::shared_ptr<parameter>>> _struct_params_stack;

    struct expression_temporary_cleanup {
        llvm::AllocaInst* alloca = nullptr;
        llvm::Function* destructor = nullptr;
        std::shared_ptr<sized_array_type> array_type;
        std::shared_ptr<union_type_def> union_type;
        llvm::Value* live = nullptr;
        std::shared_ptr<type> owned_object_type; // set for an owner rvalue slot (alloca holds the pointer)
    };

    /**
     * Temporary expression objects created during expression evaluation.
     * Supports:
     *  - struct/object temporary with destructor call
     *  - sized-array temporary with per-element cleanup
     * Destroyed in reverse creation order at end of full-expression.
     */
    std::vector<expression_temporary_cleanup> _expression_temporaries;

    /** Per-function alloca for return value (used when destructions must happen before a return). */
    llvm::AllocaInst* _retval_alloca = nullptr;

    /** sret pointer argument for functions returning non-primitive types.
     *  When non-null, the callee writes the return value into this pointer instead of
     *  returning an LLVM aggregate.  Set during visit_function prologue. */
    llvm::Value* _sret_ptr = nullptr;

    /** NRVO candidate variable — when non-null, this variable's alloca is aliased to _sret_ptr
     *  so it is constructed directly into the caller's destination. */
    std::shared_ptr<variable_statement> _nrvo_candidate;

    /** Destination pointer for sret calls from variable declarations or return statements.
     *  When non-null, visit_function_invocation_expression uses this pointer as the sret
     *  destination instead of creating a temporary. Set by visit_variable_statement or
     *  visit_return_statement. */
    llvm::Value* _sret_destination = nullptr;

    /** When non-null, link-related null-checks (link rebind from nullable source, dynamic cast
     *  to link with null_is_fatal) branch to this block on null instead of calling a fatal trap.
     *  Set by visit_if_else_statement to the else-block (or continue-block when there is no else)
     *  so that a failing link assignment in an if-condition acts as a false value.
     *  Saved/restored for nested if-statements. */
    llvm::BasicBlock* _null_failure_bb = nullptr;

    /** When non-null, union alternative discriminant mismatch checks branch to this
     *  block instead of trapping. Used for if-condition variable soft-fail semantics
     *  (if-let on union sub-type access), and saved/restored for nested if-statements. */
    llvm::BasicBlock* _union_failure_bb = nullptr;

    /** When true, the next union member access will NOT emit a runtime
     *  discriminant check.  Set to true before evaluating the LHS of an
     *  assignment to a union alternative, and reset after evaluation. */
    bool _skip_union_disc_check = false;

    /** Exception handling context for a single try-catch level. */
    struct eh_landing_context {
        llvm::BasicBlock* lpad_bb;        ///< The landing pad block (invoke unwinds here)
        llvm::BasicBlock* dispatch_bb;    ///< The typeinfo dispatch block
        llvm::AllocaInst* exc_ptr_alloca; ///< Alloca holding the exception pointer
        llvm::AllocaInst* exc_sel_alloca; ///< Alloca holding the exception selector
        unsigned depth = 0;               ///< Nesting depth (higher = innermost)
        bool has_handler = false;        ///< This or an enclosing try has catch clauses
    };

    /** Stack of landing pad contexts for try-catch exception handling.
     *  When non-empty, top() is the context for the innermost enclosing
     *  try-catch — function calls within the try body should invoke to
     *  top().lpad_bb instead of using a plain call. */
    std::stack<eh_landing_context> _landing_pad_stack;

    struct caught_exception_metadata {
        llvm::AllocaInst* chain;
        llvm::AllocaInst* type;
    };
    std::vector<caught_exception_metadata> _caught_exception_metadata;

    struct pending_exception_metadata {
        llvm::AllocaInst* chain;
        llvm::AllocaInst* type;
    };

    pending_exception_metadata save_pending_exception_metadata();
    void restore_pending_exception_metadata(const pending_exception_metadata& metadata);

    /** Cleanup landing pad context for exception unwinding.
     *  Each block scope with destructible variables gets its own cleanup landing
     *  pad so that exceptions unwind through proper destructor/owner cleanup. */
    struct cleanup_lpad_context {
        llvm::BasicBlock* lpad_bb;            ///< The landing pad BB (invoke unwind target)
        llvm::BasicBlock* cleanup_code_bb;    ///< BB that runs the actual cleanup code
        /// What to do after this scope's cleanup:
        enum continuation_kind { RESUME, CHAIN_TO_OUTER_CLEANUP, CHAIN_TO_CATCH_DISPATCH };
        continuation_kind continuation;
        llvm::BasicBlock* chain_target_bb;    ///< Target BB for chaining (outer cleanup code or catch dispatch)
        llvm::AllocaInst* catch_exc_alloca;   ///< Catch context exc_ptr alloca (for CHAIN_TO_CATCH_DISPATCH)
        llvm::AllocaInst* catch_exc_sel_alloca; ///< Catch context exc_sel alloca (for CHAIN_TO_CATCH_DISPATCH)
        unsigned depth = 0;                   ///< Nesting depth (higher = innermost)
    };

    /** Stack of cleanup landing pad contexts.
     *  When non-empty, top() is the context for the innermost block scope
     *  with destructible variables. */
    std::stack<cleanup_lpad_context> _cleanup_lpad_stack;

    class call_argument_cleanup_scope {
        implementation_generator& _gen;
        struct entry {
            llvm::Value* storage;
            llvm::AllocaInst* live;
            std::shared_ptr<type> value_type;
            std::shared_ptr<variable_statement> variable;
            bool borrowed = false; ///< Borrowed owner rvalue: destroyed by the statement end after a normal call
            llvm::Function* static_destructor = nullptr;
            std::optional<expression_temporary_cleanup> temporary;
        };
        std::vector<entry> _entries;
        cleanup_lpad_context _context{};
        bool _enabled;
        bool _has_local_catch = false;
        int _uncaught_exceptions;
        call_argument_cleanup_scope* _previous_active = nullptr;
    public:
        call_argument_cleanup_scope(implementation_generator& gen, bool enabled);
        ~call_argument_cleanup_scope() noexcept(false);
        /** Protect a pointer slot holding a borrowed owner rvalue until the call returns normally. */
        void track_borrowed_owner(llvm::Value* slot, const std::shared_ptr<type>& owner_type);
        llvm::Value* track(const std::shared_ptr<type>& value_type, llvm::Value* value);
        /** A non-null @p static_destructor (a base-object destructor) replaces the value cleanup. */
        void track_storage(const std::shared_ptr<type>& value_type, llvm::Value* storage,
                           llvm::Function* static_destructor = nullptr);
        void track_variable(const std::shared_ptr<variable_statement>& variable);
        llvm::AllocaInst* track_temporary(const expression_temporary_cleanup& temporary);
        void transfer();
    };

    class cleanup_fault_guard {
        implementation_generator& _gen;
        llvm::BasicBlock* _retry;
        llvm::BasicBlock* _lpad;
        bool _has_catch;
        bool _open = true;
    public:
        cleanup_fault_guard(implementation_generator& gen, llvm::BasicBlock* retry, bool has_catch);
        ~cleanup_fault_guard();
        void close();
    };

    /** Shared depth counter for landing pad nesting.
     *  Incremented each time a landing pad or cleanup lpad is pushed.
     *  Used by create_call_or_invoke to determine the innermost handler. */
    unsigned _lpad_depth_counter = 0;
    call_argument_cleanup_scope* _active_argument_cleanup = nullptr;

    /**
     * Statement-wide unwind protection for borrowed owner temporaries.
     * Created lazily when the first borrowed owner is registered outside any argument
     * scope, pushed on `_cleanup_lpad_stack`, and finished by the full-expression cleanup.
     */
    struct statement_unwind_guard {
        cleanup_lpad_context context{};
        bool has_local_catch = false;
        struct entry {
            llvm::Value* slot;
            llvm::AllocaInst* live;
            std::shared_ptr<type> owned_type;
        };
        std::vector<entry> entries;
    };
    std::shared_ptr<statement_unwind_guard> _statement_guard;

    /** Build a cleanup landing-pad context chained to the innermost outer handler and push it. */
    void push_cleanup_context(cleanup_lpad_context& context, bool& has_local_catch);
    /** Protect a borrowed owner slot until the statement's temporaries are cleaned up. */
    void guard_borrowed_owner(llvm::Value* slot, const std::shared_ptr<type>& owned_type);
    /** Live flag of a guarded slot, or null when the slot is not guarded. */
    llvm::AllocaInst* guarded_owner_live_flag(llvm::Value* slot) const;
    /** Pop the guard and emit its unwind blocks; a no-op when no guard exists. */
    void finish_statement_guard();
    /** True for an owner-producing argument cast that borrows a fresh temporary. */
    static bool is_borrowed_owner_argument(const std::shared_ptr<expression>& arg);
    /**
     * Evaluate constructor arguments and call `ctor` on `this_ptr` for `new` forms.
     * Struct prvalues (sret temporaries) are loaded and passed by value, and
     * owning arguments are protected until the constructor takes them over.
     */
    void call_new_constructor(const lex::opt_any_lexeme& lexeme, const std::string& type_name,
                              const constructor& ctor_decl, llvm::Function* ctor, llvm::Value* this_ptr,
                              const std::vector<std::shared_ptr<expression>>& arguments);
    unsigned _function_cleanup_depth = 0;
    std::shared_ptr<variable_statement> _pending_return_result;
    // Constructed array result protected while callee return cleanup runs.
    llvm::Value* _pending_return_storage = nullptr;
    std::shared_ptr<sized_array_type> _pending_return_storage_type;

    /** Per-function shared alloca for storing the exception pointer during unwinding.
     *  Created once at function entry when the function has any cleanup obligations.
     *  All cleanup landing pads in the function share this slot. */
    llvm::AllocaInst* _exc_ptr_slot = nullptr;

    /** Per-function shared alloca for storing the exception selector during unwinding. */
    llvm::AllocaInst* _exc_sel_slot = nullptr;

    /** Per-variable construction flags for struct-with-dtor variables.
     *  Maps variable_statement → i1 alloca (false = not constructed, true = constructed).
     *  Used by cleanup landing pads to avoid calling destructors on unconstructed objects. */
    std::map<std::shared_ptr<variable_statement>, llvm::AllocaInst*> _dtor_flags;
    /** Cleared before destroying a by-value parameter, including on the normal path. */
    std::map<std::shared_ptr<parameter>, llvm::AllocaInst*> _struct_param_dtor_flags;
    /** Failed constructors unwind completed subobjects, never the enclosing object. */
    std::map<std::shared_ptr<variable_definition>, llvm::AllocaInst*> _constructor_member_dtor_flags;
    std::vector<std::shared_ptr<variable_definition>> _constructor_initialized_members;

    /** Last base-subobject constructor statement: vptrs are re-installed right after it. */
    const statement* _vptr_reinstall_after = nullptr;

    /** Catch/finally boundary to leave on early exit (return/break/continue). */
    struct finally_context {
        std::shared_ptr<block> finally_body;  ///< The finally body block to emit
        bool in_catch = false;                ///< Whether we are inside a catch body
        lex::opt_any_lexeme origin_lexeme;    ///< Source anchor for synthetic finally emission
        size_t cleanup_scope_depth = 0;
        unsigned outer_lpad_depth = 0;
        llvm::AllocaInst* abandoned_exception = nullptr;
    };

    /** On early exit, end catches and emit finally blocks up to the relevant boundary. */
    std::stack<finally_context> _finally_stack;

    /** Stack: finally stack depth at each loop or switch entry (for break scoping). */
    std::stack<size_t> _loop_finally_depth;

    /** Stack: finally stack depth at each loop entry (for continue scoping). */
    std::stack<size_t> _continue_finally_depth;

    /**
     * Emit a function call or invoke instruction depending on exception context.
     * When inside a try-catch (_landing_pad_stack non-empty), emits an invoke
     * instruction that unwinds to the current landing pad on exception.
     * Otherwise, emits a plain call instruction.
     *
     * @param fn_type   The LLVM function type.
     * @param callee    The callee value (function pointer).
     * @param args      Arguments to the call.
     * @param name      Optional name for the result value.
     * @return          The call/invoke instruction's return value.
     */
    llvm::Value* create_call_or_invoke(llvm::FunctionType* fn_type, llvm::Value* callee,
                                       llvm::ArrayRef<llvm::Value*> args,
                                       const llvm::Twine& name = "");

    /**
     * Overload for FunctionCallee (from getOrInsertFunction).
     */
    llvm::Value* create_call_or_invoke(llvm::FunctionCallee callee,
                                       llvm::ArrayRef<llvm::Value*> args,
                                       const llvm::Twine& name = "");
    llvm::Value* create_constructor_call(const constructor& ctor, llvm::Function* callee,
                                        llvm::ArrayRef<llvm::Value*> args,
                                        const llvm::Twine& name = "");

    /**
     * Return a pointer to the calling thread's exception-dispatch slot.
     *
     * The typeinfo chain and primary typeinfo of the exception currently being
     * thrown used to live in a plain module-level global. That was wrong twice
     * over: every K module emitted its own definition (so a throw performed in
     * libk.so and a catch performed in JIT-compiled code used two different
     * variables), and the state was shared by all threads (so two threads
     * throwing concurrently corrupted each other).
     *
     * The state now lives in a single thread-local variable owned by the libk C
     * runtime, reached through an accessor function. Going through a call rather
     * than a `thread_local` LLVM global keeps the generated code free of TLS
     * relocations, which the ORC JIT does not support for symbols imported from
     * a shared library.
     *
     * @param accessor_name  "__k_thrown_typeinfo_chain_addr" or
     *                       "__k_thrown_typeinfo_addr".
     * @return The address of the slot, as an LLVM value.
     */
    llvm::Value* get_thrown_state_slot(const char* accessor_name);

    /**
     * Build the call emitter to hand to emit_virtual_dispatch_call so that the
     * indirect vtable call is emitted as an `invoke` whenever an exception
     * context is active. Without it the virtual call gets no unwind edge and
     * exceptions thrown by the callee escape the enclosing try block.
     */
    virtual_call_emitter make_virtual_call_emitter() {
        return [this](llvm::FunctionType* ft, llvm::Value* callee,
                      const std::vector<llvm::Value*>& args,
                      const std::string& name) -> llvm::Value* {
            return create_call_or_invoke(ft, callee, args, name);
        };
    }

    /**
     * Return the current innermost unwind destination (cleanup or catch landing pad),
     * or nullptr if no exception context is active. Uses depth-based priority.
     */
    llvm::BasicBlock* current_unwind_dest() const;

    /** Emit cleanup for one scope's local variables in reverse declaration order. */
    void emit_scope_variable_cleanup(const std::vector<std::shared_ptr<variable_statement>>& scope_vars,
                                     const std::string& owner_cleanup_name,
                                     bool use_dtor_flags = false,
                                     const std::shared_ptr<variable_statement>& extra_skip = nullptr);

    /** Exit lexical cleanup and finally scopes in innermost-first order. */
    void emit_early_exit_cleanup(size_t scope_count, size_t finally_count,
                                 const std::string& owner_cleanup_name,
                                 const lex::opt_any_lexeme& fallback_lexeme,
                                 const std::shared_ptr<variable_statement>& extra_skip = nullptr);

    void emit_abandoned_exception_cleanup(llvm::Value* exception);
    void emit_pending_exception_finally(const std::shared_ptr<block>& body,
                                        llvm::AllocaInst* exception,
                                        const lex::opt_any_lexeme& origin);

    /** Emit cleanup for active function parameters owned by the current frame. */
    void emit_active_parameter_cleanup(const std::string& owner_cleanup_name);

    [[noreturn]] void throw_error(unsigned int code, const lex::opt_any_lexeme& lexeme, const std::string& message, const std::vector<std::string>& args = {}) {
        auto diag = k::log::diagnostic::make_error(code, message, args);
        if (lexeme) diag.at(*lexeme);
        logger_relay::report(diag);
        throw generation_error(std::move(diag));
    }


public:
    implementation_generator(k::log::logger& logger, k::compiler& compiler, std::shared_ptr<context> context, unit& unit);

    llvm::Module& get_module();

    void visit_unit(unit &) override;

    void visit_namespace(ns &) override;
    void visit_function(function &) override;
    void visit_global_constructor_function(global_constructor_function&) override;
    void visit_global_destructor_function(global_destructor_function&) override;
    void visit_global_main_function(global_main_function&) override;
    void visit_aggregate(aggregate&) override;
    void visit_klass(klass&) override;
    void visit_interface(interface&) override;
    void visit_annotation_type(annotation_type&) override;
    void visit_enumeration(enumeration&) override;
    void visit_member_variable_definition(member_variable_definition&) override;

    // ── global main entry point helpers (defined in gen_unit.cpp) ────────────
    void emit_global_main_body(global_main_function&);
    void wrap_main_with_abort_guard(llvm::Function&);

    // ── visit_klass extracted helpers (defined in gen_class.cpp) ─────────────

    /** Check if this module imports libk (directly or transitively). */
    bool has_libk_import() const;

    /** Patch the RTTI global with real vtable pointers, base/nested/enclosing lists,
     *  flags, annotations, and function/constructor descriptors. */
    void patch_rtti_global(klass& klass);

    /** Fill the primary vtable with resolved function pointers. */
    void fill_primary_vtable(klass& klass);

    /** Get or create the synthetic drop function for an owned closure aggregate. */
    llvm::Function* get_or_create_closure_drop_function(const std::shared_ptr<aggregate>& closure_agg);

    /** Build secondary vtables from model_materializer pre-computed specs. */
    void fill_secondary_vtables(klass& klass);

    /** Build secondary vtables for imported (external) base classes. */
    void fill_imported_base_vtables(klass& klass);

    /** Fill all declared construction contexts after function bodies exist. */
    void fill_construction_contexts();

    /** Current C1 self context or the trailing context argument of C2. */
    llvm::Value* current_construction_context();
    /** Select a direct-base or virtual-base child from a context record. */
    llvm::Value* construction_child_context(llvm::Value* context,
                                             bool virtual_base, size_t index);
    /** Select a child context by the synthetic base field name. */
    llvm::Value* construction_child_context_for_field(
        llvm::Value* context, const std::shared_ptr<aggregate>& owner,
        const std::string& field_name);
    /** Install the current construction view on this class and its receivers. */
    void emit_construction_vptr_store(klass& klass, llvm::Value* this_ptr,
                                      llvm::Value* context);
    bool has_inline_vptr_subobject(klass& owner, aggregate& target);
    void visit_global_variable_definition(global_variable_definition &) override;

    /** Map of generated thread-local initialization functions. */
    std::unordered_map<const global_variable_definition*, llvm::Function*> _tls_init_functions;

    /** Set of global_variable_definition currently being initialized in their TLS init function.
     *  Prevents recursion in visit_symbol_expression. */
    std::unordered_set<const global_variable_definition*> _tls_constructing_vars;

    /** Determine whether a thread-local variable requires a lazy TLS init function. */
    bool needs_tls_init_function(const global_variable_definition& var);

    /** Get or create the lazy thread-local initialization function for a variable. */
    llvm::Function* get_or_create_tls_init_function(global_variable_definition& var);

    /** Get the pointer to a global (or thread-local) variable, initializing it if necessary. */
    llvm::Value* get_global_or_thread_local_variable_pointer(global_variable_definition& var);

    /**
     * Fill the @_KVT<mangled> vtable global constant with the actual function pointers
     * and offset-to-top values for a polymorphic class.
     * Called from visit_klass for class aggregates.
     */
    void fill_vtable(klass& st);

    /**
     * Get or create an adjustment thunk for `func` when dispatched from the secondary
     * base sub-object at `sub_object_offset` bytes.
     * Returns the LLVM function for the thunk, creating it if necessary.
     */
    llvm::Function* get_or_create_thunk(structure& st, function& func,
                                        ptrdiff_t sub_object_offset,
                                        size_t section_index);

    /**
     * Emit vptr store instructions at the start of a constructor body.
     * @param b            The IRBuilder positioned at the entry of the constructor.
     * @param st           The class owning the constructor.
     * @param this_val     The 'this' pointer LLVM value.
     * @param is_complete  True for C1 (complete-object ctor), false for C2 (base-object ctor).
     */
    void emit_vptr_stores(llvm::IRBuilder<>& b, structure& st,
                          llvm::Value* this_val, bool is_complete);

    // ── visit_function extracted helpers (defined in gen_function.cpp) ────────

    /**
     * Emit constructor pre-block IR: zero-init, parent pointer store, generated copy
     * constructor memberwise copy, standalone virtual base initialization.
     * @return true if the function was fully handled (e.g. generated copy ctor) and
     *         visit_function should return immediately.
     */
    bool emit_constructor_pre_block(function& function, llvm::Function* func);

    /**
     * Emit compiler-generated copy assignment operator (operator=) memberwise copy.
     * @return true if the function was fully handled and visit_function should return.
     */
    bool emit_copy_assignment_operator(function& function, llvm::Function* func);

    /**
     * Store the vptrs of the class under construction. Used once its base sub-objects are
     * built (before member initializers and the body) and again after the body.
     */
    void emit_constructor_post_block(function& function);
    void emit_constructor_vptr_reinstall(function& function);
    llvm::Value* emit_virtual_base_layout_match(klass& kl, llvm::Value* this_ptr);
    void emit_vptr_store_to_matching_virtual_bases(klass& kl, llvm::Value* this_ptr);
    static const statement* last_base_initializer(const block& blk);

    /**
     * Emit destructor IR: member struct destructor calls (reverse declaration order),
     * base destructors (reverse base-declaration order), and virtual base sub-object
     * destructor calls (most-derived class only).
     */
    void emit_destructor_cleanup(function& function);
    void emit_constructor_unwind_cleanup(function& function);

    /**
     * Store the address of every live virtual base of @p st into each virtual-base link of
     * the object, the embedded subobjects and the live virtual bases themselves.
     */
    void emit_live_vbptr_wiring(aggregate& st, llvm::Value* this_ptr);

    /** Collect the address of every virtual-base link of the object and of its embedded bases. */
    void collect_live_vbptr_slots(aggregate& st, llvm::Value* ptr, std::vector<llvm::Value*>& slots);

    /** Body of a complete-object constructor: build the virtual bases, then run the base-object one. */
    void emit_complete_object_constructor_body(function& function, llvm::Function* func);

    /** Forget the entry-block bindings of @p function so that it can be emitted again. */
    void forget_function_bindings(function& function);

    /**
     * Emit intrinsic body for UniSlot::construct — placement constructor call on _slot.
     */
    void emit_intrinsic_unislot_construct(function& function, llvm::Function* func);

    /**
     * Emit intrinsic body for UniSlot::destruct — destructor call on _slot without free.
     */
    void emit_intrinsic_unislot_destruct(function& function, llvm::Function* func);

    // ── MultiSlot<T> intrinsic emitters ──────────────────────────────────────
    void emit_intrinsic_multislot_constructor(function& function, llvm::Function* func);
    void emit_intrinsic_multislot_destructor(function& function, llvm::Function* func);
    void emit_intrinsic_multislot_allocate(function& function, llvm::Function* func);
    void emit_intrinsic_multislot_reallocate(function& function, llvm::Function* func);
    void emit_intrinsic_multislot_deallocate(function& function, llvm::Function* func);
    void emit_intrinsic_multislot_construct(function& function, llvm::Function* func);
    void emit_intrinsic_multislot_destruct(function& function, llvm::Function* func);

    /**
     * Emit an invoke of a constructor that wraps checked exceptions as ConstructionException.
     * If the constructor throws a FatalError-derived exception, it propagates unchanged.
     * Otherwise, the caught exception is replaced by a ConstructionException throw.
     */
    void emit_ctor_invoke_with_construction_exception_wrap(
        llvm::Function* ctor_func, llvm::ArrayRef<llvm::Value*> ctor_args,
        llvm::Function* current_func);
    void emit_intrinsic_multislot_get(function& function, llvm::Function* func);

    /**
     * Emit function return epilogue: owner/struct parameter cleanup, return instruction,
     * NRVO alloca→sret replacement, dead instruction elimination, and verification.
     */
    void emit_function_return_epilogue(function& function, llvm::Function* func, bool use_sret);

    void visit_block(block&) override;
    void visit_return_statement(return_statement&) override;
    void visit_break_statement(break_statement&) override;
    void visit_continue_statement(continue_statement&) override;
    void visit_throw_statement(throw_statement&) override;
    void visit_try_catch_statement(try_catch_statement&) override;
    void visit_catch_clause(catch_clause&) override;
    void visit_if_else_statement(if_else_statement&) override;
    void visit_while_statement(while_statement&) override;
    void visit_switch_statement(switch_statement&) override;
    void visit_case_statement(case_statement&) override;
    void visit_default_statement(default_statement&) override;
    void visit_for_statement(for_statement&) override;
    void visit_foreach_statement(foreach_statement&) override;
    void visit_expression_statement(expression_statement&) override;
    void visit_variable_statement(variable_statement&) override;

    llvm::Constant* get_llvm_constant_from_value_expr(const value_expression&) const;
    void visit_value_expression(value_expression&) override;
    void visit_symbol_expression(symbol_expression&) override;

    llvm::Value* process_unary_expression(unary_expression&);
    std::pair<llvm::Value*,llvm::Value*> process_binary_expression(binary_expression&);
    place_result evaluate_assignment_place(expression&);
    std::pair<place_result, llvm::Value*> process_assignment_operands(assignation_expression&);

    /**
     * Generate a function call for a binary operator overload.
     * Returns true if the overload was handled (and _value is set), false if not an overload.
     */
    bool generate_binary_operator_overload(binary_expression& expr,
        llvm::Value* evaluated_left = nullptr, llvm::Value* evaluated_right = nullptr);

    /**
     * Generate code for a comparison expression (==, !=, <, >, <=, >=) whose result is
     * produced via an aggregate operator overload, handling both the exact ("DIRECT")
     * operator case and all comparison-fallback synthesis kinds (NEGATE, SWAP,
     * SWAP_NEGATE, COMPOSITE_AND, COMPOSITE_OR) recorded on the expression by
     * type_reference_resolver::resolve_comparison_with_fallback().
     * Returns true if handled (and _value is set to the i1 boolean result), false if
     * expr has no operator overload at all (caller should fall back to primitive compare).
     */
    bool generate_comparison_operator(comparison_expression& expr);

    /**
     * Evaluate a single call to a resolved comparison "source" operator function, given
     * already-evaluated LLVM values for its receiver ('this', or first non-member arg)
     * and argument (or second non-member arg). Comparison source operators always return
     * bool, so this helper never needs sret handling (unlike generate_binary_operator_overload).
     * Handles direct calls and virtual (vtable) dispatch per dispatch_info.
     * @return The i1 LLVM value produced by the call.
     */
    llvm::Value* call_comparison_source_operator(
        const std::shared_ptr<function>& op_func,
        const virtual_dispatch_info& dispatch_info,
        llvm::Value* receiver_or_first_val,
        llvm::Value* arg_or_second_val);

    /**
     * Compare a spaceship ("<=>") source operator's signed-integer or floating-point
     * result against the integer literal `0`, using the semantics of the wanted
     * comparison operator (canonical name, e.g. k::op::OP_LT). Used by
     * generate_comparison_operator() for the SPACESHIP/SPACESHIP_SWAP synthesis kinds.
     * @param spaceship_result The i32/float LLVM value produced by the spaceship call.
     * @param wanted_op_name    Canonical name of the comparison operator to test for
     *                          (k::op::OP_EQ, OP_NE, OP_LT, OP_GT, OP_LE, OP_GE).
     * @return The i1 LLVM value produced by the zero-test.
     */
    llvm::Value* compare_spaceship_result_to_zero(llvm::Value* spaceship_result, const std::string& wanted_op_name);

    /**
     * Phase 2 (aggregate `operator <=>` return type): compare an aggregate spaceship
     * result against the integer literal `0` using the resolved bool-returning comparison
     * operator stored on `expr` (comparison_expression::get_spaceship_zero_func()), instead
     * of the primitive ICmp/FCmp path used by compare_spaceship_result_to_zero(). Builds a
     * plain LLVM integer/float zero constant of comparison_expression::get_spaceship_zero_arg_type()
     * and calls the resolved operator via call_comparison_source_operator().
     * @param expr      The comparison expression node (must have has_spaceship_zero_func()).
     * @param ss_result The (aggregate, sret-allocated) LLVM value produced by the spaceship call.
     * @return The i1 LLVM value produced by the resolved comparison operator.
     */
    llvm::Value* generate_spaceship_zero_comparison(comparison_expression& expr, llvm::Value* ss_result);

    /**
     * Generate a function call for a unary operator overload.
     * Returns true if the overload was handled (and _value is set), false if not an overload.
     */
    bool generate_unary_operator_overload(unary_expression& expr);

    /**
     * Generate a function call for a casting operator overload.
     * Returns true if the overload was handled (and _value is set), false if not an overload.
     */
    bool generate_cast_operator_overload(cast_expression& expr);

    void visit_addition_expression(addition_expression&) override;
    void visit_substraction_expression(substraction_expression&) override;
    void visit_multiplication_expression(multiplication_expression&) override;
    void visit_division_expression(division_expression&) override;
    void visit_modulo_expression(modulo_expression&) override;
    void visit_bitwise_and_expression(bitwise_and_expression&) override;
    void visit_bitwise_or_expression(bitwise_or_expression&) override;
    void visit_bitwise_xor_expression(bitwise_xor_expression&) override;
    void visit_left_shift_expression(left_shift_expression&) override;
    void visit_right_shift_expression(right_shift_expression&) override;

    void visit_simple_assignation_expression(simple_assignation_expression&) override;
    void visit_addition_assignation_expression(additition_assignation_expression&) override;
    void visit_substraction_assignation_expression(substraction_assignation_expression&) override;
    void visit_multiplication_assignation_expression(multiplication_assignation_expression&) override;
    void visit_division_assignation_expression(division_assignation_expression&) override;
    void visit_modulo_assignation_expression(modulo_assignation_expression&) override;
    void visit_bitwise_and_assignation_expression(bitwise_and_assignation_expression&) override;
    void visit_bitwise_or_assignation_expression(bitwise_or_assignation_expression&) override;
    void visit_bitwise_xor_assignation_expression(bitwise_xor_assignation_expression&) override;
    void visit_left_shift_assignation_expression(left_shift_assignation_expression&) override;
    void visit_right_shift_assignation_expression(right_shift_assignation_expression&) override;

    void visit_unary_plus_expression(unary_plus_expression&) override;
    void visit_unary_minus_expression(unary_minus_expression&) override;
    void visit_bitwise_not_expression(bitwise_not_expression&) override;

    void visit_prefix_increment_expression(prefix_increment_expression&) override;
    void visit_prefix_decrement_expression(prefix_decrement_expression&) override;
    void visit_postfix_increment_expression(postfix_increment_expression&) override;
    void visit_postfix_decrement_expression(postfix_decrement_expression&) override;

    void visit_logical_and_expression(logical_and_expression&) override;
    void visit_logical_or_expression(logical_or_expression&) override;
    void visit_logical_not_expression(logical_not_expression&) override;

    void visit_load_value_expression(load_value_expression&) override;
    void visit_address_of_expression(address_of_expression&) override;
    void visit_drain_expression(drain_expression&) override;
    void visit_dereference_expression(dereference_expression&) override;
    void visit_member_of_object_expression(member_of_object_expression&) override;
    void visit_member_of_pointer_expression(member_of_pointer_expression&) override;
    void visit_pm_expression(pm_expression&) override;
    void visit_conditional_expression(conditional_expression&) override;

    void visit_equal_expression(equal_expression&) override;
    void visit_different_expression(different_expression&) override;
    void visit_lesser_expression(lesser_expression&) override;
    void visit_greater_expression(greater_expression&) override;
    void visit_lesser_equal_expression(lesser_equal_expression&) override;
    void visit_greater_equal_expression(greater_equal_expression&) override;

    void visit_spaceship_expression(spaceship_expression&) override;

    void visit_subscript_expression(subscript_expression&) override;
    void visit_function_invocation_expression(function_invocation_expression&) override;
    void visit_constructor_invocation_expression(constructor_invocation_expression&) override;
    void visit_temporary_construction_expression(temporary_construction_expression&) override;
    void visit_new_expression(new_expression&) override;
    void visit_delete_expression(delete_expression&) override;
    void visit_callable_bind_expression(callable_bind_expression&) override;
    void visit_callable_invocation_expression(callable_invocation_expression&) override;
    void visit_lambda_expression(lambda_expression&) override;

    /**
     * Build a `%__k.callable` value `{ @fn, ctx }` for the given target function.
     * A null @p ctx_ptr yields a context-free callable (free function or static method).
     */
    llvm::Value* build_callable_from_function(const std::shared_ptr<function>& func,
                                              llvm::Value* ctx_ptr,
                                              const std::optional<k::lex::any_lexeme>& where);

    /**
     * Load the function address stored in the vtable slot @p slot_index of the
     * vtable reachable from @p obj_ptr, which must be the *unadjusted* subobject
     * pointer of @p dispatch_base (the same pointer stored as the callable context).
     */
    llvm::Value* load_vtable_slot(const std::shared_ptr<aggregate>& dispatch_base,
                                  llvm::Value* obj_ptr,
                                  int slot_index,
                                  const std::optional<k::lex::any_lexeme>& where);

    /**
     * Build the `%__k.callable` value of a receiver-bound binding (direct or through
     * a vtable slot), including the null-propagating branch when requested.
     */
    llvm::Value* build_bound_callable(callable_bind_expression& expr, llvm::Value* ctx_ptr);

    /**
     * Lower an indirect call through a callable value: branch on the context field,
     * call `fn([sret], args…)` when it is null and `fn([sret], ctx, args…)` otherwise,
     * then join. Stores the result (or the sret slot address) into `_value`.
     */
    void emit_callable_invocation(const std::shared_ptr<callable_type>& ct,
                                  llvm::Value* callable_val,
                                  const std::vector<llvm::Value*>& args,
                                  const std::shared_ptr<type>& result_type,
                                  const std::optional<k::lex::any_lexeme>& where,
                                  call_argument_cleanup_scope* argument_cleanup = nullptr);

    /**
     * Emit the runtime null-check required when a *nullable* callable (`*` / `?`)
     * value is bound to a *non-null* one (`+` / `&`).
     *
     * A `+` / `&` callable is non-null by construction, and the call-site lowering
     * relies on that: it skips the null check before dispatching. Without this guard
     * a null slipped in at initialisation/assignment time would be jumped to.
     * A no-op when @p target_type is nullable or @p source_type is already non-null.
     */
    void emit_callable_nonnull_check(const std::shared_ptr<type>& target_type,
                                     const std::shared_ptr<type>& source_type,
                                     llvm::Value* callable_val,
                                     const std::optional<k::lex::any_lexeme>& where);
    void visit_owner_move_expression(owner_move_expression&) override;
    void visit_array_init_expression(array_init_expression&) override;
    void visit_designated_struct_init_expression(designated_struct_init_expression&) override;

    void visit_cast_expression(cast_expression&) override;

    void emit_expression_temporary_cleanup(const expression_temporary_cleanup& temporary,
                                           bool direct_call = false);

    /**
     * Emit destructor calls for all tracked expression temporaries, in reverse
     * creation order, then clear the list.  Must be called at full-expression
     * boundaries (end of expression_statement, variable_statement init, etc.).
     */
    void emit_expression_temporaries_cleanup(const lex::opt_any_lexeme& anchor_lexeme = std::nullopt);

    /**
     * Value-semantics classification (see IN-PROGRESS.md, phase F1).
     * Returns true when a value of type `t` can be safely duplicated with a
     * bytewise memcpy — i.e. it owns no resources: recursively over members and
     * bases it has no destructor, no copy constructor and no owner-typed member.
     * Owning aggregates such as `Vector<T>` / `MultiSlot<T>` are NOT trivially
     * copyable and require move or copy-constructor semantics.
     */
    bool is_trivially_copyable(const std::shared_ptr<type>& t);

    /**
     * Cancel the scheduled destruction of a tracked expression temporary whose
     * alloca == `ptr` (phase F4).  Used when a prvalue struct temporary is
     * *moved* into a destination that becomes the sole owner, so the temporary's
     * destructor must not run.  Returns true if an entry was removed.
     */
    bool cancel_temporary_cleanup(llvm::Value* ptr);

    /**
     * An owner rvalue (call result, `new`, moved owner) that is only borrowed as a
     * reference argument has no other owner: keep its pointer in a null-initialised
     * slot and destroy it at the end of the full expression.
     * @return true when the value was registered.
     */
    bool track_borrowed_owner_rvalue(cast_expression& expr,
                                     const std::shared_ptr<type>& source_type,
                                     llvm::Value* owner_ptr, bool borrowing_upcast = false);

    /**
     * Register a fresh owner temporary (a call argument or a method receiver) so it is
     * destroyed at the end of the full expression and on unwind.
     */
    void track_owner_temporary(llvm::Value* owner_ptr, const std::shared_ptr<type>& owner_type);

    /**
     * Return true when `ptr` is currently registered as a tracked expression
     * temporary (i.e. an entry of `_expression_temporaries` whose alloca == ptr).
     * A tracked temporary is a materialised prvalue scheduled for destruction at
     * the full-expression boundary; when such a prvalue is consumed by a value
     * copy/move site (by-value argument, return by value, initialisation) it must
     * be MOVED — its cleanup cancelled — rather than shallow-copied and destroyed
     * twice. This is the reliable move signal (independent of `is_trivially_copyable`,
     * which can misjudge a struct_type whose weak aggregate link is not populated).
     */
    bool is_expression_temporary(llvm::Value* ptr) const;

    /**
     * Emit a value copy or move of a struct from `src` (pointer) into `dest`
     * (pointer), honouring the type's value semantics (phase F3):
     *   - trivially copyable            -> bytewise memcpy;
     *   - non-trivial, src is a tracked
     *     prvalue temporary             -> MOVE: memcpy + cancel the source's
     *                                      scheduled destruction (F4);
     *   - non-trivial, src is an lvalue  -> COPY via the copy constructor when
     *                                      available, else raise a diagnostic.
     * When `destroy_dest_first` is true (assignment onto an existing object with
     * a destructor), the old contents of `dest` are destroyed before the copy.
     * Named-result replacement guards self-aliasing and updates its construction flag
     * around unwind-aware copy construction. Conditional union activation disables
     * moves so one emitted branch cannot cancel cleanup on another runtime branch.
     */
    void emit_value_copy_or_move(llvm::Value* dest, llvm::Value* src,
                                 const std::shared_ptr<type>& t,
                                 bool destroy_dest_first,
                                 const lex::opt_any_lexeme& lexeme,
                                 const char* copy_context,
                                 bool named_result_assignment = false,
                                 bool allow_move = true,
                                 const std::shared_ptr<constructor>& selected_copy = nullptr,
                                 bool source_const = false,
                                 bool source_prvalue = false,
                                 bool base_object_role = false,
                                 const std::string& base_field_name = {});

    /**
     * Emit union scope-exit cleanup: switch on the discriminant and call the
     * destructor of the active alternative if it has one.
     * @param alloca  The alloca for the union variable (points to { i32, [N x i8] }).
     * @param udef    The union type definition.
     */
    void emit_union_cleanup(llvm::Value* storage, union_type_def& udef);
    void emit_union_cleanup_on_reassign(llvm::Value* union_base, union_type_def& udef, size_t new_alt_idx);
    void emit_union_payload_cleanup(llvm::Value* storage, const std::shared_ptr<type>& payload_type,
                                    bool protect_remaining = true, bool default_state = false);
    /** Release the resource slots of a never-constructed aggregate field by field. */
    void emit_default_aggregate_cleanup(llvm::Value* storage, const std::shared_ptr<struct_type>& agg_type,
                                        bool protect_remaining);
    /** i1: every resource slot of an unconstructed aggregate is empty. */
    llvm::Value* emit_default_aggregate_empty(llvm::Value* storage, const std::shared_ptr<struct_type>& agg_type);
    /** i1: one resource slot (possibly a nested array) of an unconstructed aggregate is empty. */
    llvm::Value* emit_default_slot_empty(llvm::Value* slot, const std::shared_ptr<type>& slot_type);
    /** Mark a default-state first alternative "default, escaped" (live state 2). */
    void activate_default_union_alternative(llvm::Value* storage, union_type_def& udef);
    void emit_union_copy(llvm::Value* dest, llvm::Value* source, union_type_def& dest_def,
                         union_type_def& source_def,
                         bool destroy_dest_first, bool source_const,
                         llvm::Value* allow_empty_default_owner = nullptr);
    bool emit_union_payload_copy(llvm::Value* dest, llvm::Value* source,
                                 const std::shared_ptr<type>& payload_type, bool source_const,
                                 llvm::Value* allow_empty_default_owner = nullptr);
    bool emit_scalar_union_wrapper_copy(llvm::Value* dest, llvm::Value* source,
                                        const std::shared_ptr<aggregate>& wrapper,
                                        bool destroy_dest_first, bool source_const,
                                        bool move = false);
    /** Complete a synthesized memberwise copy, unwinding only completed subobjects on failure. */
    void emit_memberwise_copy_fields(const std::shared_ptr<aggregate>& st, const constructor& copy,
                                    llvm::Value* dest, llvm::Value* source, bool source_const);
    void emit_union_copy_failure();
    llvm::Value* union_live_state_ptr(llvm::Value* storage, union_type_def& udef);
    void set_union_live_state(llvm::Value* storage, union_type_def& udef, bool live);

    void generate();

    /** Finalize DWARF metadata emission if debug mode is enabled. */
    void finalize_debug_info();

    /** Set current IRBuilder debug location from an optional lexical token. */
    void set_debug_location(const lex::opt_any_lexeme& lexeme);

    /** Attach function-level debug metadata and set the current lexical scope. */
    void begin_function_debug_scope(function& function, llvm::Function* llvm_func);

    /** Clear current function-level debug scope and current location. */
    void end_function_debug_scope();

protected:
    void optimize_function_dead_inst_elimination(llvm::Function& func);

    /**
     * Emit or retrieve the declaration of @__k_fatal_null_assignation or @__k_fatal_null_dereference.
     * The function is declared as: void() noreturn nounwind cold, calling llvm.trap or llvm.debugtrap.
     */
    llvm::Function* get_or_declare_fatal_null_function(const std::string& name);

    /**
     * Emit or retrieve the declaration of @__k_fatal_memory_allocation.
     * Unlike the null-fatal functions, this one is NOT nounwind — it throws
     * a K MemoryException via __cxa_throw, which unwinds the stack.
     * Declared as: void() noreturn cold.
     */
    llvm::Function* get_or_declare_fatal_memory_function();

    /**
     * Return the LLVM Function for @p function, materialising its declaration
     * on-demand if the main declaration walk did not create one. This covers
     * template instantiations (and their transitively-instantiated bases) that
     * become reachable only during the implementation pass — e.g. a late
     * Iterator<int> whose implicit constructor calls its base ConstIterator<int>
     * constructor. Returns nullptr only if the signature cannot be built.
     */
    llvm::Function* ensure_function_declared(k::model::function& function);

    /**
     * Emit a null-check on an allocation result (malloc/realloc).
     * If the pointer is null, calls __k_fatal_memory_allocation which throws MemoryException.
     * Uses invoke (not call) if inside a try-catch scope, so the exception can be caught.
     * After this call, the builder's insert point is in the "allocation succeeded" block.
     */
    void emit_alloc_null_check(llvm::Value* alloc_result, const std::string& label);

    /** Call the runtime RTTI cast helper; the result is null when the dynamic type does not match. */
    llvm::Value* emit_rtti_adjust_call(std::shared_ptr<struct_type> src_st_type,
                                       std::shared_ptr<struct_type> tgt_st_type,
                                       llvm::Value* base_raw,
                                       const lex::opt_any_lexeme& lexeme);

    /** Emit the run-time test of a switch type label (i1: the selector matches the label type). */
    llvm::Value* emit_case_type_test(const case_statement::type_match& match,
                                     llvm::Value* selector_value,
                                     const lex::opt_any_lexeme& lexeme,
                                     llvm::Value** adjusted = nullptr,
                                     llvm::Value* object = nullptr);

    /** Upcast a class pointer to a base subobject pointer, a null pointer staying null when it may be null. */
    llvm::Value* emit_binding_upcast(llvm::Value* ptr, const std::shared_ptr<struct_type>& src,
                                     const std::shared_ptr<struct_type>& tgt, bool nullable);

    /** Copy the pointer of the preceding binding label into the hidden slot of a label entered by fallthrough. */
    void emit_case_binding_fallthrough(case_statement& label);

    /** Create the visible binding variable of a label from its hidden slot, at the label entry. */
    void emit_case_static_slot(case_statement& label);
    void emit_case_binding_refresh(case_statement& label);
    void emit_case_dispatch_refresh(const statement& label);
    void emit_case_binding_variable(case_statement& label);

    /** Emit RTTI-based dynamic cast IR for a cast_expression whose types require it. */
    void emit_dynamic_cast(cast_expression& expr,
                           std::shared_ptr<struct_type> src_st_type,
                           std::shared_ptr<struct_type> tgt_st_type);

    /**
     * Emit a runtime null-check for `ptr_value`. If null, calls fatal_fn and then unreachable.
     * `ok_bb` is the block to continue in if not null. The function creates the check+branch.
     * If `soft_fail_bb` is non-null, branch there on null instead of calling the fatal function.
     */
    void emit_null_check(llvm::Value* ptr_value, llvm::Function* fatal_fn, const std::string& label = "",
                         llvm::BasicBlock* soft_fail_bb = nullptr);
};



class jit {
protected:
    std::shared_ptr<compiler> _compiler;
    std::unique_ptr<llvm::orc::LLJIT> _lljit;
    llvm::orc::JITDylib &_main_dynlib;

    enum {
        DEFAULT,
        INITIALIZED,
        FINALIZED
    } _state = DEFAULT;
    void (*_application_jit_host_leave)() = nullptr;

    jit(std::shared_ptr<compiler> compiler);

    friend class k::compiler;
    static std::unique_ptr<jit> create(std::shared_ptr<compiler> compiler);

    llvm::Expected<llvm::orc::ExecutorAddr> lookup_symbol_address(const std::string& name);
    llvm::Expected<llvm::orc::ExecutorAddr> lookup_main_entry_symbol_address();

    void add_module(llvm::orc::ThreadSafeModule module);

public:
    ~jit();

    /// Initializes the JIT runtime. On failure the error describes the problem; if module
    /// initializers may have partially run, the jit still deinitializes on destruction.
    [[nodiscard]] llvm::Error initialize_runtime();
    void finalize_runtime();

    template<typename T>
    T lookup_symbol(const std::string& name) {
        auto symb = lookup_symbol_address(name);
        if (symb) {
            return lookup_symbol_address(name)->toPtr<T>();
        } else {
            return nullptr;
        }
    }

    /**
     * Resolve the C `main` entry point.
     * @returns The entry point, or nullptr if it cannot be resolved.
     */
    template<typename T>
    T lookup_main_entry_symbol() {
        auto symb = lookup_main_entry_symbol_address();
        if (!symb) {
            llvm::consumeError(symb.takeError());
            return nullptr;
        }
        return symb->toPtr<T>();
    }

    /** Outcome of a run_main() call. */
    struct run_result {
        /** Value returned by the entry point (k_main_uncaught_status when an exception was uncaught). */
        int status = 0;
        /** True if an exception reached the entry point instead of main() returning normally. */
        bool uncaught_exception = false;
    };

    /**
     * Run the C `main` entry point of the JIT-compiled program.
     *
     * Unlike a native executable, an exception reaching the entry point does not
     * abort the host process: the stack has been unwound up to the entry point
     * and run_main() returns with run_result::uncaught_exception set.
     *
     * @returns The outcome, or std::nullopt if the entry point cannot be resolved.
     */
    std::optional<run_result> run_main(int argc = 0, char** argv = nullptr);

    /**
     * Host callback installed in the generated entry point guard in place of abort().
     * Marks the current run_main() invocation (if any) as ended by an uncaught exception.
     */
    static void uncaught_exception_handler(void* exception);

private:
    // Run currently executing on this thread (the host callback has no other context).
    static thread_local run_result* _current_run;
};

} // k::model::gen

#endif //KLANG_GENERATORS_HPP
