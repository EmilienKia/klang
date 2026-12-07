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

#include "statements.hpp"
#include "expressions.hpp"

#include "model_visitor.hpp"

#include "../common/tools.hpp"

#include <functional>

namespace k::model {


//
// Statement
//

void statement::set_this_as_parent_to(std::shared_ptr<expression> expr) {
    expr->set_parent(shared_as<statement>());
}

void statement::set_this_as_parent_to(std::shared_ptr<statement> stmt) {
    stmt->set_parent(shared_as<statement>());
}

void statement::accept(model_visitor &visitor) {
    visitor.visit_statement(*this);
}

std::shared_ptr<variable_holder> statement::get_variable_holder() {
    return parent<variable_holder>();
}

std::shared_ptr<const variable_holder> statement::get_variable_holder() const {
    return parent<variable_holder>();
}

std::shared_ptr<block> statement::get_block() {
    return ancestor<block>();
}

std::shared_ptr<const block> statement::get_block() const {
    return ancestor<block>();
}

std::shared_ptr<function> statement::get_function() {
    auto blk = get_block();
    return blk ? blk->get_function() : nullptr;
}

std::shared_ptr<const function> statement::get_function() const {
    auto blk = get_block();
    return blk ? blk->get_function() : nullptr;
}


//
// Return statement
//
void return_statement::accept(model_visitor &visitor) {
    visitor.visit_return_statement(*this);
}

//
// Break statement
//
void break_statement::accept(model_visitor &visitor) {
    visitor.visit_break_statement(*this);
}

//
// Continue statement
//
void continue_statement::accept(model_visitor &visitor) {
    visitor.visit_continue_statement(*this);
}


//
// Switch statement and labels
//
void switch_statement::accept(model_visitor &visitor) {
    visitor.visit_switch_statement(*this);
}

std::vector<std::shared_ptr<case_statement>> switch_statement::get_case_labels() const {
    std::vector<std::shared_ptr<case_statement>> result;
    for (const auto& weak : _case_labels) {
        if (auto label = weak.lock()) result.push_back(std::move(label));
    }
    return result;
}

void case_statement::accept(model_visitor &visitor) {
    visitor.visit_case_statement(*this);
}

// Labels belong to the nearest switch; a function (lambda) body boundary stops the walk
// because a function is not a statement.
static std::shared_ptr<switch_statement> find_enclosing_switch(const std::shared_ptr<statement>& start) {
    for (auto current = start; current; current = current->get_parent_stmt()) {
        if (auto sw = std::dynamic_pointer_cast<switch_statement>(current)) return sw;
    }
    return nullptr;
}

std::shared_ptr<switch_statement> case_statement::get_switch() {
    return find_enclosing_switch(get_parent_stmt());
}

std::shared_ptr<variable_definition> case_binding_scope::do_create_variable(const std::string &name, bool, bool) {
    return std::shared_ptr<variable_definition>(variable_statement::make_shared(shared_as<statement>(), name));
}

void case_statement::adopt_alternative() {
    auto alt = _alternative;
    _alternative.reset();
    if (!alt) return;
    // The declaration of the label reading was registered in an enclosing holder when the model was built; the
    // variable is already reparented to this case, so look for the holder among the case's ancestors.
    if (auto var = std::dynamic_pointer_cast<variable_statement>(_nested_stmt)) {
        for (auto cur = parent<element>(); cur; cur = cur->parent<element>()) {
            if (auto holder = std::dynamic_pointer_cast<variable_holder>(cur)) {
                if (holder->erase_variable_if(var->get_short_name(), var)) break;
            }
        }
    }
    _ast_node = alt->_ast_node;
    _value_expr.reset();
    _label_type = alt->_label_type;
    _binding_name = alt->_binding_name;
    ensure_binding();
    set_nested_stmt(alt->_nested_stmt);
}

void case_statement::ensure_binding() {
    if (_binding_scope || _binding_name.empty()) return;
    _binding_scope = std::make_shared<case_binding_scope>(parent<element>());
    _binding_var = std::dynamic_pointer_cast<variable_statement>(_binding_scope->append_variable(_binding_name));
}

namespace {

/** True when the statement is a case or default label. */
bool is_switch_label(const std::shared_ptr<statement>& stmt) {
    return std::dynamic_pointer_cast<case_statement>(stmt) || std::dynamic_pointer_cast<default_statement>(stmt);
}

/** The statement directly under a label, null for another kind of statement. */
std::shared_ptr<statement> label_nested(const std::shared_ptr<statement>& stmt) {
    if (auto c = std::dynamic_pointer_cast<case_statement>(stmt)) return c->get_nested_stmt();
    if (auto d = std::dynamic_pointer_cast<default_statement>(stmt)) return d->get_nested_stmt();
    return nullptr;
}

/** True when a label of the enclosing switch is located in the statement (nested switches own their labels). */
bool contains_own_label(const std::shared_ptr<statement>& stmt) {
    if (!stmt) return false;
    if (is_switch_label(stmt)) return true;
    if (auto blk = std::dynamic_pointer_cast<block>(stmt)) {
        for (auto& child : blk->get_statements()) {
            if (contains_own_label(child)) return true;
        }
        return false;
    }
    if (auto if_stmt = std::dynamic_pointer_cast<if_else_statement>(stmt)) {
        return contains_own_label(if_stmt->get_then_stmt()) || contains_own_label(if_stmt->get_else_stmt());
    }
    if (auto while_stmt = std::dynamic_pointer_cast<while_statement>(stmt)) {
        return contains_own_label(while_stmt->get_nested_stmt());
    }
    if (auto for_stmt = std::dynamic_pointer_cast<for_statement>(stmt)) {
        return contains_own_label(for_stmt->get_nested_stmt());
    }
    if (auto foreach_stmt = std::dynamic_pointer_cast<foreach_statement>(stmt)) {
        return contains_own_label(foreach_stmt->get_nested_stmt());
    }
    if (auto try_stmt = std::dynamic_pointer_cast<try_catch_statement>(stmt)) {
        if (contains_own_label(try_stmt->get_try_body()) || contains_own_label(try_stmt->get_finally_body())) return true;
        for (auto& clause : try_stmt->get_catch_clauses()) {
            if (clause && contains_own_label(clause->get_body())) return true;
        }
        return false;
    }
    if (auto clause = std::dynamic_pointer_cast<catch_clause>(stmt)) {
        return contains_own_label(clause->get_body());
    }
    return false;
}

/**
 * Conservative: false only when control entering the statement certainly never reaches its end
 * (return, throw, break, continue). Loops, try statements and nested switches are assumed to complete.
 */
bool can_complete_normally(const std::shared_ptr<statement>& stmt) {
    if (!stmt) return true;
    if (std::dynamic_pointer_cast<return_statement>(stmt) || std::dynamic_pointer_cast<throw_statement>(stmt)
        || std::dynamic_pointer_cast<break_statement>(stmt) || std::dynamic_pointer_cast<continue_statement>(stmt)) {
        return false;
    }
    if (is_switch_label(stmt)) return can_complete_normally(label_nested(stmt));
    if (auto blk = std::dynamic_pointer_cast<block>(stmt)) {
        bool live = true;
        for (auto& child : blk->get_statements()) {
            // A label is a jump target: the code after it is reachable again.
            if (is_switch_label(child) || contains_own_label(child)) live = true;
            if (live) live = can_complete_normally(child);
        }
        return live;
    }
    if (auto if_stmt = std::dynamic_pointer_cast<if_else_statement>(stmt)) {
        if (!if_stmt->get_else_stmt()) return true;
        return can_complete_normally(if_stmt->get_then_stmt()) || can_complete_normally(if_stmt->get_else_stmt());
    }
    return true;
}

} // namespace

namespace {

/** The statements directly nested in a container statement that can hold labels of the enclosing switch. */
std::vector<std::shared_ptr<statement>> nested_statements(const std::shared_ptr<statement>& stmt) {
    std::vector<std::shared_ptr<statement>> out;
    if (auto blk = std::dynamic_pointer_cast<block>(stmt)) {
        out = blk->get_statements();
    } else if (auto if_stmt = std::dynamic_pointer_cast<if_else_statement>(stmt)) {
        out = {if_stmt->get_then_stmt(), if_stmt->get_else_stmt()};
    } else if (auto while_stmt = std::dynamic_pointer_cast<while_statement>(stmt)) {
        out = {while_stmt->get_nested_stmt()};
    } else if (auto for_stmt = std::dynamic_pointer_cast<for_statement>(stmt)) {
        out = {for_stmt->get_nested_stmt()};
    } else if (auto foreach_stmt = std::dynamic_pointer_cast<foreach_statement>(stmt)) {
        out = {foreach_stmt->get_nested_stmt()};
    } else if (auto try_stmt = std::dynamic_pointer_cast<try_catch_statement>(stmt)) {
        out = {try_stmt->get_try_body(), try_stmt->get_finally_body()};
        for (auto& clause : try_stmt->get_catch_clauses()) out.push_back(clause ? clause->get_body() : nullptr);
    } else if (auto clause = std::dynamic_pointer_cast<catch_clause>(stmt)) {
        out = {clause->get_body()};
    }
    return out;
}

/** True when a label chain or a statement nested in the statement declares a type-case binding. */
bool has_binding_label_in(std::shared_ptr<statement> stmt) {
    while (is_switch_label(stmt)) {
        if (auto c = std::dynamic_pointer_cast<case_statement>(stmt); c && c->has_binding()) return true;
        stmt = label_nested(stmt);
    }
    for (auto& child : nested_statements(stmt)) {
        if (child && has_binding_label_in(child)) return true;
    }
    return false;
}

} // namespace

bool switch_statement::has_binding_labels() const {
    return has_binding_label_in(_body_stmt);
}

std::shared_ptr<type> case_statement::get_object_type() const {
    if (_binding_var && _binding_var->get_type()) return _binding_var->get_type();
    auto t = type::remove_const(type::canonical(_label_type));
    if (!t) return _label_type;
    if (std::dynamic_pointer_cast<reference_type>(t) || std::dynamic_pointer_cast<pointer_type>(t)
        || std::dynamic_pointer_cast<link_type>(t) || std::dynamic_pointer_cast<view_type>(t)
        || type::is_drain(t)) {
        return _label_type;
    }
    return std::static_pointer_cast<type>(type::make_pinned_reference(_label_type));
}

bool switch_statement::starts_deferred_region(const std::shared_ptr<statement>& item) {
    for (auto cur = item; is_switch_label(cur); cur = label_nested(cur)) {
        if (auto c = std::dynamic_pointer_cast<case_statement>(cur); c && c->is_decision_deferred()) return true;
    }
    return false;
}

bool switch_statement::carries_label(const std::shared_ptr<statement>& item) {
    return is_switch_label(item) || contains_own_label(item);
}

std::vector<std::shared_ptr<statement>> switch_statement::label_region(case_statement& label) const {
    std::vector<std::shared_ptr<statement>> region;
    // The label may sit in a block nested in the switch body: its siblings are the statements of that block.
    auto holder = label.parent<element>();
    while (holder && is_switch_label(std::dynamic_pointer_cast<statement>(holder))) holder = holder->parent<element>();
    auto blk = std::dynamic_pointer_cast<block>(holder);
    if (!blk) blk = std::dynamic_pointer_cast<block>(_body_stmt);
    if (!blk) return region;
    bool inside = false;
    for (const auto& item : blk->get_statements()) {
        if (inside) {
            if (carries_label(item)) break;
            region.push_back(item);
            continue;
        }
        for (auto cur = item; is_switch_label(cur); cur = label_nested(cur)) {
            if (cur.get() == &label) inside = true;
        }
    }
    return region;
}

void switch_statement::rebuild_binding_scopes() {
    using layout_t = case_statement::binding_layout_info;

    std::function<void(const std::vector<std::shared_ptr<statement>>&, bool)> scan;
    std::function<void(const std::shared_ptr<statement>&, bool)> scan_container;

    // A sequence is the statements of a block, or a single statement. flow_in tells whether the control can
    // reach its first statement other than by a jump to a label (code before the first label of the switch
    // body is unreachable; the body of a loop or a handler is entered again and again).
    scan = [&](const std::vector<std::shared_ptr<statement>>& items, bool seq_flow_in) {
        // The binding case owning the statements met since the last label, null when the flow comes from another label.
        std::shared_ptr<case_statement> owner;
        // The case label whose region the flow is in (null after a default label or a nested label): it is the
        // only label that can fall into the next one, and its entry is what a fallthrough proof can rely on.
        std::shared_ptr<case_statement> flow_label;
        // True when the control can reach the current statement from the previous ones.
        bool flow_live = seq_flow_in;

        for (auto& item : items) {
            if (!item) continue;
            const bool flow_in = flow_live;
            const auto flow_in_label = flow_label;

            // Label chain: outermost label first.
            std::vector<std::shared_ptr<statement>> chain;
            std::shared_ptr<statement> inner = item;
            while (is_switch_label(inner)) {
                chain.push_back(inner);
                inner = label_nested(inner);
            }

            if (chain.empty()) {
                if (contains_own_label(item)) {
                    owner.reset();
                    flow_label.reset();
                    scan_container(item, flow_in);
                } else if (owner) {
                    owner->get_binding_scope()->adopt(item);
                }
            } else {
                owner.reset();
                flow_label.reset();
                for (size_t j = 0; j < chain.size(); ++j) {
                    auto c = std::dynamic_pointer_cast<case_statement>(chain[j]);
                    const bool last = j + 1 == chain.size();
                    if (!c) continue; // A default label: nothing to prove for it, and it gives no knowledge.

                    auto layout = std::make_shared<layout_t>();
                    layout->place = layout_t::placement::ok;
                    if (j == 0) {
                        if (flow_in) {
                            if (flow_in_label) {
                                layout->fall_in = layout_t::entry::from_binding;
                                layout->source = flow_in_label;
                            } else {
                                layout->fall_in = layout_t::entry::unprovable;
                            }
                        }
                    } else {
                        auto before = std::dynamic_pointer_cast<case_statement>(chain[j - 1]);
                        if (before) {
                            layout->fall_in = layout_t::entry::from_binding;
                            layout->source = before;
                        } else {
                            layout->fall_in = layout_t::entry::unprovable;
                        }
                    }
                    if (c->has_binding()) {
                        c->ensure_binding();
                        c->get_binding_scope()->set_scope_parent(c->parent<element>());
                    }
                    if (last) {
                        // The innermost label covers its statement and the following ones up to the next label.
                        // A label nested in the statement can be jumped to without entering this label: the
                        // type resolver only accepts it for a binding that can be rebuilt there (a static one).
                        if (contains_own_label(inner)) {
                            layout->place = layout_t::placement::label_in_body;
                            if (c->has_binding()) c->get_binding_scope()->adopt(inner);
                        } else {
                            flow_label = c;
                            if (c->has_binding()) {
                                c->get_binding_scope()->adopt(inner);
                                owner = c;
                            }
                        }
                    }
                    c->set_binding_layout(layout);
                }
                // A chain ending with a default label has no case label whose entry could be relied on.
                if (!std::dynamic_pointer_cast<case_statement>(chain.back())) flow_label.reset();
                if (contains_own_label(inner)) scan_container(inner, true);
            }

            flow_live = can_complete_normally(item) && (flow_in || !chain.empty() || contains_own_label(item));
        }
    };

    // The statements nested in a container are scanned with the entry rule of the container.
    scan_container = [&](const std::shared_ptr<statement>& stmt, bool flow_in) {
        if (auto blk = std::dynamic_pointer_cast<block>(stmt)) {
            scan(blk->get_statements(), flow_in);
        } else if (auto if_stmt = std::dynamic_pointer_cast<if_else_statement>(stmt)) {
            scan({if_stmt->get_then_stmt()}, flow_in);
            scan({if_stmt->get_else_stmt()}, flow_in);
        } else if (std::dynamic_pointer_cast<while_statement>(stmt) || std::dynamic_pointer_cast<for_statement>(stmt)
                   || std::dynamic_pointer_cast<foreach_statement>(stmt)) {
            // The end of the body flows back to its start.
            for (auto& child : nested_statements(stmt)) scan({child}, true);
        } else if (auto try_stmt = std::dynamic_pointer_cast<try_catch_statement>(stmt)) {
            scan({try_stmt->get_try_body()}, flow_in);
            scan({try_stmt->get_finally_body()}, true);
            for (auto& clause : try_stmt->get_catch_clauses()) {
                if (clause) scan({clause->get_body()}, true);
            }
        } else if (auto clause = std::dynamic_pointer_cast<catch_clause>(stmt)) {
            scan({clause->get_body()}, true);
        }
    };

    std::vector<std::shared_ptr<statement>> items;
    if (auto blk = std::dynamic_pointer_cast<block>(_body_stmt)) {
        items = blk->get_statements();
    } else if (_body_stmt) {
        items.push_back(_body_stmt);
    }
    scan(items, false);
}

void default_statement::accept(model_visitor &visitor) {
    visitor.visit_default_statement(*this);
}

std::shared_ptr<switch_statement> default_statement::get_switch() {
    return find_enclosing_switch(get_parent_stmt());
}

//
// Throw statement
//
void throw_statement::accept(model_visitor &visitor) {
    visitor.visit_throw_statement(*this);
}


//
// Catch clause
//
void catch_clause::accept(model_visitor &visitor) {
    visitor.visit_catch_clause(*this);
}

std::shared_ptr<variable_definition> catch_clause::do_create_variable(const std::string &name, bool is_static, bool is_thread_local) {
    if (is_static || is_thread_local) {
        std::clog << "A catch-declared variable cannot be declared static or threadlocal : " << name << ", ignore it" << std::endl;
    }
    auto var = variable_statement::make_shared(shared_as<statement>(), name);
    _exception_var = var;
    return var;
}

void catch_clause::on_variable_defined(std::shared_ptr<variable_definition>) {
}

std::shared_ptr<variable_holder> catch_clause::get_variable_holder() {
    return shared_as<variable_holder>();
}

std::shared_ptr<const variable_holder> catch_clause::get_variable_holder() const {
    return shared_as<const variable_holder>();
}


//
// Try-catch statement
//
void try_catch_statement::accept(model_visitor &visitor) {
    visitor.visit_try_catch_statement(*this);
}


//
// If then else statement
//
void if_else_statement::accept(model_visitor &visitor) {
    visitor.visit_if_else_statement(*this);
}

std::shared_ptr<variable_holder> if_else_statement::get_variable_holder() {
    return shared_as<variable_holder>();
}

std::shared_ptr<const variable_holder> if_else_statement::get_variable_holder() const {
    return shared_as<const variable_holder>();
}

std::shared_ptr<variable_definition> if_else_statement::do_create_variable(const std::string &name, bool is_static, bool is_thread_local) {
    if (is_static || is_thread_local) {
        std::clog << "An if-declared variable cannot be declared static or threadlocal : " << name << ", ignore it" << std::endl;
    }
    return std::shared_ptr<variable_definition>(variable_statement::make_shared(shared_as<statement>(), name));
}

void if_else_statement::on_variable_defined(std::shared_ptr<variable_definition> var) {
    _cond_vars.push_back(std::dynamic_pointer_cast<variable_statement>(var));
}

void if_else_statement::add_cond_var(const std::shared_ptr<variable_statement>& var) {
    if (var) {
        _cond_vars.push_back(var);
        set_this_as_parent_to(var);
        if (!var->get_short_name().empty()) {
            _vars[var->get_short_name()] = var;
        }
    }
}

//
// While statement
//
void while_statement::accept(model_visitor &visitor) {
    visitor.visit_while_statement(*this);
}

//
// For statement
//
void for_statement::accept(model_visitor &visitor) {
    visitor.visit_for_statement(*this);
}

std::shared_ptr<k::parse::ast::for_statement> for_statement::get_ast_for_stmt() const {
    return get_ast_node_as<k::parse::ast::for_statement>();
}

void for_statement::set_ast_for_stmt(const std::shared_ptr<k::parse::ast::for_statement> &ast_for_stmt) {
    _ast_node = ast_for_stmt;
}

const std::shared_ptr<variable_statement>& for_statement::get_decl_stmt() const {
    return _decl_stmt;
}

void for_statement::set_decl_stmt(const std::shared_ptr<variable_statement> &decl_stmt) {
    _decl_stmt = decl_stmt;
    set_this_as_parent_to(_decl_stmt);
    // Also register the variable in _vars so that symbol lookup from the test,
    // step, and body expressions can find it by walking up the parent chain.
    // This is needed when set_decl_stmt is called directly (e.g. during template
    // cloning) instead of going through append_variable+on_variable_defined.
    if (decl_stmt && !decl_stmt->get_short_name().empty()) {
        const std::string& name = decl_stmt->get_short_name();
        if (!_vars.contains(name)) {
            _vars[name] = decl_stmt;
        }
    }
}

const std::shared_ptr<expression>& for_statement::get_test_expr() const {
    return _test_expr;
}

void for_statement::set_test_expr(const std::shared_ptr<expression> &test_expr) {
    _test_expr = test_expr;
    set_this_as_parent_to(_test_expr);
}

const std::shared_ptr<expression>& for_statement::get_step_expr() const {
    return _step_expr;
}

void for_statement::set_step_expr(const std::shared_ptr<expression> &step_expr) {
    _step_expr = step_expr;
    set_this_as_parent_to(_step_expr);
}

const std::shared_ptr<statement>& for_statement::get_nested_stmt() const {
    return _nested_stmt;
}

void for_statement::set_nested_stmt(const std::shared_ptr<statement> &nested_stmt) {
    _nested_stmt = nested_stmt;
    set_this_as_parent_to(_nested_stmt);
}

std::shared_ptr<variable_holder> for_statement::get_variable_holder() {
    return shared_as<variable_holder>();
}

std::shared_ptr<const variable_holder> for_statement::get_variable_holder() const {
    return shared_as<const variable_holder>();
}

std::shared_ptr<variable_definition> for_statement::do_create_variable(const std::string &name, bool is_static, bool is_thread_local) {
    if (is_static || is_thread_local) {
        std::clog << "A for-declared variable cannot be declared static or threadlocal : " << name << ", ignore it" << std::endl;
    }
    return std::shared_ptr<variable_definition>(variable_statement::make_shared(shared_as<statement>(), name));
}

void for_statement::on_variable_defined(std::shared_ptr<variable_definition> var) {
    _decl_stmt = std::dynamic_pointer_cast<variable_statement>(var);
}


//
// Foreach statement
//
std::shared_ptr<expression> switch_statement::get_source_selector_expr() const {
    if (_selector_omitted) return nullptr;
    if (_owner_var && _owner_var->get_init_expr()) {
        auto init = _owner_var->get_init_expr();
        // A hidden selector variable wraps the selector in its constructor invocation.
        if (auto ctor = std::dynamic_pointer_cast<constructor_invocation_expression>(init); ctor && ctor->size() == 1) {
            return ctor->argument(0);
        }
        return init;
    }
    return _selector_expr;
}

std::shared_ptr<variable_statement> switch_statement::append_owner_var(const std::string& name) {
    _defining_owner_var = true;
    auto var = std::dynamic_pointer_cast<variable_statement>(append_variable(name));
    _defining_owner_var = false;
    return var;
}

void switch_statement::add_cond_var(const std::shared_ptr<variable_statement>& var) {
    if (var) {
        _cond_vars.push_back(var);
        set_this_as_parent_to(var);
        if (!var->get_short_name().empty()) {
            _vars[var->get_short_name()] = var;
        }
    }
}

std::shared_ptr<variable_holder> switch_statement::get_variable_holder() {
    return shared_as<variable_holder>();
}

std::shared_ptr<const variable_holder> switch_statement::get_variable_holder() const {
    return shared_as<const variable_holder>();
}

std::shared_ptr<variable_definition> switch_statement::do_create_variable(const std::string &name, bool is_static, bool is_thread_local) {
    if (is_static || is_thread_local) {
        std::clog << "A switch hidden variable cannot be declared static or threadlocal : " << name << ", ignore it" << std::endl;
    }
    return std::shared_ptr<variable_definition>(variable_statement::make_shared(shared_as<statement>(), name));
}

void switch_statement::on_variable_defined(std::shared_ptr<variable_definition> var) {
    auto stmt = std::dynamic_pointer_cast<variable_statement>(var);
    if (_defining_owner_var) {
        _owner_var = stmt;
    } else if (_defining_header) {
        _cond_vars.push_back(stmt);
    }
}

void foreach_statement::accept(model_visitor &visitor) {
    visitor.visit_foreach_statement(*this);
}

std::shared_ptr<k::parse::ast::foreach_statement> foreach_statement::get_ast_foreach_stmt() const {
    return get_ast_node_as<k::parse::ast::foreach_statement>();
}

void foreach_statement::set_ast_foreach_stmt(const std::shared_ptr<k::parse::ast::foreach_statement> &ast_foreach_stmt) {
    _ast_node = ast_foreach_stmt;
}

const std::shared_ptr<variable_statement>& foreach_statement::get_loop_var() const {
    return _loop_var;
}

const std::shared_ptr<expression>& foreach_statement::get_source_expr() const {
    return _source_expr;
}

void foreach_statement::set_source_expr(const std::shared_ptr<expression> &source_expr) {
    _source_expr = source_expr;
    set_this_as_parent_to(_source_expr);
}

const std::shared_ptr<statement>& foreach_statement::get_nested_stmt() const {
    return _nested_stmt;
}

void foreach_statement::set_nested_stmt(const std::shared_ptr<statement> &nested_stmt) {
    _nested_stmt = nested_stmt;
    set_this_as_parent_to(_nested_stmt);
}

const std::shared_ptr<variable_statement>& foreach_statement::get_iterator_var() const {
    return _iterator_var;
}

void foreach_statement::set_iterator_var(const std::shared_ptr<variable_statement> &iterator_var) {
    _iterator_var = iterator_var;
}

const std::shared_ptr<variable_statement>& foreach_statement::get_source_var() const {
    return _source_var;
}

void foreach_statement::set_source_var(const std::shared_ptr<variable_statement> &source_var) {
    _source_var = source_var;
}

const std::shared_ptr<variable_statement>& foreach_statement::get_index_var() const {
    return _index_var;
}

void foreach_statement::set_index_var(const std::shared_ptr<variable_statement> &index_var) {
    _index_var = index_var;
}

const std::shared_ptr<expression>& foreach_statement::get_test_expr() const {
    return _test_expr;
}

void foreach_statement::set_test_expr(const std::shared_ptr<expression> &test_expr) {
    _test_expr = test_expr;
    set_this_as_parent_to(_test_expr);
}

const std::shared_ptr<expression>& foreach_statement::get_step_expr() const {
    return _step_expr;
}

void foreach_statement::set_step_expr(const std::shared_ptr<expression> &step_expr) {
    _step_expr = step_expr;
    set_this_as_parent_to(_step_expr);
}

const std::shared_ptr<expression>& foreach_statement::get_current_expr() const {
    return _current_expr;
}

void foreach_statement::set_current_expr(const std::shared_ptr<expression> &current_expr) {
    _current_expr = current_expr;
    set_this_as_parent_to(_current_expr);
}

std::shared_ptr<variable_holder> foreach_statement::get_variable_holder() {
    return shared_as<variable_holder>();
}

std::shared_ptr<const variable_holder> foreach_statement::get_variable_holder() const {
    return shared_as<const variable_holder>();
}

std::shared_ptr<variable_definition> foreach_statement::do_create_variable(const std::string &name, bool is_static, bool is_thread_local) {
    if (is_static || is_thread_local) {
        std::clog << "A foreach-declared variable cannot be declared static or threadlocal : " << name << ", ignore it" << std::endl;
    }
    return std::shared_ptr<variable_definition>(variable_statement::make_shared(shared_as<statement>(), name));
}

void foreach_statement::on_variable_defined(std::shared_ptr<variable_definition> var) {
    // The user-declared loop variable is always created first (during model
    // building). Any subsequent hidden variable created later by
    // type_reference_resolver is routed as follows:
    //   - SEQUENCE: the first hidden variable is the owned iterator (_iterator_var,
    //     created before the driver variable, since the driver's init_expr calls
    //     next() on it); the second is the driver variable (_index_var).
    //   - ARRAY: the first hidden variable is the once-bound source reference
    //     (_source_var, created before the index variable, since the test/current
    //     expressions read the array through it); the second is the driver
    //     variable (_index_var).
    //   - ITERATOR: the (only) hidden variable is the driver (_index_var).
    // This relies on set_kind(...) having already been called before the first
    // hidden variable is appended.
    auto var_stmt = std::dynamic_pointer_cast<variable_statement>(var);
    if (!_loop_var) {
        _loop_var = var_stmt;
    } else if (_kind == foreach_kind::SEQUENCE && !_iterator_var) {
        _iterator_var = var_stmt;
    } else if (_kind == foreach_kind::ARRAY && !_source_var) {
        _source_var = var_stmt;
    } else {
        _index_var = var_stmt;
    }
}


//
// Expression statement
//
void expression_statement::accept(model_visitor &visitor) {
    visitor.visit_expression_statement(*this);
}

//
// Variable statement
//

void variable_statement::update_mangled_name() {
    // TODO Implement mangling scheme
}

void variable_statement::accept(model_visitor &visitor) {
    visitor.visit_variable_statement(*this);
}

variable_definition& variable_statement::set_init_expr(std::shared_ptr<constructor_invocation_expression> init_expr) {
    variable_definition::set_init_expr(init_expr);
    set_this_as_parent_to(init_expr);
    return *this;
}

//
// Block
//

void block::accept(model_visitor &visitor) {
    visitor.visit_block(*this);
}

std::shared_ptr<variable_holder> block::get_variable_holder() {
    return shared_as<variable_holder>();
}

std::shared_ptr<const variable_holder> block::get_variable_holder() const {
    return shared_as<const variable_holder>();
}

std::shared_ptr<function> block::get_function() {
    if(_function) {
        return _function;
    } else if(auto parent = get_block()) {
        return parent->get_function();
    } else {
        return nullptr;
    }
}

std::shared_ptr<const function> block::get_function() const {
    if(_function) {
        return _function;
    } else if(auto parent = get_block()) {
        return parent->get_function();
    } else {
        return nullptr;
    }
}

void block::append_statement(std::shared_ptr<statement> stmt) {
    _statements.push_back(stmt);
    set_this_as_parent_to(stmt);
}

block::iterator block::insert_statement(block::const_iterator pos, std::shared_ptr<statement> stmt) {
    auto it = _statements.insert(pos, stmt);
    set_this_as_parent_to(stmt);
    return it;
}

std::shared_ptr<variable_definition> block::do_create_variable(const std::string &name, bool is_static, bool is_thread_local) {
    if (is_static || is_thread_local) {
        auto var = global_variable_definition::make_shared(shared_as<block>(), name);
        if (is_thread_local) var->set_thread_local(true);
        return var;
    } else {
        return std::shared_ptr<variable_definition>(variable_statement::make_shared(shared_as<block>(), name));
    }
}

void block::on_variable_defined(std::shared_ptr<variable_definition> var) {
    if (auto stmt = std::dynamic_pointer_cast<variable_statement>(var)) {
        // Only save variable_statement in list of statements, static variables are not referenced here
        _statements.push_back(stmt);
    }
}

lex::opt_any_lexeme statement::get_first_lexeme() const {
    if (_ast_node) {
        return _ast_node->get_first_lexeme();
    }
    return std::nullopt;
}

lex::opt_any_lexeme statement::get_last_lexeme() const {
    if (_ast_node) {
        return _ast_node->get_last_lexeme();
    }
    return std::nullopt;
}

lex::opt_any_lexeme statement::get_interest_lexeme() const {
    if (_ast_node) {
        return _ast_node->get_interest_lexeme();
    }
    return std::nullopt;
}

lex::opt_any_lexeme return_statement::get_first_lexeme() const {
    if (auto lex = statement::get_first_lexeme()) return lex;
    if (_expression) return _expression->get_first_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme return_statement::get_last_lexeme() const {
    if (auto lex = statement::get_last_lexeme()) return lex;
    if (_expression) return _expression->get_last_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme return_statement::get_interest_lexeme() const {
    if (auto lex = statement::get_interest_lexeme()) return lex;
    if (_expression) return _expression->get_interest_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme if_else_statement::get_first_lexeme() const {
    if (auto lex = statement::get_first_lexeme()) return lex;
    if (_test_expr) return _test_expr->get_first_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme if_else_statement::get_last_lexeme() const {
    if (auto lex = statement::get_last_lexeme()) return lex;
    if (_else_stmt) return _else_stmt->get_last_lexeme();
    if (_then_stmt) return _then_stmt->get_last_lexeme();
    if (_test_expr) return _test_expr->get_last_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme if_else_statement::get_interest_lexeme() const {
    if (auto lex = statement::get_interest_lexeme()) return lex;
    if (_test_expr) return _test_expr->get_interest_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme while_statement::get_first_lexeme() const {
    if (auto lex = statement::get_first_lexeme()) return lex;
    if (_test_expr) return _test_expr->get_first_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme while_statement::get_last_lexeme() const {
    if (auto lex = statement::get_last_lexeme()) return lex;
    if (_nested_stmt) return _nested_stmt->get_last_lexeme();
    if (_test_expr) return _test_expr->get_last_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme while_statement::get_interest_lexeme() const {
    if (auto lex = statement::get_interest_lexeme()) return lex;
    if (_test_expr) return _test_expr->get_interest_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme for_statement::get_first_lexeme() const {
    if (auto lex = statement::get_first_lexeme()) return lex;
    if (_decl_stmt) return _decl_stmt->get_first_lexeme();
    if (_test_expr) return _test_expr->get_first_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme for_statement::get_last_lexeme() const {
    if (auto lex = statement::get_last_lexeme()) return lex;
    if (_nested_stmt) return _nested_stmt->get_last_lexeme();
    if (_step_expr) return _step_expr->get_last_lexeme();
    if (_test_expr) return _test_expr->get_last_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme for_statement::get_interest_lexeme() const {
    if (auto lex = statement::get_interest_lexeme()) return lex;
    if (_test_expr) return _test_expr->get_interest_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme foreach_statement::get_first_lexeme() const {
    if (auto lex = statement::get_first_lexeme()) return lex;
    if (_source_expr) return _source_expr->get_first_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme foreach_statement::get_last_lexeme() const {
    if (auto lex = statement::get_last_lexeme()) return lex;
    if (_nested_stmt) return _nested_stmt->get_last_lexeme();
    if (_source_expr) return _source_expr->get_last_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme foreach_statement::get_interest_lexeme() const {
    if (auto lex = statement::get_interest_lexeme()) return lex;
    if (_source_expr) return _source_expr->get_interest_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme expression_statement::get_first_lexeme() const {
    if (auto lex = statement::get_first_lexeme()) return lex;
    if (_expression) return _expression->get_first_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme expression_statement::get_last_lexeme() const {
    if (auto lex = statement::get_last_lexeme()) return lex;
    if (_expression) return _expression->get_last_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme expression_statement::get_interest_lexeme() const {
    if (auto lex = statement::get_interest_lexeme()) return lex;
    if (_expression) return _expression->get_interest_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme variable_statement::get_first_lexeme() const {
    if (auto lex = statement::get_first_lexeme()) return lex;
    if (_init_expr) return _init_expr->get_first_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme variable_statement::get_last_lexeme() const {
    if (auto lex = statement::get_last_lexeme()) return lex;
    if (_init_expr) return _init_expr->get_last_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme variable_statement::get_interest_lexeme() const {
    if (auto lex = statement::get_interest_lexeme()) return lex;
    if (_init_expr) return _init_expr->get_interest_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme throw_statement::get_first_lexeme() const {
    if (auto lex = statement::get_first_lexeme()) return lex;
    if (_expression) return _expression->get_first_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme throw_statement::get_last_lexeme() const {
    if (auto lex = statement::get_last_lexeme()) return lex;
    if (_expression) return _expression->get_last_lexeme();
    return std::nullopt;
}

lex::opt_any_lexeme throw_statement::get_interest_lexeme() const {
    if (auto lex = statement::get_interest_lexeme()) return lex;
    if (_expression) return _expression->get_interest_lexeme();
    return std::nullopt;
}



} // namespace k::model
