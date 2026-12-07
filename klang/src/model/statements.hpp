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


#ifndef KLANG_MODEL_STATEMENTS_HPP
#define KLANG_MODEL_STATEMENTS_HPP

#include <optional>
#include <llvm/ADT/APInt.h>
#include "model.hpp"
#include "../parse/ast.hpp"

namespace k::model {

class template_instantiator;
class case_binding_scope;


/**
 * Base statement class
 */
class statement : public element
{
protected:
    statement() = delete;
    statement(const std::shared_ptr<statement>& parent_stmt) :
        element(parent_stmt) {}
    statement(const std::shared_ptr<element>& parent) :
        element(parent) {}
    virtual ~statement() = default;

    void set_this_as_parent_to(std::shared_ptr<expression> expr);
    void set_this_as_parent_to(std::shared_ptr<statement> stmt);

public:
    void accept(model_visitor& visitor) override;

    std::shared_ptr<statement> get_parent_stmt() { return parent<statement>(); };
    std::shared_ptr<const statement> get_parent_stmt() const { return parent<statement>(); };

    virtual std::shared_ptr<variable_holder> get_variable_holder();
    virtual std::shared_ptr<const variable_holder> get_variable_holder() const;

    std::shared_ptr<block> get_block();
    std::shared_ptr<const block> get_block() const;

    virtual std::shared_ptr<function> get_function();
    virtual std::shared_ptr<const function> get_function() const;

    lex::opt_any_lexeme get_first_lexeme() const override;
    lex::opt_any_lexeme get_last_lexeme() const override;
    lex::opt_any_lexeme get_interest_lexeme() const override;
};

/**
 * Return expression statement
 */
class return_statement : public statement
{
protected:
    friend class block;

    std::shared_ptr<expression> _expression;
    bool _named_result_assignment = false;

public:
    return_statement() = delete;
    return_statement(const std::shared_ptr<statement>& parent) :
            statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_return_statement(std::shared_ptr<k::parse::ast::return_statement> ast) {
        _ast_node = std::move(ast);
    }

    std::shared_ptr<const k::parse::ast::return_statement> get_ast_return_statement() const {
        return get_ast_node_as<k::parse::ast::return_statement>();
    }

    std::shared_ptr<expression> get_expression() { return _expression; };
    std::shared_ptr<const expression> get_expression() const { return _expression; };

    bool is_named_result_assignment() const { return _named_result_assignment; }
    void set_named_result_assignment(bool value) { _named_result_assignment = value; }

    return_statement& set_expression(std::shared_ptr<expression> expr) {
        _expression = expr;
        set_this_as_parent_to(_expression);
        return *this;
    }

    lex::opt_any_lexeme get_first_lexeme() const override;
    lex::opt_any_lexeme get_last_lexeme() const override;
    lex::opt_any_lexeme get_interest_lexeme() const override;
};

/**
 * Break statement — exits the innermost enclosing loop.
 */
class break_statement : public statement
{
public:
    break_statement() = delete;
    break_statement(const std::shared_ptr<statement>& parent) :
            statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_break_statement(std::shared_ptr<k::parse::ast::break_statement> ast) {
        _ast_node = std::move(ast);
    }

    std::shared_ptr<const k::parse::ast::break_statement> get_ast_break_statement() const {
        return get_ast_node_as<k::parse::ast::break_statement>();
    }
};

/**
 * Continue statement — jumps to the next iteration of the innermost enclosing loop.
 */
class continue_statement : public statement
{
public:
    continue_statement() = delete;
    continue_statement(const std::shared_ptr<statement>& parent) :
            statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_continue_statement(std::shared_ptr<k::parse::ast::continue_statement> ast) {
        _ast_node = std::move(ast);
    }

    std::shared_ptr<const k::parse::ast::continue_statement> get_ast_continue_statement() const {
        return get_ast_node_as<k::parse::ast::continue_statement>();
    }
};

/**
 * If then else statement
 */
class if_else_statement : public statement, public variable_holder
{
protected:
    std::shared_ptr<expression> _test_expr;
    std::shared_ptr<statement> _then_stmt;
    std::shared_ptr<statement> _else_stmt;

    /** Condition variables (if-let / if(vars; test) forms). */
    std::vector<std::shared_ptr<variable_statement>> _cond_vars;

    std::shared_ptr<variable_definition> do_create_variable(const std::string &name, bool is_static, bool is_thread_local = false) override;
    void on_variable_defined(std::shared_ptr<variable_definition>) override;

public:
    if_else_statement() = delete;
    if_else_statement(const std::shared_ptr<statement>& parent) : statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_if_else_stmt(const std::shared_ptr<k::parse::ast::if_else_statement> &ast) {
        _ast_node = ast;
    }

    std::shared_ptr<k::parse::ast::if_else_statement> get_ast_if_else_stmt() const {
        return get_ast_node_as<k::parse::ast::if_else_statement>();
    }

    void set_test_expr(const std::shared_ptr<expression> &test_expr) {
        _test_expr = test_expr;
        set_this_as_parent_to(_test_expr);
    }

    const std::shared_ptr<expression> &get_test_expr() const {
        return _test_expr;
    }

    void set_then_stmt(const std::shared_ptr<statement> &then_stmt) {
        _then_stmt = then_stmt;
        set_this_as_parent_to(_then_stmt);
    }

    const std::shared_ptr<statement> &get_then_stmt() const {
        return _then_stmt;
    }

    void set_else_stmt(const std::shared_ptr<statement> &else_stmt) {
        _else_stmt = else_stmt;
        if(_else_stmt) {
            set_this_as_parent_to(_else_stmt);
        }
    }

    const std::shared_ptr<statement> &get_else_stmt() const {
        return _else_stmt;
    }

    /** Get all condition variable statements, or empty vector. */
    const std::vector<std::shared_ptr<variable_statement>> &get_cond_vars() const {
        return _cond_vars;
    }

    /** Add a condition variable statement. */
    void add_cond_var(const std::shared_ptr<variable_statement>& var);

    /** Get the single condition variable statement (for backward compat), or nullptr. */
    std::shared_ptr<variable_statement> get_cond_var() const {
        return _cond_vars.empty() ? nullptr : _cond_vars[0];
    }

    /** True when this if uses condition variable declaration(s). */
    bool has_cond_var() const { return !_cond_vars.empty(); }

    /** True when this if uses condition variable(s) and a separate test expression. */
    bool has_cond_var_with_test() const { return !_cond_vars.empty() && _test_expr != nullptr; }

    /** True when this if uses multiple condition variables without a test expression (soft-fail mode). */
    bool is_multi_var_softfail() const { return _cond_vars.size() > 1 && _test_expr == nullptr; }

    std::shared_ptr<variable_holder> get_variable_holder() override;
    std::shared_ptr<const variable_holder> get_variable_holder() const override;

    lex::opt_any_lexeme get_first_lexeme() const override;
    lex::opt_any_lexeme get_last_lexeme() const override;
    lex::opt_any_lexeme get_interest_lexeme() const override;
};


/**
 * While statement
 */
class while_statement : public statement
{
protected:
    std::shared_ptr<expression> _test_expr;
    std::shared_ptr<statement> _nested_stmt;

public:
    while_statement() = delete;
    while_statement(const std::shared_ptr<statement>& parent) : statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_while_stmt(const std::shared_ptr<k::parse::ast::while_statement> &ast) {
        _ast_node = ast;
    }

    std::shared_ptr<k::parse::ast::while_statement> get_ast_while_stmt() const {
        return get_ast_node_as<k::parse::ast::while_statement>();
    }

    void set_test_expr(const std::shared_ptr<expression> &test_expr) {
        _test_expr = test_expr;
        set_this_as_parent_to(_test_expr);
    }

    const std::shared_ptr<expression> &get_test_expr() const {
        return _test_expr;
    }

    void set_nested_stmt(const std::shared_ptr<statement> &nested_stmt) {
        _nested_stmt = nested_stmt;
        set_this_as_parent_to(_nested_stmt);
    }

    const std::shared_ptr<statement> &get_nested_stmt() const {
        return _nested_stmt;
    }

    lex::opt_any_lexeme get_first_lexeme() const override;
    lex::opt_any_lexeme get_last_lexeme() const override;
    lex::opt_any_lexeme get_interest_lexeme() const override;
};


class case_statement;
class default_statement;

/**
 * Switch statement.
 *
 * The labels (case/default) belong to the nearest enclosing switch, at any depth of the
 * body statement. They are registered by the type-reference resolver, which owns the
 * validation of the label set.
 */
class switch_statement : public statement, public variable_holder
{
protected:
    std::shared_ptr<expression> _selector_expr;
    /**
     * Hidden owner variable holding a temporary owner selector, synthesized by the type-reference
     * resolver: it keeps the owned object alive during the label tests and the body, and is destroyed
     * once when the switch ends (normally, by break, return, continue or exception).
     */
    std::shared_ptr<variable_statement> _owner_var;
    std::shared_ptr<expression> _selector_object_expr;
    /** User header variables, in declaration order (initialized before the selector). */
    std::vector<std::shared_ptr<variable_statement>> _cond_vars;
    /** True when the header has no selector expression: the final header variable is the selector. */
    bool _selector_omitted = false;
    /** Set while the hidden owner variable is being appended, to tell it from user header variables. */
    bool _defining_owner_var = false;
    /** Set while the header declarations are built: only then an appended variable is a header variable. */
    bool _defining_header = false;

    std::shared_ptr<variable_definition> do_create_variable(const std::string &name, bool is_static, bool is_thread_local = false) override;
    void on_variable_defined(std::shared_ptr<variable_definition>) override;
    std::shared_ptr<statement> _body_stmt;
    std::vector<std::weak_ptr<case_statement>> _case_labels;
    std::weak_ptr<default_statement> _default_label;

public:
    switch_statement() = delete;
    switch_statement(const std::shared_ptr<statement>& parent) : statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_switch_stmt(const std::shared_ptr<k::parse::ast::switch_statement> &ast) {
        _ast_node = ast;
    }

    std::shared_ptr<k::parse::ast::switch_statement> get_ast_switch_stmt() const {
        return get_ast_node_as<k::parse::ast::switch_statement>();
    }

    void set_selector_expr(const std::shared_ptr<expression> &selector_expr) {
        _selector_expr = selector_expr;
        set_this_as_parent_to(_selector_expr);
    }

    const std::shared_ptr<expression> &get_selector_expr() const {
        return _selector_expr;
    }

    void set_body_stmt(const std::shared_ptr<statement> &body_stmt) {
        _body_stmt = body_stmt;
        set_this_as_parent_to(_body_stmt);
    }

    const std::shared_ptr<statement> &get_body_stmt() const {
        return _body_stmt;
    }

    const std::shared_ptr<variable_statement> &get_owner_var() const { return _owner_var; }

    /**
     * Expression designating the selected object itself (not a loaded copy), for the bindings of a switch
     * whose selector is a value. Synthesized by the type-reference resolver beside the hidden selector variable.
     */
    const std::shared_ptr<expression> &get_selector_object_expr() const { return _selector_object_expr; }
    void set_selector_object_expr(const std::shared_ptr<expression>& expr) {
        _selector_object_expr = expr;
        set_this_as_parent_to(_selector_object_expr);
    }

    /** True when a label of the body (directly or in a label chain) declares a type-case binding. */
    bool has_binding_labels() const;

    /** Create the hidden owner variable holding a temporary owner selector. */
    std::shared_ptr<variable_statement> append_owner_var(const std::string& name);

    /** User header variables in declaration order, without the hidden owner variable. */
    const std::vector<std::shared_ptr<variable_statement>> &get_cond_vars() const { return _cond_vars; }
    bool has_cond_var() const { return !_cond_vars.empty(); }

    /** Register an already built (cloned) header variable. */
    void add_cond_var(const std::shared_ptr<variable_statement>& var);

    /** Bracket the construction of the header declarations. */
    void set_defining_header(bool defining) { _defining_header = defining; }

    /** True when the source header has no selector expression. */
    bool is_selector_omitted() const { return _selector_omitted; }
    void set_selector_omitted(bool omitted) { _selector_omitted = omitted; }

    /** The selector as written: the initializer of the hidden owner variable when there is one. */
    std::shared_ptr<expression> get_source_selector_expr() const;

    std::shared_ptr<variable_holder> get_variable_holder() override;
    std::shared_ptr<const variable_holder> get_variable_holder() const override;

    /** Forget the labels registered by a previous resolution pass. */
    void clear_labels() {
        _case_labels.clear();
        _default_label.reset();
    }

    void add_case_label(const std::shared_ptr<case_statement>& label) { _case_labels.push_back(label); }
    void set_default_label(const std::shared_ptr<default_statement>& label) { _default_label = label; }

    /** Registered case labels in source order (expired entries skipped). */
    std::vector<std::shared_ptr<case_statement>> get_case_labels() const;
    std::shared_ptr<default_statement> get_default_label() const { return _default_label.lock(); }

    /**
     * Scan the labels of the switch body and (re)attach the statements covered by each type-case binding
     * to the scope of that binding: the statements of the label, up to the next label.
     * Also computes, for each binding label, how the label can be entered by falling through.
     * Idempotent; to be called once the body is built or cloned and before names are resolved.
     */
    void rebuild_binding_scopes();

    /** True when the body item is, or is a chain of labels ending with, a case whose reading is deferred. */
    static bool starts_deferred_region(const std::shared_ptr<statement>& item);
    /** True when the body item carries a label: it ends the statements owned by the previous label. */
    static bool carries_label(const std::shared_ptr<statement>& item);
    /** Statements of the block holding the case's label chain that follow it, up to the next label. */
    std::vector<std::shared_ptr<statement>> label_region(case_statement& label) const;
};

/**
 * Scope of a type-case binding: `case name : Type : ...`.
 *
 * The binding variable is only visible from the statements attached to this scope (their parent is
 * the scope): the statements covered by the label, up to the next label of the switch.
 */
class case_binding_scope : public statement, public variable_holder
{
protected:
    std::shared_ptr<variable_definition> do_create_variable(const std::string &name, bool is_static, bool is_thread_local = false) override;
    void on_variable_defined(std::shared_ptr<variable_definition>) override {}

public:
    case_binding_scope() = delete;
    case_binding_scope(const std::shared_ptr<element>& parent) : statement(parent) {}

    std::shared_ptr<variable_holder> get_variable_holder() override { return shared_as<variable_holder>(); }
    std::shared_ptr<const variable_holder> get_variable_holder() const override { return shared_as<const variable_holder>(); }

    /** Make a statement of the covered region a child of this scope. */
    void adopt(const std::shared_ptr<statement>& stmt) { if(stmt) set_this_as_parent_to(stmt); }
    void set_scope_parent(const std::shared_ptr<element>& parent) { set_parent(parent); }
};

/**
 * Case label: `case <constant-expression> : <statement>` or `case <type> : <statement>`.
 *
 * A bare name can denote both a constant and a type: the model builder keeps both readings
 * and the type-reference resolver keeps the one the name resolves to.
 */
class case_statement : public statement
{
public:
    /** How a type label is tested against the selector at run time. */
    enum class type_match_kind {
        /** The cast is statically valid: only the selector nullability matters. */
        always,
        /** The cast needs the RTTI of the dynamic object. */
        dynamic,
        /** The label can never match (the cast would drop const, or the selector is a value of a base type). */
        never
    };

    /** Result of the type label resolution. */
    struct type_match {
        type_match_kind kind = type_match_kind::always;
        /** True when a null selector matches (the label type is nullable). */
        bool target_nullable = false;
        /** True when the selector may be null (pointer or view). */
        bool source_nullable = false;
        /** Static class/interface of the selector and of the label, for dynamic tests. */
        std::shared_ptr<struct_type> source_struct;
        std::shared_ptr<struct_type> target_struct;
        /** True when the selector value is the slot of an owner: its pointer is read without moving it. */
        bool load_owner = false;
        /** True when the selector is a nullable callable tested against a non-null callable label. */
        bool callable_null_test = false;
    };

    /** Where a binding label sits in the switch body and how it can be entered by falling through. */
    struct binding_layout_info {
        enum class placement { ok, not_in_body, label_in_body };
        enum class entry { none, from_binding, unprovable };
        placement place = placement::not_in_body;
        entry fall_in = entry::none;
        /** The binding label the control falls from (when fall_in is from_binding). */
        std::weak_ptr<case_statement> source;
    };

protected:
    std::shared_ptr<expression> _value_expr;
    /** Declared type of a type label (unresolved until the type-reference pass). */
    std::shared_ptr<type> _label_type;
    std::optional<type_match> _type_match;
    /** True for the value label 'case null', tested against nullable indirection selectors. */
    bool _null_label = false;
    std::shared_ptr<statement> _nested_stmt;
    /** Case value converted to the selector type, as two's complement bits of the selector width. */
    std::optional<llvm::APInt> _value_bits;
    /** Name of the type-case binding of `case name : Type :` (empty without binding). */
    std::string _binding_name;
    std::shared_ptr<case_binding_scope> _binding_scope;
    std::shared_ptr<variable_statement> _binding_var;
    std::shared_ptr<binding_layout_info> _binding_layout;
    bool _binding_static = false;
    bool _object_slot = false;
    bool _fall_store = false;
    std::shared_ptr<case_statement> _alternative;
    /** True when the label/binding reading is left to the type reference resolver (constant status unknown yet). */
    bool _decision_deferred = false;

public:
    case_statement() = delete;
    case_statement(const std::shared_ptr<statement>& parent) : statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_case_stmt(const std::shared_ptr<k::parse::ast::case_statement> &ast) {
        _ast_node = ast;
    }

    std::shared_ptr<k::parse::ast::case_statement> get_ast_case_stmt() const {
        return get_ast_node_as<k::parse::ast::case_statement>();
    }

    void set_value_expr(const std::shared_ptr<expression> &value_expr) {
        _value_expr = value_expr;
        set_this_as_parent_to(_value_expr);
    }

    const std::shared_ptr<expression> &get_value_expr() const {
        return _value_expr;
    }

    /** Drop the value reading of a label that resolved to a type. */
    void clear_value_expr() { _value_expr.reset(); }

    void set_label_type(const std::shared_ptr<type>& label_type) { _label_type = label_type; }
    const std::shared_ptr<type>& get_label_type() const { return _label_type; }
    /** True when the label denotes a type (once resolved, the value reading has been dropped). */
    bool is_type_label() const { return _label_type && !_value_expr; }

    void set_null_label(bool null_label) { _null_label = null_label; }
    bool is_null_label() const { return _null_label; }

    void set_type_match(std::optional<type_match> match) { _type_match = std::move(match); }
    const std::optional<type_match>& get_type_match() const { return _type_match; }

    void set_nested_stmt(const std::shared_ptr<statement> &nested_stmt) {
        _nested_stmt = nested_stmt;
        set_this_as_parent_to(_nested_stmt);
    }

    const std::shared_ptr<statement> &get_nested_stmt() const {
        return _nested_stmt;
    }

    void set_value_bits(std::optional<llvm::APInt> bits) { _value_bits = bits; }
    const std::optional<llvm::APInt>& get_value_bits() const { return _value_bits; }

    /** Nearest enclosing switch statement, or nullptr when the label is not inside a switch. */
    std::shared_ptr<switch_statement> get_switch();

    bool has_binding() const { return !_binding_name.empty(); }
    const std::string& get_binding_name() const { return _binding_name; }
    /** Declare the binding name; the scope and the variable are created by ensure_binding(). */
    void set_binding_name(const std::string& name) { _binding_name = name; }
    /** Create (once) the binding scope and its variable. */
    void ensure_binding();
    const std::shared_ptr<case_binding_scope>& get_binding_scope() const { return _binding_scope; }
    /** The visible binding variable (null without binding). */
    const std::shared_ptr<variable_statement>& get_binding_var() const { return _binding_var; }

    void set_binding_layout(std::shared_ptr<binding_layout_info> layout) { _binding_layout = std::move(layout); }
    const std::shared_ptr<binding_layout_info>& get_binding_layout() const { return _binding_layout; }

    /**
     * True when the cast of the selector to the label type is statically known to succeed (set by the type
     * resolver): the binding can be rebuilt from the saved selector whatever the path entering the label.
     */
    void set_binding_static(bool value) { _binding_static = value; }
    bool is_binding_static() const { return _binding_static; }

    /** True when the label keeps the pointer to the selected object in a hidden slot (a binding, or a label a binding relies on). */
    void set_object_slot(bool value) { _object_slot = value; }
    bool has_object_slot() const { return _object_slot; }

    /** True when the slot is fed, when the label is entered by falling through, from the proven preceding label. */
    void set_fall_store(bool value) { _fall_store = value; }
    bool has_fall_store() const { return _fall_store; }

    /** The type of the object designated by the label (the binding type, or a bare type read as a reference). */
    std::shared_ptr<type> get_object_type() const;

    /**
     * Binding reading of an ambiguous 'case a : T : stmt' label (this label being the reading 'a' label and
     * the statement 'T : stmt'): the symbol resolution keeps one of the two.
     */
    void set_alternative(const std::shared_ptr<case_statement>& alt) { _alternative = alt; }
    const std::shared_ptr<case_statement>& get_alternative() const { return _alternative; }
    void drop_alternative() { _alternative.reset(); }
    void defer_decision() { _decision_deferred = true; }
    bool is_decision_deferred() const { return _decision_deferred; }
    /** Replace this label by its binding reading, discarding the declaration of the label reading. */
    void adopt_alternative();
};

/**
 * Default label: `default : <statement>`.
 */
class default_statement : public statement
{
protected:
    std::shared_ptr<statement> _nested_stmt;

public:
    default_statement() = delete;
    default_statement(const std::shared_ptr<statement>& parent) : statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_default_stmt(const std::shared_ptr<k::parse::ast::default_statement> &ast) {
        _ast_node = ast;
    }

    std::shared_ptr<k::parse::ast::default_statement> get_ast_default_stmt() const {
        return get_ast_node_as<k::parse::ast::default_statement>();
    }

    void set_nested_stmt(const std::shared_ptr<statement> &nested_stmt) {
        _nested_stmt = nested_stmt;
        set_this_as_parent_to(_nested_stmt);
    }

    const std::shared_ptr<statement> &get_nested_stmt() const {
        return _nested_stmt;
    }

    /** Nearest enclosing switch statement, or nullptr when the label is not inside a switch. */
    std::shared_ptr<switch_statement> get_switch();
};

/**
 * For statement
 */
class for_statement : public statement , public variable_holder, public using_holder, public alias_holder
{
protected:
    std::shared_ptr<variable_statement> _decl_stmt;
    std::shared_ptr<expression> _test_expr;
    std::shared_ptr<expression> _step_expr;
    std::shared_ptr<statement> _nested_stmt;


    std::shared_ptr<variable_definition> do_create_variable(const std::string &name, bool is_static, bool is_thread_local = false) override;
    void on_variable_defined(std::shared_ptr<variable_definition>) override;

public:
    for_statement() = delete;
    for_statement(const std::shared_ptr<statement>& parent) : statement(parent) {}

    void accept(model_visitor& visitor) override;

    std::shared_ptr<k::parse::ast::for_statement> get_ast_for_stmt() const;

    void set_ast_for_stmt(const std::shared_ptr<k::parse::ast::for_statement> &ast_for_stmt);

    const std::shared_ptr<variable_statement> &get_decl_stmt() const;

    void set_decl_stmt(const std::shared_ptr<variable_statement> &decl_stmt);

    const std::shared_ptr<expression> &get_test_expr() const;

    void set_test_expr(const std::shared_ptr<expression> &test_expr);

    const std::shared_ptr<expression> &get_step_expr() const;

    void set_step_expr(const std::shared_ptr<expression> &step_expr);

    const std::shared_ptr<statement> &get_nested_stmt() const;

    void set_nested_stmt(const std::shared_ptr<statement> &nested_stmt);

    std::shared_ptr<variable_holder> get_variable_holder() override;
    std::shared_ptr<const variable_holder> get_variable_holder() const override;

    lex::opt_any_lexeme get_first_lexeme() const override;
    lex::opt_any_lexeme get_last_lexeme() const override;
    lex::opt_any_lexeme get_interest_lexeme() const override;
};


/**
 * The concrete source kind of a foreach statement, determined once the source
 * expression's type is fully resolved (Pass D, type_reference_resolver).
 * Undetermined until then.
 */
enum class foreach_kind {
    UNRESOLVED, ///< Not yet determined (before Pass D).
    ARRAY,      ///< Source is an array (or reference to array); iterates by index.
    ITERATOR,   ///< Source is a ::k::Iterator<T> / ::k::ConstIterator<T>; iterates via next()/hasValue().
    SEQUENCE,   ///< Source is a ::k::Sequence<T> / ::k::MutableSequence<T>; sugar over ITERATOR.
};

/**
 * Foreach statement: 'for ( [specifiers] name : type = source_expr ) nested_stmt'.
 *
 * Unlike the classic 'for' statement, there is a single nested expression (the
 * source expression) rather than test/step expressions separated by ';'. The
 * concrete iteration strategy (ARRAY / ITERATOR / SEQUENCE) is only known once
 * the source expression's type is resolved (see foreach_kind), at which point
 * the type_reference_resolver synthesizes the hidden helper variables/expressions
 * needed by codegen (index counter and test/step expressions for ARRAY; current
 * "optional" holder for ITERATOR; hidden iterator variable for SEQUENCE).
 *
 * The foreach-declared variable (_loop_var) is local to the foreach statement and
 * is constructed then destroyed at every iteration (unlike a classic for-loop's
 * decl_stmt, which lives for the entire loop).
 */
class foreach_statement : public statement, public variable_holder, public using_holder, public alias_holder
{
protected:
    /** The user-declared foreach loop variable ('name : type' part). Rebuilt (construct/destruct) every iteration. */
    std::shared_ptr<variable_statement> _loop_var;
    /** The source expression (initexpr): array, iterator, or sequence. */
    std::shared_ptr<expression> _source_expr;
    /** The loop body. */
    std::shared_ptr<statement> _nested_stmt;

    /** Iteration strategy, set by type_reference_resolver once _source_expr's type is known. */
    foreach_kind _kind = foreach_kind::UNRESOLVED;

    // ── SEQUENCE variant only (synthesized by type_reference_resolver) ─────
    /**
     * Hidden owner variable holding the iterator obtained from the sequence source
     * (via a synthesized 'source_expr.iterator()' or 'source_expr.constIterator()' call).
     * Constructed once, before the loop begins; destroyed once, after the loop ends.
     * Null for ARRAY and ITERATOR (which iterate directly over source_expr/an existing
     * iterator, taking no ownership of anything).
     */
    std::shared_ptr<variable_statement> _iterator_var;

    // ── ARRAY variant only (synthesized by type_reference_resolver) ────────
    /**
     * Hidden reference variable bound once, before the loop begins, to the
     * (possibly non-idempotent) source expression: '$source : <array>& = source_expr'.
     * The size test ('_test_expr') and the per-iteration subscript
     * ('_current_expr') both read the array through this variable instead of
     * re-evaluating source_expr, so any runtime side effect of evaluating
     * source_expr (e.g. constructing a temporary array literal) happens
     * exactly once rather than once per iteration. Null for ITERATOR and
     * SEQUENCE (which never re-evaluate source_expr more than once already).
     */
    std::shared_ptr<variable_statement> _source_var;

    // ── ARRAY / ITERATOR / SEQUENCE common driver variable ──────────────────
    /**
     * Hidden per-loop "driver" variable, constructed once before the loop and updated
     * once per iteration by _step_expr:
     *   - ARRAY: an 'unsigned int' index counter, initialised to 0.
     *   - ITERATOR / SEQUENCE: an 'OptionalRef<T>'/'OptionalConstRef<T>' holder,
     *     initialised to the first 'next()' call result.
     */
    std::shared_ptr<variable_statement> _index_var;
    /** ARRAY: 'index_var < source_expr.size'. ITERATOR/SEQUENCE: 'index_var.hasValue()'. */
    std::shared_ptr<expression> _test_expr;
    /** ARRAY: 'index_var++'. ITERATOR/SEQUENCE: 'index_var = iterator.next()'. */
    std::shared_ptr<expression> _step_expr;
    /**
     * The current-element expression, adapted to the loop variable's declared type and
     * used as _loop_var's init_expr. ARRAY: 'source_expr[index_var]'. ITERATOR/SEQUENCE:
     * 'index_var.get()'.
     */
    std::shared_ptr<expression> _current_expr;

    std::shared_ptr<variable_definition> do_create_variable(const std::string &name, bool is_static, bool is_thread_local = false) override;
    void on_variable_defined(std::shared_ptr<variable_definition>) override;

public:
    foreach_statement() = delete;
    foreach_statement(const std::shared_ptr<statement>& parent) : statement(parent) {}

    void accept(model_visitor& visitor) override;

    std::shared_ptr<k::parse::ast::foreach_statement> get_ast_foreach_stmt() const;

    void set_ast_foreach_stmt(const std::shared_ptr<k::parse::ast::foreach_statement> &ast_foreach_stmt);

    const std::shared_ptr<variable_statement> &get_loop_var() const;

    const std::shared_ptr<expression> &get_source_expr() const;

    void set_source_expr(const std::shared_ptr<expression> &source_expr);

    const std::shared_ptr<statement> &get_nested_stmt() const;

    void set_nested_stmt(const std::shared_ptr<statement> &nested_stmt);

    foreach_kind get_kind() const { return _kind; }

    void set_kind(foreach_kind kind) { _kind = kind; }

    const std::shared_ptr<variable_statement> &get_iterator_var() const;

    void set_iterator_var(const std::shared_ptr<variable_statement> &iterator_var);

    const std::shared_ptr<variable_statement> &get_source_var() const;

    void set_source_var(const std::shared_ptr<variable_statement> &source_var);

    const std::shared_ptr<variable_statement> &get_index_var() const;

    void set_index_var(const std::shared_ptr<variable_statement> &index_var);

    const std::shared_ptr<expression> &get_test_expr() const;

    void set_test_expr(const std::shared_ptr<expression> &test_expr);

    const std::shared_ptr<expression> &get_step_expr() const;

    void set_step_expr(const std::shared_ptr<expression> &step_expr);

    const std::shared_ptr<expression> &get_current_expr() const;

    void set_current_expr(const std::shared_ptr<expression> &current_expr);

    std::shared_ptr<variable_holder> get_variable_holder() override;
    std::shared_ptr<const variable_holder> get_variable_holder() const override;

    lex::opt_any_lexeme get_first_lexeme() const override;
    lex::opt_any_lexeme get_last_lexeme() const override;
    lex::opt_any_lexeme get_interest_lexeme() const override;
};


/**
 * Expression statement
 */
class expression_statement : public statement
{
private:
    expression_statement(const std::shared_ptr<statement>& parent, const std::shared_ptr<expression>& expr) :
            statement(parent), _expression(expr) {}

    std::shared_ptr<expression> _expression;


    friend class block;
    static std::shared_ptr<expression_statement> make_shared(const std::shared_ptr<statement>& parent) {
        return std::shared_ptr<expression_statement>(new expression_statement(parent));
    }

    static std::shared_ptr<expression_statement> make_shared(const std::shared_ptr<statement>& parent, std::shared_ptr<expression> expr) {
        std::shared_ptr<expression_statement> res(new expression_statement(parent, expr));
        res->set_this_as_parent_to(expr);
        return res;
    }

public:
    expression_statement() = delete;
    expression_statement(const std::shared_ptr<statement>& parent) : statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_expression_statement(std::shared_ptr<k::parse::ast::expression_statement> ast) {
        _ast_node = std::move(ast);
    }

    std::shared_ptr<k::parse::ast::expression_statement> get_ast_expression_statement() const {
        return get_ast_node_as<k::parse::ast::expression_statement>();
    }

    std::shared_ptr<expression> get_expression() { return _expression; };
    std::shared_ptr<const expression> get_expression() const { return _expression; };

    expression_statement& set_expression(std::shared_ptr<expression> expr) {
        _expression = std::move(expr);
        set_this_as_parent_to(_expression);
        return *this;
    }

    lex::opt_any_lexeme get_first_lexeme() const override;
    lex::opt_any_lexeme get_last_lexeme() const override;
    lex::opt_any_lexeme get_interest_lexeme() const override;
};

/**
 * Variable declaration statement
 */
class variable_statement : public statement, public variable_definition
{
protected:
    friend class block;
    friend class for_statement;
    friend class foreach_statement;
    friend class switch_statement;
    friend class if_else_statement;
    friend class catch_clause;
    friend class case_binding_scope;
    friend class gen::implementation_generator;
    friend class template_instantiator;

    std::shared_ptr<parameter> _func_param;

    variable_statement(const std::shared_ptr<statement> &parent) :
            statement(parent) {}

    static std::shared_ptr<variable_statement> make_shared(const std::shared_ptr<statement>& parent) {
        return std::shared_ptr<variable_statement>(new variable_statement(parent));
    }

    static std::shared_ptr<variable_statement> make_shared(const std::shared_ptr<statement>& parent, const std::string& name) {
        auto var_def = std::shared_ptr<variable_statement>(new variable_statement(parent));
        var_def->init(name);
        return var_def;
    }

    void update_mangled_name() override;

public:
    void accept(model_visitor& visitor) override;

    void set_as_parameter(std::shared_ptr<parameter> func_param) {
        _func_param = func_param;
    }

    std::shared_ptr<parameter> get_as_parameter() const {
        return _func_param;
    }

    bool is_parameter() const {
        return (bool)_func_param;
    }

    void set_ast_variable_decl(std::shared_ptr<k::parse::ast::variable_decl> ast) {
        // variable_decl has non-virtual diamond inheritance on ast_node
        // (declaration + statement both inherit from ast_node).
        // Use aliasing constructor to store the declaration::ast_node subobject.
        if (ast) {
            k::parse::ast::ast_node* base = static_cast<k::parse::ast::declaration*>(ast.get());
            _ast_node = std::shared_ptr<k::parse::ast::ast_node>(std::move(ast), base);
        }
    }

    std::shared_ptr<k::parse::ast::variable_decl> get_ast_variable_decl() const {
        return get_ast_node_as<k::parse::ast::variable_decl>();
    }

    virtual variable_definition& set_init_expr(std::shared_ptr<constructor_invocation_expression> init_expr) override;

    lex::opt_any_lexeme get_first_lexeme() const override;
    lex::opt_any_lexeme get_last_lexeme() const override;
    lex::opt_any_lexeme get_interest_lexeme() const override;
};


/**
 * Throw statement — throws an exception object.
 */
class throw_statement : public statement
{
protected:
    std::shared_ptr<expression> _expression;

public:
    throw_statement() = delete;
    throw_statement(const std::shared_ptr<statement>& parent) :
            statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_throw_statement(std::shared_ptr<k::parse::ast::throw_statement> ast) {
        _ast_node = std::move(ast);
    }

    std::shared_ptr<const k::parse::ast::throw_statement> get_ast_throw_statement() const {
        return get_ast_node_as<k::parse::ast::throw_statement>();
    }

    std::shared_ptr<expression> get_expression() { return _expression; }
    std::shared_ptr<const expression> get_expression() const { return _expression; }

    throw_statement& set_expression(std::shared_ptr<expression> expr) {
        _expression = expr;
        set_this_as_parent_to(_expression);
        return *this;
    }

    lex::opt_any_lexeme get_first_lexeme() const override;
    lex::opt_any_lexeme get_last_lexeme() const override;
    lex::opt_any_lexeme get_interest_lexeme() const override;
};

/**
 * Catch clause — a single handler in a try-catch statement.
 * Declares a variable holding the caught exception reference.
 */
class catch_clause : public statement, public variable_holder
{
protected:
    friend class block;

    bool _is_const = false;
    std::shared_ptr<variable_statement> _exception_var;
    std::shared_ptr<block> _body;

    std::shared_ptr<variable_definition> do_create_variable(const std::string &name, bool is_static, bool is_thread_local = false) override;
    void on_variable_defined(std::shared_ptr<variable_definition>) override;

public:
    catch_clause() = delete;
    catch_clause(const std::shared_ptr<statement>& parent) :
            statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_catch_clause(std::shared_ptr<k::parse::ast::catch_clause> ast) {
        _ast_node = std::move(ast);
    }

    std::shared_ptr<const k::parse::ast::catch_clause> get_ast_catch_clause() const {
        return get_ast_node_as<k::parse::ast::catch_clause>();
    }

    bool is_const() const { return _is_const; }
    void set_const(bool c) { _is_const = c; }

    std::shared_ptr<variable_statement> get_exception_var() { return _exception_var; }
    std::shared_ptr<const variable_statement> get_exception_var() const { return _exception_var; }
    void set_exception_var(std::shared_ptr<variable_statement> var) { _exception_var = std::move(var); }

    std::shared_ptr<block> get_body() { return _body; }
    std::shared_ptr<const block> get_body() const { return _body; }
    void set_body(std::shared_ptr<block> body) {
        _body = std::move(body);
        if (_body) set_this_as_parent_to(std::static_pointer_cast<statement>(_body));
    }

    std::shared_ptr<variable_holder> get_variable_holder() override;
    std::shared_ptr<const variable_holder> get_variable_holder() const override;
};

/**
 * Try-catch statement — exception handling block.
 */
class try_catch_statement : public statement
{
protected:
    std::shared_ptr<block> _try_body;
    std::vector<std::shared_ptr<catch_clause>> _catch_clauses;
    std::shared_ptr<block> _finally_body;

public:
    try_catch_statement() = delete;
    try_catch_statement(const std::shared_ptr<statement>& parent) :
            statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_try_catch_statement(std::shared_ptr<k::parse::ast::try_catch_statement> ast) {
        _ast_node = std::move(ast);
    }

    std::shared_ptr<const k::parse::ast::try_catch_statement> get_ast_try_catch_statement() const {
        return get_ast_node_as<k::parse::ast::try_catch_statement>();
    }

    std::shared_ptr<block> get_try_body() { return _try_body; }
    std::shared_ptr<const block> get_try_body() const { return _try_body; }
    void set_try_body(std::shared_ptr<block> body) {
        _try_body = std::move(body);
        if (_try_body) set_this_as_parent_to(std::static_pointer_cast<statement>(_try_body));
    }

    const std::vector<std::shared_ptr<catch_clause>>& get_catch_clauses() const { return _catch_clauses; }
    std::vector<std::shared_ptr<catch_clause>>& get_catch_clauses() { return _catch_clauses; }
    void add_catch_clause(std::shared_ptr<catch_clause> clause) {
        _catch_clauses.push_back(std::move(clause));
    }

    std::shared_ptr<block> get_finally_body() { return _finally_body; }
    std::shared_ptr<const block> get_finally_body() const { return _finally_body; }
    void set_finally_body(std::shared_ptr<block> body) {
        _finally_body = std::move(body);
        if (_finally_body) set_this_as_parent_to(std::static_pointer_cast<statement>(_finally_body));
    }
};


/**
 * Statement block.
 */
class block : public statement , public variable_holder, public using_holder, public alias_holder {
protected:
    friend class function;

    /** Function directly holding this block, if any. */
    std::shared_ptr<function> _function;

    /** List of statements of this block. */
    std::vector<std::shared_ptr<statement>> _statements;

    void set_as_parent(std::shared_ptr<function> func) {
        _parent = func;
        _function = func;
    }

    std::shared_ptr<variable_definition> do_create_variable(const std::string &name, bool is_static, bool is_thread_local = false) override;
    void on_variable_defined(std::shared_ptr<variable_definition>) override;

public:
    using iterator = std::vector<std::shared_ptr<statement>>::iterator;
    using const_iterator = std::vector<std::shared_ptr<statement>>::const_iterator;

    block() = delete;
    block(const std::shared_ptr<element>& parent) : statement(parent) {}

    void accept(model_visitor& visitor) override;

    void set_ast_block_statement(std::shared_ptr<k::parse::ast::block_statement> ast) {
        _ast_node = std::move(ast);
    }

    std::shared_ptr<const k::parse::ast::block_statement> get_ast_block_statement() const {
        return get_ast_node_as<k::parse::ast::block_statement>();
    }

    const std::vector<std::shared_ptr<statement>>& get_statements() const {
        return _statements;
    }

    std::vector<std::shared_ptr<statement>>& get_statements() {
        return _statements;
    }

    void append_statement(std::shared_ptr<statement> stmt);

    iterator insert_statement(const_iterator pos, std::shared_ptr<statement> stmt);

    iterator begin() { return _statements.begin(); }
    iterator end() { return _statements.end(); }
    const_iterator begin() const { return _statements.begin(); }
    const_iterator end() const { return _statements.end(); }

    std::shared_ptr<variable_holder> get_variable_holder() override;
    std::shared_ptr<const variable_holder> get_variable_holder() const override;

    std::shared_ptr<function> get_function() override;
    std::shared_ptr<const function> get_function() const override;

    std::shared_ptr<function> get_direct_function() {return _function;}
    std::shared_ptr<const function> get_direct_function() const {return _function;}
};


} // namespace k::model
#endif //KLANG_MODEL_STATEMENTS_HPP
