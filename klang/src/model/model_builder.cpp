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
// Note: Last model_builder log number: 0x2002D
//

#include "model_builder.hpp"
#include "documentation.hpp"
#include "operators.hpp"

#include "../common/common.hpp"
#include "../common/operator_names.hpp"
#include "../gen/resolvers_constexpr.hpp"
#include <functional>
#include <random>
#include <sstream>
#include <iomanip>
#include "../errors.hpp"
#include "integer_literals.hpp"

namespace k::model {

    namespace {
        bool has_doc(const std::optional<parse::ast::documentation>& doc) {
            return doc.has_value() && !doc->empty();
        }

        void add_annotations(annotation_holder& holder, const parse::ast::annotation_def_list& annotations) {
            for (const auto& ast_ann : annotations) {
                if (!ast_ann || !ast_ann->name) continue;
                std::string raw_name;
                for (size_t i = 0; i < ast_ann->name->names.size(); ++i) {
                    if (i > 0) raw_name += "::";
                    raw_name += std::string{ast_ann->name->names[i].content};
                }
                holder.add_annotation(annotation_instance{std::move(raw_name), ast_ann});
            }
        }

        void capture_constraint_sources(tpl_info& info, const element& declaration,
                                        bool provenance_unknown) {
            // Parameter descriptors are built before this declaration's scope is
            // pushed. Capture a plain earlier same-list binder explicitly; more
            // complicated references and enclosing templates remain conservative.
            bool enclosing_template = false;
            for (auto owner = declaration.parent<element>(); owner;
                 owner = owner->parent<element>()) {
                if (auto fn = std::dynamic_pointer_cast<const function>(owner))
                    enclosing_template |= fn->get_tpl_info() != nullptr;
                else if (auto agg = std::dynamic_pointer_cast<const aggregate>(owner))
                    enclosing_template |= agg->get_tpl_info() != nullptr;
                else if (auto un = std::dynamic_pointer_cast<const union_type_def>(owner))
                    enclosing_template |= un->get_tpl_info() != nullptr;
                else if (auto alias = std::dynamic_pointer_cast<const alias_definition>(owner))
                    enclosing_template |= alias->get_tpl_info() != nullptr;
            }
            std::unordered_set<std::string> earlier_names;
            for (size_t index = 0; index < info.params.size(); ++index) {
                auto& param = info.params[index];
                if (param.constraint_type) {
                    auto plain = std::dynamic_pointer_cast<unresolved_type>(param.constraint_type);
                    if (!provenance_unknown && !enclosing_template && !info.is_generic
                        && (dynamic_cast<const function*>(&declaration)
                            || dynamic_cast<const aggregate*>(&declaration))
                        && info.binder_scope && plain && !plain->has_template_args()
                        && !plain->has_model_template_args()) {
                        const auto& id = plain->type_id();
                        if (!id.has_root_prefix() && id.size() == 1
                            && earlier_names.contains(id.front())) {
                            size_t binder = info.params.size();
                            size_t occurrences = 0;
                            for (size_t j = 0; j < info.params.size(); ++j) {
                                if (info.params[j].name != id.front()) continue;
                                ++occurrences;
                                if (j < index && info.params[j].is_type_param()
                                    && !info.params[j].is_pack) binder = j;
                            }
                            if (occurrences == 1 && binder < index) {
                                plain->set_template_param_placeholder();
                                auto retained = unresolved_type::make_source_binder(
                                    id, {info.binder_scope, binder});
                                param.constraint_source_type = generic_source_type::capture(retained, {});
                                if (param.is_type_param()) earlier_names.insert(param.name);
                                continue;
                            }
                        }
                    }
                    std::function<bool(const std::shared_ptr<type>&)> may_reference_earlier;
                    may_reference_earlier = [&](const std::shared_ptr<type>& t) {
                        if (!t || earlier_names.empty()) return false;
                        if (auto unres = std::dynamic_pointer_cast<unresolved_type>(t)) {
                            const auto& id = unres->type_id();
                            if (!id.has_root_prefix() && id.size() == 1
                                && earlier_names.contains(id.front())) return true;
                            for (const auto& arg : unres->get_model_template_args())
                                if (may_reference_earlier(arg)) return true;
                            for (const auto& arg : unres->get_ast_template_args()) {
                                if (!arg || !arg->is_type() || !arg->type_arg) continue;
                                auto model = unresolved_type::substitute_ast_type_spec(
                                    arg->type_arg.get(), {}, unres->get_definition_namespace());
                                if (model ? may_reference_earlier(model)
                                          : !dynamic_cast<const parse::ast::keyword_type_specifier*>(
                                                arg->type_arg.get())) return true;
                            }
                            return false;
                        }
                        if (auto callable = std::dynamic_pointer_cast<unresolved_callable_type>(t)) {
                            if (may_reference_earlier(callable->get_return_type())) return true;
                            for (const auto& p : callable->parameter_types())
                                if (may_reference_earlier(p)) return true;
                            for (const auto& th : callable->get_throws())
                                if (may_reference_earlier(th)) return true;
                        }
                        return may_reference_earlier(t->get_subtype());
                    };
                    const bool uncertain = provenance_unknown
                        || may_reference_earlier(param.constraint_type);
                    param.constraint_source_type = uncertain
                        ? generic_source_type::capture_unknown(param.constraint_type)
                        : generic_source_type::capture_enclosing(param.constraint_type, declaration);
                }
                if (param.is_type_param()) earlier_names.insert(param.name);
            }
        }

        unsigned long long lambda_synth_counter = 0;
    } // anonymous namespace

    static std::string gen_random_unsigned_id() {
        std::random_device rd;
        std::mt19937 gen(rd());
        std::uniform_int_distribution<uint16_t> dis(0, 0xFFFF);
        std::ostringstream oss;
        oss << std::hex << std::setw(4) << std::setfill('0') << dis(gen);
        return oss.str();
    }

    std::shared_ptr<expression> model_builder::build_imported_expression(k::log::logger& logger,
        std::shared_ptr<k::model::context> context, k::parse::ast::expression& src,
        k::model::unit& unit, const std::shared_ptr<parameter>& parameter,
        const std::shared_ptr<ns>& declaration_scope) {
        model_builder visitor(logger, context, unit);
        visitor._building_imported_declarations = true;
        visitor._imported_definition_namespace = declaration_scope;
        stack<func_context> push(visitor._contexts, parameter->get_function());
        src.visit(visitor);
        return visitor._expr;
    }

    void model_builder::visit(k::log::logger& logger, std::shared_ptr<k::model::context> context, k::parse::ast::unit& src, k::model::unit& unit) {
        model_builder visitor(logger, context, unit);
        visitor.visit_unit(src);
    }

    void model_builder::visit_member(k::log::logger& logger, std::shared_ptr<k::model::context> context,
                                      k::parse::ast::function_decl& src, k::model::unit& unit,
                                      std::shared_ptr<aggregate> host, visibility vis,
                                      const std::shared_ptr<ns>& definition_namespace) {
        model_builder visitor(logger, context, unit);
        visitor._building_imported_declarations = static_cast<bool>(definition_namespace);
        visitor._imported_definition_namespace = definition_namespace;
        // A detached member recipe is not entered through its enclosing binder scopes.
        visitor._constraint_source_provenance_unknown = true;
        stack<struct_context> push(visitor._contexts, std::move(host), vis);
        visitor.visit_function_decl(src);
    }

    void model_builder::visit_member(k::log::logger& logger, std::shared_ptr<k::model::context> context,
                                      k::parse::ast::aggregate_decl& src, k::model::unit& unit,
                                      std::shared_ptr<aggregate> host, visibility vis,
                                      const std::shared_ptr<ns>& definition_namespace) {
        model_builder visitor(logger, context, unit);
        visitor._building_imported_declarations = static_cast<bool>(definition_namespace);
        visitor._imported_definition_namespace = definition_namespace;
        visitor._constraint_source_provenance_unknown = true;
        stack<struct_context> push(visitor._contexts, std::move(host), vis);
        visitor.visit_aggregate_decl(src);
    }

    void model_builder::visit_imported_declarations(k::log::logger& logger,
        std::shared_ptr<k::model::context> context, k::parse::ast::unit& src,
        k::model::unit& unit, const std::shared_ptr<ns>& declaration_scope) {
        model_builder visitor(logger, context, unit);
        visitor._building_imported_declarations = true;
        visitor._imported_definition_namespace = declaration_scope;
        stack<ns_context> push(visitor._contexts, declaration_scope);
        for (auto& decl : src.declarations) {
            visitor._current_ast_decl = decl;
            decl->visit(visitor);
            visitor._current_ast_decl.reset();
        }
    }

    std::shared_ptr<type> model_builder::from_type_specifier(const parse::ast::type_specifier& spec) {
        auto result = _context->from_type_specifier(spec);
        if (!_building_imported_declarations) return result;
        auto scope = _imported_definition_namespace;
        if (!scope) {
            auto current = current_context_content<element>();
            while (current) {
                if (auto namespace_scope = std::dynamic_pointer_cast<ns>(current)) {
                    scope = std::move(namespace_scope);
                    break;
                }
                current = current->parent<element>();
            }
        }
        set_type_definition_namespace(result, scope);
        return result;
    }

    void model_builder::visit_unit(parse::ast::unit &unit) {
        trace("[model_builder::visit_unit] begin");
        _unit.set_ast_unit(unit.shared_as<parse::ast::unit>());
        // Push root ns context
        stack<ns_context> push(_contexts, _unit.get_root_namespace());

        // Visit module name and imports via default visitor
        if (unit.module_name) {
            unit.module_name->visit(*this);
        }
        for (auto& imp : unit.imports) {
            imp->visit(*this);
        }
        // Visit declarations (set _current_ast_decl for diamond-inheritance workaround)
        for (auto& decl : unit.declarations) {
            _current_ast_decl = decl;
            decl->visit(*this);
            _current_ast_decl.reset();
        }

        if (_unit.get_unit_name().empty()) {
            // If no module name defined, set a default one
            _unit.set_unit_name(k::name("anon"+gen_random_unsigned_id()));
        }
    }

    void model_builder::visit_module_name(parse::ast::module_name &name) {
        if(name.qname) {
            _unit.set_unit_name(name.qname->to_name());
        }
        add_annotations(_unit, name.annotations);
        if (has_doc(name.doc)) {
            auto unit_ptr = _unit.shared_as<model::unit>();
            if (unit_ptr) {
                unit_ptr->set_documentation(doc::build_typed_doc<doc::unit_doc>(unit_ptr, *name.doc));
            }
        }
    }

    void model_builder::visit_import(parse::ast::import& imp) {
        // Register the import name in the unit (resolved later by kdi_importer)
        if(imp.qname) {
            trace("[model_builder::visit_import] import '{}'", {imp.qname->to_name().to_string()});
            lex::opt_any_lexeme lexeme;
            if (!imp.qname->names.empty()) {
                lexeme = lex::any_lexeme{imp.qname->names.front()};
            }
            _unit.add_import(imp.qname->to_name(), lexeme);
        }
    }

    void model_builder::visit_identified_type_specifier(parse::ast::identified_type_specifier &) {

    }

    void model_builder::visit_parameter_specifier(parse::ast::parameter_spec &) {

    }

    void model_builder::visit_const_type_specifier(parse::ast::const_type_specifier &) {
        // Type resolution is handled by context::from_type_specifier; no model action needed here.
    }

    void model_builder::visit_callable_type_specifier(parse::ast::callable_type_specifier &) {
        // Type resolution is handled by context::from_type_specifier; no model action needed here.
    }

    void model_builder::visit_qualified_identifier(parse::ast::qualified_identifier &) {

    }

    void model_builder::visit_keyword_type_specifier(parse::ast::keyword_type_specifier &) {

    }

    void model_builder::visit_visibility_decl(parse::ast::visibility_decl &visibility) {
        auto scope = current_context<visibility_context>();
        if(!scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_VISIBILITY_BAD_SCOPE), visibility.scope, "Visibility specifier '{}' is only allowed inside a namespace or a structure body, not at the current scope", {std::string{visibility.scope.content}});
        }

        switch(visibility.scope.type) {
            case lex::keyword::PUBLIC:
                scope->visibility = model::PUBLIC;
                break;
            case lex::keyword::PROTECTED:
                scope->visibility = model::PROTECTED;
                break;
            case lex::keyword::PRIVATE:
                scope->visibility = model::PRIVATE;
                break;
            default:
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_VISIBILITY_INVALID_KEYWORD), visibility.scope, "'{}' is not a valid visibility keyword; expected 'public', 'protected' or 'private'", {std::string{visibility.scope.content}});
                break;
        }
    }

    void model_builder::visit_namespace_decl(parse::ast::namespace_decl &ns) {
        auto parent_ns = current_context_content<model::ns>();
        if (!parent_ns) {
            parent_ns = _unit.get_root_namespace();
        }

        std::vector<std::shared_ptr<k::model::ns>> ns_chain;
        if (ns.name && !ns.name->names.empty()) {
            auto curr = parent_ns;
            for (const auto& ident : ns.name->names) {
                curr = curr->get_child_namespace(std::string{ident.content});
                if (_building_imported_declarations)
                    curr->mark_declared_namespace();
                else
                    curr->mark_source_declared_namespace();
                ns_chain.push_back(curr);
            }
        } else {
            ns_chain.push_back(parent_ns);
        }

        auto innermost_ns = ns_chain.back();
        std::string ns_display_name = ns.name ? ns.name->to_name().to_string() : innermost_ns->get_short_name();
        trace("[model_builder::visit_namespace_decl] namespace '{}'", {ns_display_name});
        innermost_ns->set_ast_namespace_decl(ns.shared_as<parse::ast::namespace_decl>());
        if (ns.name && !ns.name->names.empty()) {
            add_annotations(*innermost_ns, ns.annotations);
        }

        if (has_doc(ns.doc) && !innermost_ns->get_documentation()) {
            innermost_ns->set_documentation(doc::build_typed_doc<doc::namespace_doc>(innermost_ns, *ns.doc));
        }

        // Push all namespace contexts in the chain onto the context stack
        for (const auto& n : ns_chain) {
            _contexts.push_back(std::make_shared<ns_context>(n));
        }

        struct contexts_guard {
            std::vector<std::shared_ptr<context>>& contexts;
            size_t count;
            ~contexts_guard() {
                for (size_t i = 0; i < count && !contexts.empty(); ++i) {
                    contexts.pop_back();
                }
            }
        } guard{_contexts, ns_chain.size()};

        // Visit child declarations (set _current_ast_decl for diamond-inheritance workaround)
        for (auto& decl : ns.declarations) {
            _current_ast_decl = decl;
            decl->visit(*this);
            _current_ast_decl.reset();
        }
    }

    void model_builder::visit_using_decl(parse::ast::using_decl &decl) {
        // Build the using_directive descriptor from the AST node
        trace("[model_builder::visit_using_decl] using directive", {});
        model::using_directive dir;

        // Map the optional element-type filter keyword
        if (decl.element_filter.has_value()) {
            switch (decl.element_filter->type) {
                case lex::keyword::NAMESPACE: dir.filter = model::using_directive::filter_t::NAMESPACE; break;
                case lex::keyword::STRUCT:    dir.filter = model::using_directive::filter_t::STRUCT;    break;
                case lex::keyword::INTERFACE: dir.filter = model::using_directive::filter_t::INTERFACE; break;
                case lex::keyword::CLASS:     dir.filter = model::using_directive::filter_t::CLASS;     break;
                default:
                    throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_USING_FILTER_INVALID), decl.element_filter.value(),
                        "'{}' is not a valid filter for a using declaration; expected 'namespace', 'struct', 'interface' or 'class'",
                        {std::string{decl.element_filter->content}});
            }
        }

        // Convert the qualified identifier to a k::name
        if (decl.qname) {
            dir.target_name = decl.qname->to_name();
        }

        // Transfer alias name if present
        if (decl.alias_name.has_value()) {
            dir.alias_name = std::string{decl.alias_name->content};
        }

        // Store the AST node for error reporting
        if (_current_ast_decl) {
            dir.ast_node = _current_ast_decl;
        }

        // Find the current scope and add the directive
        // Try ns (namespace scope)
        if (auto ns_scope = current_context_content<model::ns>()) {
            ns_scope->add_using_directive(std::move(dir));
            return;
        }
        // Try aggregate (struct/class/interface body)
        if (auto agg_scope = current_context_content<model::aggregate>()) {
            agg_scope->add_using_directive(std::move(dir));
            return;
        }
        // Try block (function body or nested block)
        if (auto block_scope = current_context_content<model::block>()) {
            block_scope->add_using_directive(std::move(dir));
            return;
        }
        // Try for_statement
        if (auto for_scope = current_context_content<model::for_statement>()) {
            for_scope->add_using_directive(std::move(dir));
            return;
        }

        throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_USING_BAD_SCOPE), decl.using_kw,
            "Using declaration is not allowed here; it must appear inside a namespace, structure, or block scope");
    }

    void model_builder::visit_alias_decl(parse::ast::alias_decl &decl) {
        const std::string alias_name{decl.name.content};
        trace("[model_builder::visit_alias_decl] {} '{}'",
              {decl.is_strong ? "typedef" : "alias", alias_name});

        auto kind = decl.is_strong ? model::alias_definition::kind_t::STRONG
                                   : model::alias_definition::kind_t::SOFT;

        // Locate the enclosing scope. Namespace and aggregate scopes hold exported
        // aliases; block and for-statement scopes hold block-local ones.
        std::shared_ptr<model::element> parent_elem;
        std::shared_ptr<model::alias_holder> holder;
        bool block_local = false;

        if (auto ns_scope = current_context_content<model::ns>()) {
            parent_elem = ns_scope;
            holder = ns_scope;
        } else if (auto agg_scope = current_context_content<model::aggregate>()) {
            parent_elem = agg_scope;
            holder = agg_scope;
        } else if (auto block_scope = current_context_content<model::block>()) {
            parent_elem = block_scope;
            holder = block_scope;
            block_local = true;
        } else if (auto for_scope = current_context_content<model::for_statement>()) {
            parent_elem = for_scope;
            holder = for_scope;
            block_local = true;
        }

        if (!holder) {
            throw_error(static_cast<unsigned int>(k::diag::alias_diag::ERR_ALIAS_BAD_SCOPE), decl.alias_kw,
                "{} declaration is not allowed here; it must appear inside a namespace, an aggregate or a block",
                {decl.is_strong ? "Typedef" : "Alias"});
        }

        // Reject a duplicate alias name in the very same scope.
        if (holder->get_alias(alias_name)) {
            throw_error(static_cast<unsigned int>(k::diag::alias_diag::ERR_ALIAS_DUPLICATE_NAME), decl.name,
                "'{}' is already declared as an alias in this scope", {alias_name});
        }

        auto alias = model::alias_definition::make_shared(parent_elem, alias_name, kind);
        alias->set_block_local(block_local);
        alias->set_decl_lexeme(decl.alias_kw);
        if (_current_ast_decl) {
            if (auto alias_decl_ptr = std::dynamic_pointer_cast<parse::ast::alias_decl>(_current_ast_decl)) {
                alias->set_ast_alias_decl(alias_decl_ptr);
            }
        }

        // A parameterised alias renames a family of types. Its parameters are
        // recorded here; the target type is then built with the parameter names
        // pushed as placeholders so that 'T' stays unresolved until a use site
        // substitutes it.
        bool tpl_scope_pushed = false;
        if (decl.is_template()) {
            auto ti = std::make_unique<model::tpl_info>();
            for (auto& tp : decl.template_params) {
                if (!tp->is_type_param()) {
                    throw_error(static_cast<unsigned int>(k::diag::alias_diag::ERR_ALIAS_TEMPLATE_VALUE_PARAM), tp->name,
                        "Value template parameter '{}' is not allowed in a parameterised {}: "
                        "an alias renames a type and takes type parameters only",
                        {std::string{tp->name.content}, decl.is_strong ? "typedef" : "alias"});
                }
                if (tp->is_pack) {
                    throw_error(static_cast<unsigned int>(k::diag::alias_diag::ERR_ALIAS_TEMPLATE_PACK_PARAM), tp->name,
                        "Parameter pack '{}' is not supported in a parameterised {}",
                        {std::string{tp->name.content}, decl.is_strong ? "typedef" : "alias"});
                }
                model::template_param_descriptor desc;
                desc.name = std::string{tp->name.content};
                if (tp->kind_kw->type == lex::keyword::STRUCT) {
                    desc.kind = model::template_param_kind::STRUCT;
                } else if (tp->kind_kw->type == lex::keyword::CLASS) {
                    desc.kind = model::template_param_kind::CLASS;
                } else if (tp->kind_kw->type == lex::keyword::INTERFACE) {
                    desc.kind = model::template_param_kind::INTERFACE;
                } else {
                    desc.kind = model::template_param_kind::TYPENAME;
                }
                if (tp->constraint_type) {
                    desc.constraint_type = from_type_specifier(*tp->constraint_type);
                }
                if (tp->default_type_spec) {
                    desc.default_type = from_type_specifier(*tp->default_type_spec);
                }
                ti->params.push_back(std::move(desc));
            }
            std::unordered_set<std::string> param_names;
            for (auto& p : ti->params) param_names.insert(p.name);
            ti->source_text = decl.template_source_text;
            capture_constraint_sources(*ti, *alias, _constraint_source_provenance_unknown);
            alias->set_tpl_info(std::move(ti));
            _context->push_template_param_scope(param_names);
            tpl_scope_pushed = true;
        }
        // Note: alias_decl has diamond inheritance (declaration + statement →
        // ast_node), so shared_from_this() is ambiguous, exactly as for
        // using_decl. The alias keyword token is enough for error reporting.

        // Resolve visibility. A block-local alias is necessarily private: it can
        // never be part of the module interface.
        if (auto vctx = current_context<visibility_context>()) {
            if (vctx->visibility != model::DEFAULT) {
                if (block_local) {
                    throw_error(static_cast<unsigned int>(k::diag::alias_diag::ERR_ALIAS_VISIBILITY_IN_BLOCK), decl.alias_kw,
                        "A block-local {} cannot be given an explicit visibility; it is always private",
                        {decl.is_strong ? "typedef" : "alias"});
                }
                alias->set_visibility(vctx->visibility);
            }
        }
        // A specifier written in front of the declaration overrides the enclosing
        // block visibility, exactly as for a function or a variable.
        for (const auto& spec : decl.specifiers) {
            std::optional<model::visibility> vis;
            if      (spec.type == lex::keyword::PUBLIC)    vis = model::PUBLIC;
            else if (spec.type == lex::keyword::PROTECTED) vis = model::PROTECTED;
            else if (spec.type == lex::keyword::PRIVATE)   vis = model::PRIVATE;
            if (!vis) continue;
            if (block_local) {
                throw_error(static_cast<unsigned int>(k::diag::alias_diag::ERR_ALIAS_VISIBILITY_IN_BLOCK), decl.alias_kw,
                    "A block-local {} cannot be given an explicit visibility; it is always private",
                    {decl.is_strong ? "typedef" : "alias"});
            }
            alias->set_visibility(*vis);
        }
        if (block_local) {
            alias->set_visibility(model::PRIVATE);
        }

        // Documentation is attached to the declaration sub-object by the parser
        // (statement-context aliases carry none).
        auto& decl_node = static_cast<parse::ast::declaration&>(decl);
        if (has_doc(decl_node.doc)) {
            alias->set_documentation(doc::build_typed_doc<doc::doc_entity>(alias, *decl_node.doc));
        }

        // Record the aliased entity. A typedef always names a type, which can be
        // built right away from its type specifier (it may still be an unresolved
        // type, resolved later by the aggregate type resolver). A soft alias names
        // a symbol whose kind is only known after symbol resolution.
        if (!decl.type) {
            throw_error(static_cast<unsigned int>(k::diag::alias_diag::ERR_TYPEDEF_TARGET_NOT_A_TYPE), decl.alias_kw,
                "{} '{}' must name {}",
                {decl.is_strong ? "Typedef" : "Alias", alias_name,
                 decl.is_strong ? "a type" : "a type or a symbol"});
        }
        alias->_target_type = from_type_specifier(*decl.type);
        if (tpl_scope_pushed) {
            _context->pop_template_param_scope();
        }
        if (decl.is_strong) {
            alias->_target_kind = model::alias_definition::target_kind_t::TYPE;
        }
        // A parameterised alias always renames a type: its target is resolved by
        // substitution at the use site, never as a plain symbol name.
        if (decl.is_template()) {
            alias->_target_kind = model::alias_definition::target_kind_t::TYPE;
        } else if (decl.qname) {
            alias->set_target_name(decl.qname->to_name());
        } else if (auto ident = std::dynamic_pointer_cast<parse::ast::identified_type_specifier>(decl.type)) {
            alias->set_target_name(ident->name.to_name());
        }

        holder->add_alias(alias);
    }

    void model_builder::visit_friend_decl(parse::ast::friend_decl &decl) {
        // Build the friend_directive descriptor from the AST node
        trace("[model_builder::visit_friend_decl] friend directive", {});
        model::friend_directive dir;

        // Map the optional element-type filter keyword
        if (decl.element_filter.has_value()) {
            switch (decl.element_filter->type) {
                case lex::keyword::STRUCT:    dir.filter = model::friend_directive::filter_t::STRUCT;    break;
                case lex::keyword::INTERFACE: dir.filter = model::friend_directive::filter_t::INTERFACE; break;
                case lex::keyword::CLASS:     dir.filter = model::friend_directive::filter_t::CLASS;     break;
                default:
                    throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ENUM_ENTRY_VALUE_NOT_INT), decl.element_filter.value(),
                        "'{}' is not a valid filter for a friend declaration; expected 'struct', 'interface' or 'class'",
                        {std::string{decl.element_filter->content}});
            }
        }

        // Convert the qualified identifier to a k::name
        if (decl.qname) {
            dir.target_name = decl.qname->to_name();
        }
        dir.ast_node = decl.shared_from_this();

        // Extract raw template argument names for later substitution at instantiation time.
        // For 'friend Foo<T, U>;', raw_template_arg_names will be ["T", "U"].
        // Type parameters (e.g. T) and primitive/user type names are stored as strings.
        // These are resolved to concrete types by template_instantiator::clone_friend_directives().
        dir.has_explicit_template_args = decl.has_explicit_template_args;
        if (decl.has_explicit_template_args) {
            for (const auto& tpl_arg : decl.template_args) {
                if (!tpl_arg) continue;
                if (tpl_arg->is_type()) {
                    const auto& type_spec = tpl_arg->type_arg;
                    if (auto its = std::dynamic_pointer_cast<parse::ast::identified_type_specifier>(type_spec)) {
                        // Simple or qualified name like T, int, MyStruct, k::SomeType
                        dir.raw_template_arg_names.push_back(its->name.to_name().to_string());
                    } else if (auto kts = std::dynamic_pointer_cast<parse::ast::keyword_type_specifier>(type_spec)) {
                        // Primitive keyword like 'int', 'double', etc.
                        dir.raw_template_arg_names.push_back(std::string{kts->keyword.content});
                    }
                    // Other type specifier kinds (pointer, array, etc.) are ignored for now.
                }
                // Value args are not handled for friend template args.
            }
        }

        // Friend declarations are only valid inside aggregate bodies
        if (auto agg_scope = current_context_content<model::aggregate>()) {
            agg_scope->add_friend_directive(std::move(dir));
            return;
        }

        throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ENUM_BAD_SCOPE), decl.friend_kw,
            "Friend declaration is not allowed here; it must appear inside a struct, class or interface body");
    }

    void model_builder::visit_aggregate_decl(parse::ast::aggregate_decl& st) {
        // ── Union handling ──
        // Unions are parsed via the same aggregate_decl AST node but have
        // completely different model semantics, so we dispatch early.
        if (st.is_union()) {
            build_union_from_ast(st);
            return;
        }

        std::shared_ptr<model::aggregate_holder> parent_scope = current_context_content<model::aggregate_holder>();
        if(!parent_scope){
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_STRUCT_BAD_SCOPE), st.kw_aggregate_type, "Structure '{}' cannot be declared here; structures are only allowed at namespace or structure scope", {std::string{st.name.content}});
        }

        // Determine if this is a class (keyword 'class'), interface (keyword 'interface'),
        // annotation (keyword 'annotation'), or a struct (keyword 'struct')
        bool is_class = (st.kw_aggregate_type.type == lex::keyword::CLASS);
        bool is_interface = (st.kw_aggregate_type.type == lex::keyword::INTERFACE);
        bool is_annotation = (st.kw_aggregate_type.type == lex::keyword::ANNOTATION);

        std::shared_ptr<model::aggregate> agg;
        if (is_class) {
            agg = parent_scope->define_class(std::string{st.name.content});
        } else if (is_interface) {
            agg = parent_scope->define_interface(std::string{st.name.content});
        } else if (is_annotation) {
            agg = parent_scope->define_annotation(std::string{st.name.content});
        } else {
            agg = parent_scope->define_structure(std::string{st.name.content});
        }

        {
            const char* kind = is_class ? "class" : is_interface ? "interface" : is_annotation ? "annotation" : "struct";
            debug("[model_builder::visit_aggregate_decl] defined {} '{}'", {kind, std::string{st.name.content}});
        }
        // Detect if declared inside an outer aggregate
        bool is_static_nested = lex::keyword::has(st.specifiers, lex::keyword::STATIC);
        agg->set_static_nested(is_static_nested);
        agg->set_ast_aggregate_decl(st.shared_as<parse::ast::aggregate_decl>());
        if (has_doc(st.doc)) {
            agg->set_documentation(doc::build_typed_doc<doc::aggregate_doc>(agg, *st.doc));
        }

        // Detect if the final specifier is present
        bool is_final = lex::keyword::has(st.specifiers, lex::keyword::FINAL);
        agg->set_final(is_final);

        // Detect if the abstract specifier is present (only valid on classes and interfaces, not structs)
        if (lex::keyword::has(st.specifiers, lex::keyword::ABSTRACT)) {
            if (!is_class && !is_interface) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ABSTRACT_ON_STRUCT), st.kw_aggregate_type,
                    "Specifier 'abstract' is not allowed on struct '{}'; 'abstract' is only valid on classes and interfaces",
                    {std::string{st.name.content}});
            }
            if (is_interface) {
                // 'abstract' is redundant on an interface: interfaces are implicitly abstract
                warn(static_cast<unsigned int>(k::diag::model_diag::WARN_ABSTRACT_REDUNDANT_ON_IFACE), lex::any_lexeme{st.kw_aggregate_type},
                    "Specifier 'abstract' is redundant on interface '{}'; interfaces are implicitly abstract",
                    {std::string{st.name.content}});
            }
            agg->set_abstract(true);
        }

        // Interfaces are always abstract, regardless of whether the specifier was written
        if (is_interface) {
            agg->set_abstract(true);
        }

        // Detect if the const specifier is present
        bool is_const_struct = lex::keyword::has(st.specifiers, lex::keyword::CONST);
        agg->set_const_struct(is_const_struct);

        // Annotation types are always const, regardless of whether the specifier was written
        if (is_annotation) {
            if (is_const_struct) {
                // 'const' is redundant on an annotation: annotations are implicitly const
                warn(static_cast<unsigned int>(k::diag::model_diag::WARN_IFACE_NON_VIRTUAL_FUNC), lex::any_lexeme{st.kw_aggregate_type},
                    "Specifier 'const' is redundant on annotation '{}'; annotations are implicitly const",
                    {std::string{st.name.content}});
            }
            agg->set_const_struct(true);
        }

        // Resolve visibility: per-element specifier takes precedence over group visibility
        model::visibility vis = model::PUBLIC; // default
        if (auto vctx = current_context<visibility_context>()) {
            if (vctx->visibility != model::DEFAULT) {
                vis = vctx->visibility;
            }
        }
        if (lex::keyword::has(st.specifiers, lex::keyword::PUBLIC)) {
            vis = model::PUBLIC;
        } else if (lex::keyword::has(st.specifiers, lex::keyword::PROTECTED)) {
            vis = model::PROTECTED;
        } else if (lex::keyword::has(st.specifiers, lex::keyword::PRIVATE)) {
            vis = model::PRIVATE;
        }
        agg->set_visibility(vis);

        // Register base-class clause entries (raw names, will be resolved later by symbol_resolver)
        for (auto& base_entry : st.bases) {
            // Default inheritance visibility: public for struct, protected for class/interface
            model::visibility base_vis = (is_class || is_interface) ? model::PROTECTED : model::PUBLIC;
            if (base_entry.visibility_kw.has_value()) {
                switch (base_entry.visibility_kw->type) {
                    case lex::keyword::PUBLIC:    base_vis = model::PUBLIC;    break;
                    case lex::keyword::PROTECTED: base_vis = model::PROTECTED; break;
                    case lex::keyword::PRIVATE:
                        // Private inheritance is forbidden for classes and interfaces
                        if (is_class || is_interface) {
                            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_DUPLICATE_DEFINITION), st.kw_aggregate_type,
                                "Class/interface '{}' cannot use private inheritance; private inheritance is not supported in K language; use public or protected inheritance",
                                {std::string{st.name.content}});
                        }
                        base_vis = model::PRIVATE;
                        break;
                    default: break;
                }
            }
            agg->add_base(base_entry.qualified_name, base_vis);
        }

        // Populate annotation instances from the AST annotation list
        for (auto& ast_ann : st.annotations) {
            if (ast_ann && ast_ann->name) {
                // Build the raw qualified name string (e.g. "my::Deprecated")
                std::string raw_name;
                for (size_t i = 0; i < ast_ann->name->names.size(); ++i) {
                    if (i > 0) raw_name += "::";
                    raw_name += std::string{ast_ann->name->names[i].content};
                }
                agg->add_annotation(model::annotation_instance{std::move(raw_name), ast_ann});
            }
        }

        // ── Template declaration handling ──
        // If this aggregate is a template, build the tpl_info descriptor
        // and skip processing of member declarations (they will be processed
        // later when the template is instantiated).
        if (st.is_template()) {
            debug("[model_builder::visit_aggregate_decl] template aggregate '{}'", {std::string{st.name.content}});
            auto ti = std::make_unique<tpl_info>();
            for (auto& tp : st.template_params) {
                template_param_descriptor desc;
                desc.name = std::string{tp->name.content};
                if (tp->is_type_param()) {
                    // Type parameter: kind determined by kind_kw
                    if (tp->kind_kw->type == lex::keyword::TYPENAME) {
                        desc.kind = template_param_kind::TYPENAME;
                    } else if (tp->kind_kw->type == lex::keyword::STRUCT) {
                        desc.kind = template_param_kind::STRUCT;
                    } else if (tp->kind_kw->type == lex::keyword::CLASS) {
                        desc.kind = template_param_kind::CLASS;
                    } else if (tp->kind_kw->type == lex::keyword::INTERFACE) {
                        desc.kind = template_param_kind::INTERFACE;
                    } else {
                        desc.kind = template_param_kind::TYPENAME;
                    }
                    desc.is_pack = tp->is_pack;
                    // Store constraint type if present (e.g. class T : Base)
                    if (tp->constraint_type) {
                        desc.constraint_type = from_type_specifier(*tp->constraint_type);
                    }
                    // Store default type if present (e.g. typename T = int)
                    if (tp->default_type_spec) {
                        desc.default_type = from_type_specifier(*tp->default_type_spec);
                    }
                } else {
                    // Value parameter
                    desc.kind = template_param_kind::VALUE;
                    // Store value type (e.g. N : unsigned int)
                    if (tp->value_type) {
                        desc.value_type = from_type_specifier(*tp->value_type);
                    }
                    // Evaluate default value expression if present.
                    if (tp->default_expr) {
                        desc.default_value_expr = tp->default_expr;
                        auto eval = k::model::gen::evaluate_template_value_arg(
                            tp->default_expr.get(), *agg, _context, desc.value_type, &_unit);
                        if (eval.is_error()) {
                            throw_error(eval.error_code, tp->name, eval.message, eval.message_args);
                        }
                        if (eval.ok()) {
                            desc.default_value = *eval.value;
                        }
                    }
                }
                ti->params.push_back(std::move(desc));
            }
            // Capture the template source text from the AST (for KDI export)
            // Generic aggregates do not store source text — they are synthesised in place.
            ti->source_text = st.template_source_text;
            ti->is_generic = st.is_generic;
            capture_constraint_sources(*ti, *agg, _constraint_source_provenance_unknown);
            agg->set_tpl_info(std::move(ti));
            // Push template parameter names so that create_unresolved() marks them
            // as placeholders — suppresses spurious "cannot resolve type: T" messages.
            std::unordered_set<std::string> param_names;
            for (auto& p : agg->get_tpl_info()->params) {
                param_names.insert(p.name);
            }
            _context->push_template_param_scope(param_names);
            // Continue processing member declarations: they will have unresolved_type
            // for template parameter references (e.g. "T"), which is fine because
            // resolution passes skip template definitions. The populated model members
            // serve as the "recipe" for model-level instantiation.
        }

        // Push aggregate context
        stack<struct_context> push(_contexts, agg);

        // Set initial default visibility for the aggregate context
        if (auto vctx = current_context<visibility_context>()) {
            vctx->visibility = model::DEFAULT;
        }

        // Visit child declarations (set _current_ast_decl for diamond-inheritance workaround)
        for (auto& decl : st.declarations) {
            _current_ast_decl = decl;
            decl->visit(*this);
            _current_ast_decl.reset();
        }

        // Pop template parameter scope if this was a template aggregate
        if (st.is_template()) {
            _context->pop_template_param_scope();
        }
    }

    void model_builder::build_union_from_ast(parse::ast::aggregate_decl& st) {
        trace("[model_builder::build_union_from_ast] union '{}'", {std::string{st.name.content}});

        // Determine parent scope (must be a union_holder — ns or aggregate)
        std::shared_ptr<model::union_holder> parent_scope = current_context_content<model::union_holder>();
        if (!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_STRUCT_BAD_SCOPE), st.kw_aggregate_type,
                "Union '{}' cannot be declared here; unions are only allowed at namespace or aggregate scope",
                {std::string{st.name.content}});
        }

        // Template unions: build tpl_info and attach to the union_type_def
        bool is_template_union = st.is_template();

        // Validate union inheritance clause
        if (!st.bases.empty() && is_template_union) {
            throw_error(static_cast<unsigned int>(k::diag::union_diag::ERR_UNION_TEMPLATE_INHERITANCE_NOT_SUPPORTED),
                st.kw_aggregate_type,
                "Template union '{}' cannot have a base union; union inheritance is not supported for templates",
                {std::string{st.name.content}});
        }
        if (st.bases.size() > 1) {
            throw_error(static_cast<unsigned int>(k::diag::union_diag::ERR_UNION_MULTIPLE_INHERITANCE),
                st.kw_aggregate_type,
                "Union '{}' cannot inherit from more than one parent union",
                {std::string{st.name.content}});
        }

        auto un = parent_scope->define_union(std::string{st.name.content});
        un->set_ast_aggregate_decl(st.shared_as<parse::ast::aggregate_decl>());
        if (has_doc(st.doc)) {
            un->set_documentation(doc::build_typed_doc<doc::union_doc>(un, *st.doc));
        }

        // Store raw base union name for resolution in the symbol resolver
        if (st.bases.size() == 1) {
            un->set_base_union_raw_name(st.bases[0].qualified_name);
        }

        // Resolve visibility
        model::visibility vis = model::PUBLIC;
        if (auto vctx = current_context<visibility_context>()) {
            if (vctx->visibility != model::DEFAULT) {
                vis = vctx->visibility;
            }
        }
        if (lex::keyword::has(st.specifiers, lex::keyword::PUBLIC)) {
            vis = model::PUBLIC;
        } else if (lex::keyword::has(st.specifiers, lex::keyword::PROTECTED)) {
            vis = model::PROTECTED;
        } else if (lex::keyword::has(st.specifiers, lex::keyword::PRIVATE)) {
            vis = model::PRIVATE;
        }
        un->set_visibility(vis);

        // If this is a template union, build tpl_info and push param scope
        if (is_template_union) {
            auto ti = std::make_unique<tpl_info>();
            for (auto& tp : st.template_params) {
                template_param_descriptor desc;
                desc.name = std::string{tp->name.content};
                if (tp->is_type_param()) {
                    if (tp->kind_kw->type == lex::keyword::TYPENAME) {
                        desc.kind = template_param_kind::TYPENAME;
                    } else if (tp->kind_kw->type == lex::keyword::STRUCT) {
                        desc.kind = template_param_kind::STRUCT;
                    } else if (tp->kind_kw->type == lex::keyword::CLASS) {
                        desc.kind = template_param_kind::CLASS;
                    } else if (tp->kind_kw->type == lex::keyword::INTERFACE) {
                        desc.kind = template_param_kind::INTERFACE;
                    } else {
                        desc.kind = template_param_kind::TYPENAME;
                    }
                    desc.is_pack = tp->is_pack;
                    if (tp->constraint_type) {
                        desc.constraint_type = from_type_specifier(*tp->constraint_type);
                    }
                    if (tp->default_type_spec) {
                        desc.default_type = from_type_specifier(*tp->default_type_spec);
                    }
                } else {
                    desc.kind = template_param_kind::VALUE;
                    if (tp->value_type) {
                        desc.value_type = from_type_specifier(*tp->value_type);
                    }
                    if (tp->default_expr) {
                        desc.default_value_expr = tp->default_expr;
                        auto eval = k::model::gen::evaluate_template_value_arg(
                            tp->default_expr.get(), *un, _context, desc.value_type, &_unit);
                        if (eval.is_error()) {
                            throw_error(eval.error_code, tp->name, eval.message, eval.message_args);
                        }
                        if (eval.ok()) {
                            desc.default_value = *eval.value;
                        }
                    }
                }
                ti->params.push_back(std::move(desc));
            }
            ti->source_text = st.template_source_text;
            ti->is_generic = st.is_generic;
            capture_constraint_sources(*ti, *un, _constraint_source_provenance_unknown);
            un->set_tpl_info(std::move(ti));

            // Push template parameter names so from_type_specifier marks them as placeholders
            std::unordered_set<std::string> param_names;
            for (auto& p : un->get_tpl_info()->params) {
                param_names.insert(p.name);
            }
            _context->push_template_param_scope(param_names);
        }

        // Process member declarations — they must all be variable_decl (alternatives)
        for (auto& decl : st.declarations) {
            auto var_decl = std::dynamic_pointer_cast<parse::ast::variable_decl>(decl);
            if (!var_decl) {
                throw_error(static_cast<unsigned int>(k::diag::union_diag::ERR_UNION_INVALID_MEMBER), st.kw_aggregate_type,
                    "Union '{}' can only contain variable (alternative) declarations; functions and nested types are not allowed",
                    {std::string{st.name.content}});
            }

            // Check for drain addresser ('#') — forbidden on union alternatives
            auto alt_type = from_type_specifier(*var_decl->type);
            if (alt_type && type::is_drain(alt_type)) {
                throw_error(static_cast<unsigned int>(k::diag::union_diag::ERR_UNION_DRAIN_ADDRESSER),
                    var_decl->name,
                    "Drain addresser '#' is not allowed on union alternatives (alternative '{}' in union '{}')",
                    {std::string{var_decl->name.content}, std::string{st.name.content}});
            }

            bool is_const = lex::keyword::has(var_decl->specifiers, lex::keyword::CONST);
            std::string alt_name = std::string{var_decl->name.content};

            // Get raw type name from the type specifier for later resolution
            std::string raw_type_name = alt_type ? alt_type->to_string() : "";

            un->add_alternative(alt_name, raw_type_name, is_const);

            // Store the resolved type reference on the alternative for later resolution
            auto& alt = un->alternatives_mutable().back();
            alt.resolved_type = alt_type;
        }

        debug("[model_builder::build_union_from_ast] defined union '{}' with {} alternatives",
            {std::string{st.name.content}, std::to_string(un->alternative_count())});

        // Pop template param scope if we pushed one
        if (is_template_union) {
            _context->pop_template_param_scope();
        }
    }

    void model_builder::visit_enum_decl(parse::ast::enum_decl &decl) {
        trace("[model_builder::visit_enum_decl] enum '{}'", {std::string{decl.name.content}});
        // Determine parent scope (must be an enum_holder — ns or aggregate)
        std::shared_ptr<model::enum_holder> parent_scope = current_context_content<model::enum_holder>();
        if (!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ENUM_BAD_SCOPE), decl.name, "Enum '{}' cannot be declared here", {std::string{decl.name.content}});
        }

        auto en = parent_scope->define_enum(std::string{decl.name.content});
        en->set_ast_enum_decl(decl.shared_as<parse::ast::enum_decl>());
        if (has_doc(decl.doc)) {
            en->set_documentation(doc::build_typed_doc<doc::enum_doc>(en, *decl.doc));
        }

        // Per-element visibility overrides the enclosing visibility group.
        model::visibility vis = model::PUBLIC;
        if (auto vctx = current_context<visibility_context>()) {
            if (vctx->visibility != model::DEFAULT) {
                vis = vctx->visibility;
            }
        }
        if (lex::keyword::has(decl.specifiers, lex::keyword::PUBLIC)) {
            vis = model::PUBLIC;
        } else if (lex::keyword::has(decl.specifiers, lex::keyword::PROTECTED)) {
            vis = model::PROTECTED;
        } else if (lex::keyword::has(decl.specifiers, lex::keyword::PRIVATE)) {
            vis = model::PRIVATE;
        }
        en->set_visibility(vis);

        // Store base enum name if present (resolution deferred to symbol_resolver)
        if (decl.base_name.has_value()) {
            en->set_base_name(*decl.base_name);
        }

        // If 'enum X : <primitive>' names a primitive keyword type (e.g. 'byte', 'long')
        // rather than a base enum or object type, it is the explicit underlying type
        // (grammar.ebnf, EnumDecl disambiguation). Primitive keyword types resolve
        // immediately (no forward-reference concern), so this can be done eagerly here.
        if (decl.explicit_underlying_type) {
            if (auto kts = std::dynamic_pointer_cast<parse::ast::keyword_type_specifier>(decl.explicit_underlying_type)) {
                auto resolved = from_type_specifier(*kts);
                if (auto prim = std::dynamic_pointer_cast<model::primitive_type>(resolved)) {
                    en->set_explicit_underlying_type(prim);
                }
            }
        }

        // Collect raw entries from AST — validation and value resolution are
        // performed later by the symbol_resolver (so that forward-declared or
        // yet-to-be-visited base enums are available).
        bool has_explicit_default = false;
        for (auto& ast_entry : decl.entries) {
            enum_raw_entry_def re;
            re.name = std::string{ast_entry->name.content};
            re.is_default = ast_entry->is_default;
            re.has_paren_init = ast_entry->has_paren_initializer();
            re.ast_entry = ast_entry;

            if (re.is_default) {
                if (has_explicit_default) {
                    throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ENUM_DUPLICATE_DEFAULT), ast_entry->name, "Enum '{}': only one entry may be marked 'default'", {std::string{decl.name.content}});
                }
                has_explicit_default = true;
            }

            if (ast_entry->literal_value.has_value()) {
                auto& lit = *ast_entry->literal_value;
                if (lit.index() == lex::any_literal_type_index::INTEGER) {
                    auto& int_lit = lit.get<lex::integer>();
                    re.explicit_value = integer_literal_to_i64(int_lit);
                } else {
                    throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ENUM_ENTRY_VALUE_NOT_INT), ast_entry->name, "Enum entry '{}' value must be an integer literal", {re.name});
                }
            } else if (ast_entry->ref_value.has_value()) {
                re.ref_name = std::string{ast_entry->ref_value->content};
            }

            // Capture brace-initializer for object-backed typed enum entries
            if (ast_entry->brace_init) {
                re.brace_init = ast_entry->brace_init;
            }

            // Capture constructor-style args for object-backed typed enum entries
            if (!ast_entry->ctor_args.empty()) {
                for (auto& arg_ast : ast_entry->ctor_args) {
                    _expr.reset();
                    arg_ast->visit(*this);
                    re.ctor_args.push_back(_expr);
                }
                _expr.reset();
            }

            en->add_raw_entry(re);
        }

        // Full resolution (entry values, underlying type, enum_type creation)
        // is performed by symbol_resolver::visit_enumeration().
    }

    void model_builder::visit_variable_decl(parse::ast::variable_decl &decl) {
        std::shared_ptr<model::variable_holder> parent_scope = current_context_content<model::variable_holder>();
        if(!parent_scope){
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_VAR_BAD_SCOPE), decl.name, "Variable '{}' cannot be declared here; variable declarations are not allowed in the current context", {std::string{decl.name.content}});
        }

        bool is_static = lex::keyword::has(decl.specifiers, lex::keyword::STATIC);
        bool is_thread_local = lex::keyword::has(decl.specifiers, lex::keyword::THREADLOCAL);
        bool is_const  = lex::keyword::has(decl.specifiers, lex::keyword::CONST);

        if (is_static && is_thread_local) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_THREADLOCAL_AND_STATIC), decl.name,
                "Variable '{}' cannot be declared both 'threadlocal' and 'static'; thread-local storage already has thread-static duration",
                {std::string{decl.name.content}});
        }

        if (is_thread_local) {
            if (auto iface = current_context_content<model::interface>()) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_THREADLOCAL_BAD_SCOPE), decl.name,
                    "Interface '{}' cannot declare variables, including 'threadlocal'",
                    {iface->get_short_name()});
            }
        }

        std::shared_ptr<model::variable_definition> var = parent_scope->append_variable(std::string{decl.name.content}, is_static, is_thread_local);
        debug("[model_builder::visit_variable_decl] defined variable '{}'", {std::string{decl.name.content}});
        std::shared_ptr<parse::ast::variable_decl> var_decl_doc_source =
            std::dynamic_pointer_cast<parse::ast::variable_decl>(_current_ast_decl);
        std::shared_ptr<parse::ast::declaration> var_decl_as_decl =
            std::dynamic_pointer_cast<parse::ast::declaration>(var_decl_doc_source);
        if (var_decl_as_decl && has_doc(var_decl_as_decl->doc)) {
            if (auto elem = std::dynamic_pointer_cast<model::element>(var)) {
                elem->set_documentation(doc::build_typed_doc<doc::variable_doc>(elem, *var_decl_as_decl->doc));
            }
        }
        // Store the AST node on the variable for source location reporting in diagnostics.
        if (_current_ast_decl) {
            if (auto var_decl_ptr = std::dynamic_pointer_cast<parse::ast::variable_decl>(_current_ast_decl)) {
                if (auto var_stmt = std::dynamic_pointer_cast<model::variable_statement>(var)) {
                    var_stmt->set_ast_variable_decl(var_decl_ptr);
                } else if (auto mv = std::dynamic_pointer_cast<model::member_variable_definition>(var)) {
                    mv->set_ast_variable_decl(var_decl_ptr);
                } else if (auto gv = std::dynamic_pointer_cast<model::global_variable_definition>(var)) {
                    gv->set_ast_variable_decl(var_decl_ptr);
                }
            }
        }
        auto var_type = from_type_specifier(*decl.type);
        // Normalize: if the type itself is const-qualified (e.g. "var : const T"),
        // strip the const from the type and promote it to the is_const flag.
        // This makes "const var : T", "var : const T", and "const var : const T" semantically identical.
        if (type::is_const(var_type)) {
            var_type = type::remove_const(var_type);
            is_const = true;
        }
        var->set_type(var_type);
        var->set_const(is_const);
        var->set_thread_local(is_thread_local);

        // Populate annotation instances from the AST annotation list
        for (auto& ast_ann : decl.annotations) {
            if (ast_ann && ast_ann->name) {
                std::string raw_name;
                for (size_t i = 0; i < ast_ann->name->names.size(); ++i) {
                    if (i > 0) raw_name += "::";
                    raw_name += std::string{ast_ann->name->names[i].content};
                }
                var->add_annotation(model::annotation_instance{std::move(raw_name), ast_ann});
            }
        }

        // Resolve visibility for namespace/struct-level variables (global or member)
        // Local variables (inside functions/blocks) do not have visibility.
        if (auto vctx = current_context<visibility_context>()) {
            // Default visibility depends on context:
            // - For class member variables: PROTECTED by default
            // - For struct member variables: PUBLIC by default
            // - For namespace variables: PUBLIC by default
            model::visibility vis = model::PUBLIC; // default for ns/struct
            if (vctx->visibility != model::DEFAULT) {
                vis = vctx->visibility;
            } else {
                // Check if we are inside a class (PROTECTED default) vs struct (PUBLIC default)
                if (auto owner_agg = current_context_content<model::aggregate>()) {
                    if (owner_agg->is_class()) {
                        vis = model::PROTECTED;
                    }
                }
            }
            // Per-element specifier overrides group visibility
            if (lex::keyword::has(decl.specifiers, lex::keyword::PUBLIC)) {
                vis = model::PUBLIC;
            } else if (lex::keyword::has(decl.specifiers, lex::keyword::PROTECTED)) {
                vis = model::PROTECTED;
            } else if (lex::keyword::has(decl.specifiers, lex::keyword::PRIVATE)) {
                vis = model::PRIVATE;
            }
            if (auto gv = std::dynamic_pointer_cast<model::global_variable_definition>(var)) {
                gv->set_visibility(vis);
            } else if (auto mv = std::dynamic_pointer_cast<model::member_variable_definition>(var)) {
                mv->set_visibility(vis);
            }
        }

        // Static and threadlocal local variables (declared inside a block) get PRIVATE visibility:
        // they are not accessible from outside their enclosing function.
        if (is_static || is_thread_local) {
            if (auto gv = std::dynamic_pointer_cast<model::global_variable_definition>(var)) {
                if (std::dynamic_pointer_cast<model::block>(parent_scope)) {
                    gv->set_visibility(model::PRIVATE);
                }
            }
        }

        if (decl.is_uniform_array_init) {
            // ── Uniform array init: var : T(args)[N]; ──

            // Build model expression for array size
            std::shared_ptr<model::expression> size_expr;
            if (decl.uniform_array_size) {
                _expr.reset();
                decl.uniform_array_size->visit(*this);
                size_expr = _expr;
                _expr.reset();
            }

            // Try to evaluate the array size as a compile-time constant
            size_t arr_size = 0;
            if (size_expr) {
                if (auto val = std::dynamic_pointer_cast<model::value_expression>(size_expr)) {
                    if (val->is_literal()
                        && std::holds_alternative<lex::integer>(val->any_literal())) {
                        arr_size = integer_literal_array_size(val->any_literal().get<lex::integer>());
                    }
                }
            }

            // If we got a compile-time size, create a sized array type
            if (arr_size > 0) {
                // The type specifier gives us the element type; build sized_array_type
                auto elem_type = var_type;
                // Unwrap reference if present (e.g. T[] gives ref<array<T>>)
                if (type::is_reference(elem_type)) {
                    auto ref = std::dynamic_pointer_cast<reference_type>(elem_type);
                    elem_type = ref->get_subtype();
                }
                // If it's already an unsized array, extract element type
                if (type::is_array(elem_type) && !type::is_sized_array(elem_type)) {
                    auto arr = std::dynamic_pointer_cast<array_type>(elem_type);
                    elem_type = arr->get_subtype();
                }
                auto sized = elem_type->get_array(arr_size);
                var->set_type(sized);
                var_type = sized;
            }

            // Build model ctor arg expressions
            std::vector<std::shared_ptr<model::expression>> ctor_args;
            for (auto& arg : decl.uniform_ctor_args) {
                _expr.reset();
                arg->visit(*this);
                ctor_args.push_back(_expr);
                _expr.reset();
            }

            var->set_init_expr(model::array_init_expression::make_uniform_shared(var, ctor_args, arr_size));
        } else if(decl.init) {
            std::vector<std::shared_ptr<model::expression>> args;
            if (decl.is_brace_init) {
                // Brace initializer list: { expr, expr, ... } or designated { .x = expr, ... }
                auto brace_list = std::dynamic_pointer_cast<parse::ast::brace_init_list>(decl.init);
                if (!brace_list) {
                    throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_USING_FILTER_INVALID), decl.name, "Internal error: brace init flag set but init is not a brace_init_list");
                }

                if (brace_list->is_designated) {
                    // Designated struct initializer: { .member = expr, .member(args) }
                    // Build model member init entries from the AST designated elements
                    std::vector<model::designated_struct_init_expression::member_init_entry> members;
                    for (auto& elem_ast : brace_list->elements) {
                        auto desig = std::dynamic_pointer_cast<parse::ast::designated_init_element>(elem_ast);
                        if (!desig) {
                            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_BRACE_INIT_INTERNAL), decl.name, "Internal error: designated init element expected but got something else");
                            continue;
                        }
                        model::designated_struct_init_expression::member_init_entry entry;
                        entry.member_name = std::string{desig->member_name.content};
                        // Build qualifier string
                        std::string qual;
                        for (auto& q : desig->qualifier) {
                            if (!qual.empty()) qual += "::";
                            qual += std::string{q.content};
                        }
                        entry.qualifier = qual;
                        entry.is_call_form = desig->is_call_form;
                        if (desig->is_call_form) {
                            for (auto& arg_ast : desig->args) {
                                _expr.reset();
                                arg_ast->visit(*this);
                                entry.args.push_back(_expr);
                                _expr.reset();
                            }
                        } else {
                            if (desig->value) {
                                _expr.reset();
                                desig->value->visit(*this);
                                entry.value = _expr;
                                _expr.reset();
                            }
                        }
                        members.push_back(std::move(entry));
                    }
                    // target_aggregate will be resolved later during type resolution
                    var->set_init_expr(model::designated_struct_init_expression::make_shared(var, nullptr, members));
                } else {
                    // Positional brace initializer list: { expr, expr, ... }

                    // Empty brace init on non-array types (e.g. S {}): treat as designated
                    // init with 0 members so that the struct is zero-initialized and
                    // default constructors for struct-typed members are called.
                    if (brace_list->elements.empty()
                        && !type::is_sized_array(var_type)
                        && !type::is_array(var_type)) {
                        var->set_init_expr(model::designated_struct_init_expression::make_shared(var, nullptr, {}));
                    } else {
                        // If the type is an unsized array reference (T[]&, from T[] without a size),
                        // re-create it as a sized array using the brace list element count.
                        if (type::is_reference(var_type)) {
                            auto ref_type = std::dynamic_pointer_cast<reference_type>(var_type);
                            auto inner = ref_type ? ref_type->get_subtype() : nullptr;
                            if (type::is_array(inner) && !type::is_sized_array(inner)) {
                                auto unsized = std::dynamic_pointer_cast<array_type>(inner);
                                auto elem_type = unsized->get_subtype();
                                auto sized = elem_type->get_array(brace_list->elements.size());
                                var->set_type(sized);
                                var_type = sized;
                            }
                        }

                        // Build model element expressions from the AST
                        std::vector<std::shared_ptr<model::expression>> elements;
                        for (auto& elem_ast : brace_list->elements) {
                            if (elem_ast) {
                                _expr.reset();
                                elem_ast->visit(*this);
                                elements.push_back(_expr);
                                _expr.reset();
                            } else {
                                elements.push_back(nullptr); // default-init slot
                            }
                        }
                        var->set_init_expr(model::array_init_expression::make_shared(var, elements));
                    }
                }
            } else if (type::is_owner(var_type)
                || type::is_pointer(var_type)
                || type::is_link(var_type)
                || type::is_view(var_type)) {
                // Owner/pointer/link/view variable: the init expression is an address-valued
                // expression (new_expression, symbol, &expr, null …).
                // Store it directly — no constructor_invocation_expression wrapper.
                _expr.reset();
                decl.init->visit(*this);
                if (_expr) {
                    var->set_init_expr(_expr);
                    _expr.reset();
                }
            } else if (decl.is_constructor) {
                _expr.reset();
                if(auto list = std::dynamic_pointer_cast<parse::ast::expr_list_expr>(decl.init)) {
                    for(auto arg : list->exprs()) {
                        arg->visit(*this);
                        args.push_back(_expr);
                        _expr = nullptr;
                    }
                } else if(decl.init) {
                    decl.init->visit(*this);
                    args.push_back(_expr);
                }
                var->set_init_expr(model::constructor_invocation_expression::make_shared(var, args));
            } else {
                _expr.reset();
                decl.init->visit(*this);
                args.push_back(_expr);
                var->set_init_expr(model::constructor_invocation_expression::make_shared(var, args));
            }
        } else if (!type::is_owner(var_type)
                   && !type::is_pointer(var_type)
                   && !type::is_link(var_type)
                   && !type::is_view(var_type)) {
            // Non-indirection with no initializer: use empty constructor_invocation.
            var->set_init_expr(model::constructor_invocation_expression::make_shared(var, {}));
        }

        // For local thread-local variables in a block, register an access statement
        // at the declaration point so it is lazily initialized on the first pass of the thread.
        if (is_thread_local) {
            if (auto blk = std::dynamic_pointer_cast<model::block>(parent_scope)) {
                auto sym_expr = model::symbol_expression::from_variable(var);
                auto expr_stmt = std::make_shared<model::expression_statement>(blk);
                expr_stmt->set_expression(sym_expr);
                blk->append_statement(expr_stmt);
            }
        }
    }

    void model_builder::visit_function_decl(parse::ast::function_decl & func) {
        trace("[model_builder::visit_function_decl] function '{}'", {std::string{func.name.content}});
        auto parent_scope = current_context_content<function_holder>();
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_BAD_SCOPE), func.name, "Function '{}' cannot be declared here; function declarations are only allowed at namespace or structure scope", {std::string{func.name.content}});
        }

        bool is_static = lex::keyword::has(func.specifiers, lex::keyword::STATIC);
        bool is_const_member = lex::keyword::has(func.specifiers, lex::keyword::CONST);

        // For destructor, prefix the name with ~ to match structure::define_function detection
        std::string func_name = func.is_destructor
            ? "~" + std::string{func.name.content}
            : std::string{func.name.content};

        std::shared_ptr<model::function> function = parent_scope->define_function(func_name, is_static);
        debug("[model_builder::visit_function_decl] defined function '{}'", {func_name});

        // Wire AST function_decl to the model function
        function->set_ast_function_decl(func.shared_as<parse::ast::function_decl>());
        if (has_doc(func.doc)) {
            function->set_documentation(doc::build_function_doc(function, *func.doc));
        }

        // ── Template function handling ──
        // If this function is a template, build the tpl_info descriptor
        // and skip processing of parameters and body (they will be processed
        // later when the template is instantiated).
        if (func.is_template()) {
            debug("[model_builder::visit_function_decl] template function '{}'", {func_name});
            auto ti = std::make_unique<tpl_info>();
            for (auto& tp : func.template_params) {
                template_param_descriptor desc;
                desc.name = std::string{tp->name.content};
                if (tp->is_type_param()) {
                    if (tp->kind_kw->type == lex::keyword::TYPENAME) {
                        desc.kind = template_param_kind::TYPENAME;
                    } else if (tp->kind_kw->type == lex::keyword::STRUCT) {
                        desc.kind = template_param_kind::STRUCT;
                    } else if (tp->kind_kw->type == lex::keyword::CLASS) {
                        desc.kind = template_param_kind::CLASS;
                    } else if (tp->kind_kw->type == lex::keyword::INTERFACE) {
                        desc.kind = template_param_kind::INTERFACE;
                    } else {
                        desc.kind = template_param_kind::TYPENAME;
                    }
                    desc.is_pack = tp->is_pack;
                    // Store constraint type if present (e.g. class T : Base)
                    if (tp->constraint_type) {
                        desc.constraint_type = from_type_specifier(*tp->constraint_type);
                    }
                    // Store default type if present (e.g. typename T = int)
                    if (tp->default_type_spec) {
                        desc.default_type = from_type_specifier(*tp->default_type_spec);
                    }
                } else {
                    desc.kind = template_param_kind::VALUE;
                    // Store value type (e.g. N : unsigned int)
                    if (tp->value_type) {
                        desc.value_type = from_type_specifier(*tp->value_type);
                    }
                    // Evaluate default value expression if present.
                    if (tp->default_expr) {
                        desc.default_value_expr = tp->default_expr;
                        auto eval = k::model::gen::evaluate_template_value_arg(
                            tp->default_expr.get(), *function, _context, desc.value_type, &_unit);
                        if (eval.is_error()) {
                            throw_error(eval.error_code, tp->name, eval.message, eval.message_args);
                        }
                        if (eval.ok()) {
                            desc.default_value = *eval.value;
                        }
                    }
                }
                ti->params.push_back(std::move(desc));
            }
            // Capture the template source text from the AST (for KDI export)
            // Generic functions do not store source text — they are synthesised in place.
            ti->source_text = func.template_source_text;
            ti->is_generic = func.is_generic;
            capture_constraint_sources(*ti, *function, _constraint_source_provenance_unknown);
            function->set_tpl_info(std::move(ti));
            // Push template parameter names so that create_unresolved() marks them
            // as placeholders — suppresses spurious "cannot resolve type: T" messages.
            std::unordered_set<std::string> param_names;
            for (auto& p : function->get_tpl_info()->params) {
                param_names.insert(p.name);
            }
            _context->push_template_param_scope(param_names);
            // Continue processing parameters, body, and other details: they will
            // have unresolved_type for template parameter references, which is fine
            // because resolution passes skip template definitions. The populated
            // model serves as the "recipe" for model-level instantiation.
        }

        // Populate annotation instances from the AST annotation list
        for (auto& ast_ann : func.annotations) {
            if (ast_ann && ast_ann->name) {
                std::string raw_name;
                for (size_t i = 0; i < ast_ann->name->names.size(); ++i) {
                    if (i > 0) raw_name += "::";
                    raw_name += std::string{ast_ann->name->names[i].content};
                }
                function->add_annotation(model::annotation_instance{std::move(raw_name), ast_ann});
            }
        }

        // Propagate operator flag
        if (func.is_operator) {
            function->set_operator(true);

            // Assignment operators must be member functions
            bool is_assignment_op = k::op::is_assignment_operator(func_name);
            if (is_assignment_op) {
                auto owner_agg = current_context_content<model::aggregate>();
                if (!owner_agg) {
                    throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_NO_IMPL_NO_ABSTRACT), func.name,
                        "Assignment operator '{}' must be declared as a member function of a struct, class, or interface; "
                        "non-member assignment operators are not allowed",
                        {func_name});
                }
            }
        }

        // const member is only meaningful for non-static member functions (not constructors/destructors/static)
        if (is_const_member) {
            if (is_static) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_OPERATOR_BAD_SCOPE), func.name,
                    "Function '{}' cannot be both 'const' and 'static': "
                    "'const' on a member function qualifies the implicit 'this' parameter as const, "
                    "which is meaningless for a static function that has no 'this' parameter",
                    {func_name});
            }
            if (func.is_destructor) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_BLOCK_UNEXPECTED), func.name,
                    "Destructor '~{}' cannot be declared 'const': "
                    "destructors always operate on mutable objects",
                    {std::string{func.name.content}});
            }
            if (std::dynamic_pointer_cast<model::constructor>(function)) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_STATIC_CTOR_BAD_SCOPE), func.name,
                    "Constructor '{}' cannot be declared 'const': "
                    "constructors always operate on mutable objects being initialised",
                    {func_name});
            }
            function->set_const_member(true);
        }

        // Propagate aliasing specifier (-> default / -> delete / -> target)
        if(func.aliasing_spec == parse::ast::function_decl::aliasing_spec_t::REDIRECT) {
            // Function redirect: -> qualifiedId ;
            if(func.content) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_DUPLICATE_DEFINITION), func.name,
                    "Function redirector '{}' must not have a body; the body is provided by the target function",
                    {func_name});
            }
            if(!func.member_inits.empty()) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ABSTRACT_ON_STRUCT), func.name,
                    "Function redirector '{}' must not have a member initializer list",
                    {func_name});
            }
            function->set_aliasing(model::function::function_aliasing::REDIRECT);
            function->set_redirect_target_name(func.redirect_target->to_name());
        } else if(func.aliasing_spec != parse::ast::function_decl::aliasing_spec_t::NONE) {
            // DEFAULT/DELETE is allowed on non-static constructors and assignment operator functions.
            // DELETE (only, not DEFAULT) is also allowed on a non-static, non-static member
            // function named 'main' — this supports the ::k::Application abstract entry-point
            // chain mechanism, where an abstract Application subclass may mark 0-4 of the four
            // standard 'main' overloads (void/int return, with/without 'const String[]' args) as
            // deleted to select which one remains the active entry point at that level of the
            // chain (see language spec: Application chain).
            bool is_assignment_operator = func.is_operator && k::op::is_assignment_operator(func_name);
            bool is_deletable_main = (func.aliasing_spec == parse::ast::function_decl::aliasing_spec_t::DELETE)
                && !is_static && func_name == "main";
            if(!std::dynamic_pointer_cast<constructor>(function) && !is_assignment_operator && !is_deletable_main) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_VIRTUAL_ON_STRUCT), func.name,
                    "'-> default' / '-> delete' is only allowed on non-static constructors, assignment "
                    "operators, or (delete-only) a non-static member function named 'main'; "
                    "function '{}' is none of these",
                    {func_name});
            }
            auto aliasing = (func.aliasing_spec == parse::ast::function_decl::aliasing_spec_t::DEFAULT)
                ? model::function::function_aliasing::DEFAULT
                : model::function::function_aliasing::DELETE;
            function->set_aliasing(aliasing);
            // A defaulted constructor is compiler-generated
            if(aliasing == model::function::function_aliasing::DEFAULT) {
                function->set_compiler_generated(true);
            }
        }

        // Propagate 'final' specifier for functions
        bool is_final_func = lex::keyword::has(func.specifiers, lex::keyword::FINAL);
        if (is_final_func
            && (std::dynamic_pointer_cast<model::constructor>(function)
                || std::dynamic_pointer_cast<model::destructor>(function)
                || func.is_destructor)) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FINAL_ON_CTOR_DTOR), func.name,
                "Specifier 'final' is not allowed on constructor or destructor '{}'",
                {func_name});
        }
        function->set_final_func(is_final_func);


        // Propagate 'abstract' specifier for functions
        if (lex::keyword::has(func.specifiers, lex::keyword::ABSTRACT)) {
            // abstract is only valid on non-static, non-private, non-final member functions of classes/interfaces
            if (is_static) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ABSTRACT_BAD_DECL_SCOPE), func.name,
                    "Function '{}' cannot be both 'abstract' and 'static': abstract functions require virtual dispatch",
                    {func_name});
            }
            if (is_final_func) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ABSTRACT_ON_STATIC), func.name,
                    "Function '{}' cannot be both 'abstract' and 'final': a final function is already defined",
                    {func_name});
            }
            if (func.content) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ABSTRACT_ON_FINAL), func.name,
                    "Abstract function '{}' must not have a body; remove the body or remove the 'abstract' specifier",
                    {func_name});
            }
            // Check that we are inside a class or interface, not a struct
            if (auto owner_agg = current_context_content<model::aggregate>()) {
                if (!owner_agg->is_class() && !owner_agg->is_interface()) {
                    throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ABSTRACT_WITH_BODY), func.name,
                        "Abstract function '{}' is only allowed inside a class or interface, not a struct",
                        {func_name});
                }
                // Warn if 'abstract' is redundant (inside an interface)
                if (owner_agg->is_interface()) {
                    warn(static_cast<unsigned int>(k::diag::model_diag::WARN_ABSTRACT_REDUNDANT_ON_IFACE_METHOD), lex::any_lexeme{func.name},
                        "Specifier 'abstract' is redundant on function '{}' inside interface '{}'; interface member functions are implicitly abstract",
                        {func_name, owner_agg->get_short_name()});
                }
            } else {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ABSTRACT_ON_PRIVATE), func.name,
                    "Abstract function '{}' can only be declared as a member of a class or interface",
                    {func_name});
            }
            // Check visibility after it has been resolved
            // (visibility is resolved later in this function; we re-check after)
            function->set_abstract_func(true);
        }

        // Propagate 'override' specifier for functions
        if (lex::keyword::has(func.specifiers, lex::keyword::OVERRIDE)) {
            // override is only valid on non-static, non-abstract, non-ctor/dtor member functions of classes/interfaces
            if (is_static) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_OVERRIDE_ON_STATIC), func.name,
                    "Function '{}' cannot be both 'override' and 'static': static functions are not virtual",
                    {func_name});
            }
            if (function->is_abstract_func() || lex::keyword::has(func.specifiers, lex::keyword::ABSTRACT)) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_OVERRIDE_ON_ABSTRACT), func.name,
                    "Function '{}' cannot be both 'override' and 'abstract': an abstract function declares a new contract, it does not override an existing one",
                    {func_name});
            }
            if (std::dynamic_pointer_cast<model::constructor>(function)
                || std::dynamic_pointer_cast<model::destructor>(function)
                || func.is_destructor) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_OVERRIDE_ON_CTOR_DTOR), func.name,
                    "Specifier 'override' is not allowed on constructor or destructor '{}'",
                    {func_name});
            }
            // Check that we are inside a class or interface, not a struct or namespace
            if (auto owner_agg = current_context_content<model::aggregate>()) {
                if (!owner_agg->is_class() && !owner_agg->is_interface()) {
                    throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_OVERRIDE_ON_STRUCT), func.name,
                        "Specifier 'override' is not allowed on function '{}' inside struct '{}'; 'override' is only valid inside classes and interfaces",
                        {func_name, owner_agg->get_short_name()});
                }
            } else {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_OVERRIDE_ON_STRUCT), func.name,
                    "Specifier 'override' on function '{}' is only valid inside a class or interface",
                    {func_name});
            }
            function->set_override_specifier(true);
        }

        // Propagate 'default' specifier: interface default method (concrete implementation).
        // A default method is a concrete, virtual member function declared inside an
        // interface with the 'default' prefix specifier. Derived classes that do not
        // override it inherit its implementation through the vtable.
        bool func_is_default = lex::keyword::has(func.specifiers, lex::keyword::DEFAULT);
        if (func_is_default) {
            auto owner_iface = current_context_content<model::aggregate>();
            if (!owner_iface || !owner_iface->is_interface()) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_OUTSIDE_INTERFACE), func.name,
                    "The 'default' specifier is only allowed on interface member functions; "
                    "function '{}' is not declared inside an interface",
                    {func_name});
            }
            if (std::dynamic_pointer_cast<model::constructor>(function)
                || std::dynamic_pointer_cast<model::destructor>(function)
                || func.is_destructor) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_ON_CTOR_DTOR), func.name,
                    "The 'default' specifier is not allowed on constructor or destructor '{}'",
                    {func_name});
            }
            if (is_static) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_INVALID_SPECIFIER), func.name,
                    "Function '{}' cannot be both 'default' and 'static': a default method requires virtual dispatch",
                    {func_name});
            }
            if (is_final_func) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_INVALID_SPECIFIER), func.name,
                    "Function '{}' cannot be both 'default' and 'final'",
                    {func_name});
            }
            if (lex::keyword::has(func.specifiers, lex::keyword::ABSTRACT) || function->is_abstract_func()) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_INVALID_SPECIFIER), func.name,
                    "Function '{}' cannot be both 'default' and 'abstract': a default method provides a concrete body",
                    {func_name});
            }
            if (func.aliasing_spec != parse::ast::function_decl::aliasing_spec_t::NONE) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_INVALID_SPECIFIER), func.name,
                    "The 'default' specifier cannot be combined with a '-> default/delete/redirect' aliasing on function '{}'",
                    {func_name});
            }
            if (!func.content) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_REQUIRES_BODY), func.name,
                    "Default method '{}' must have a body; a default interface method provides a concrete implementation",
                    {func_name});
            }
            function->set_default_method(true);
        }

        // Implicitly mark member functions inside an interface as abstract
        // (non-static, non-ctor/dtor, non-final, non-default functions that have no body)
        if (!lex::keyword::has(func.specifiers, lex::keyword::ABSTRACT) && !func_is_default) {
            if (auto owner_iface = current_context_content<model::aggregate>();
                owner_iface && owner_iface->is_interface()) {
                if (!is_static
                    && !func.is_destructor
                    && !std::dynamic_pointer_cast<model::constructor>(function)
                    && !std::dynamic_pointer_cast<model::destructor>(function)
                    && !is_final_func) {
                    if (func.content) {
                        // Interface member functions must not have a body unless declared 'default'
                        throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_PARAM_IN_BODY), func.name,
                            "Function '{}' inside interface '{}' must not have a body; interface member functions are "
                            "implicitly abstract (use the 'default' specifier to provide a default implementation)",
                            {func_name, owner_iface->get_short_name()});
                    }
                    function->set_abstract_func(true);
                }
            }
        }

        // Resolve visibility for namespace/struct-level functions
        if (auto vctx = current_context<visibility_context>()) {
            model::visibility vis = model::PUBLIC; // default for ns/struct (PUBLIC for both struct and class functions)
            if (vctx->visibility != model::DEFAULT) {
                vis = vctx->visibility;
            }
            // Per-element specifier overrides group visibility
            if (lex::keyword::has(func.specifiers, lex::keyword::PUBLIC)) {
                vis = model::PUBLIC;
            } else if (lex::keyword::has(func.specifiers, lex::keyword::PROTECTED)) {
                vis = model::PROTECTED;
            } else if (lex::keyword::has(func.specifiers, lex::keyword::PRIVATE)) {
                vis = model::PRIVATE;
            }
            function->set_visibility(vis);
        }

        // Post-visibility check: default method cannot be private (private functions are never virtual)
        if (function->is_default_method() && function->get_visibility() == model::PRIVATE) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_ON_PRIVATE), func.name,
                "Function '{}' cannot be both 'default' and 'private': a default method must be publicly or protectedly accessible for overriding",
                {func_name});
        }

        // Post-visibility check: abstract cannot be private (private functions are never virtual)
        if (function->is_abstract_func() && function->get_visibility() == model::PRIVATE) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_ABSTRACT_BAD_SCOPE), func.name,
                "Function '{}' cannot be both 'abstract' and 'private': abstract functions must be publicly or protectedly accessible for overriding",
                {func_name});
        }

        // Push function context
        stack<func_context> push(_contexts, function);

        // Reject named return variables on constructors and static constructors/destructors
        if (func.has_named_return) {
            if (std::dynamic_pointer_cast<constructor>(function)) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_RETURN_VAR_NOT_IN_FUNC), *func.return_var_name,
                    "Constructor '{}' must not have a named return variable",
                    {func_name});
            } else if (std::dynamic_pointer_cast<static_constructor>(function)) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_RETURN_VAR_TYPE_NOT_REF), *func.return_var_name,
                    "Static constructor '{}' must not have a named return variable",
                    {func_name});
            }
        }

        // TODO add function specs

        // Propagate exception specification (throws clause)
        if (func.has_throws_clause) {
            for (auto& qid : func.throws_spec) {
                function->add_throws_spec_raw(qid->to_name().to_string());
            }
        }

        if(func.type) {
            if(std::dynamic_pointer_cast<constructor>(function)) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_CTOR_HAS_RETURN_TYPE), func.name, "Constructor '{}' must not have a return type; constructors implicitly return an instance of their owning type", {func_name});
            } else if(std::dynamic_pointer_cast<destructor>(function)) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DTOR_HAS_RETURN_TYPE), func.name, "Destructor '~{}' must not have a return type; destructors do not return a value", {std::string{func.name.content}});
            } else if(std::dynamic_pointer_cast<static_constructor>(function)) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_UNSUPPORTED_POSTFIX_OP), func.name, "Static constructor '{}' must not have a return type; static constructors are void by definition", {func_name});
            } else if(std::dynamic_pointer_cast<static_destructor>(function)) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_STATIC_DTOR_HAS_RETURN_TYPE), func.name, "Static destructor '~{}' must not have a return type; static destructors are void by definition", {std::string{func.name.content}});
            } else {
                function->set_return_type(from_type_specifier(*func.type));
                function->set_has_explicit_return_type(true);
            }
        } else {
            bool is_ctor_dtor = std::dynamic_pointer_cast<constructor>(function)
                             || std::dynamic_pointer_cast<destructor>(function)
                             || std::dynamic_pointer_cast<static_constructor>(function)
                             || std::dynamic_pointer_cast<static_destructor>(function);
            if (is_ctor_dtor || function->is_abstract_func() || function->is_extern()) {
                function->set_has_explicit_return_type(true);
            } else {
                function->set_has_explicit_return_type(false);
            }
        }

        if(func.is_destructor && !func.params.empty()) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DTOR_HAS_PARAMS), func.name, "Destructor '~{}' must not have parameters; destructors take no arguments", {std::string{func.name.content}});
        }

        // Static constructor must have no parameters
        if(std::dynamic_pointer_cast<static_constructor>(function) && !func.params.empty()) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_STATIC_CTOR_HAS_PARAMS), func.name, "Static constructor '{}' must not have parameters; static constructors take no arguments", {func_name});
        }

        // Static destructor must have no parameters
        if(std::dynamic_pointer_cast<static_destructor>(function) && !func.params.empty()) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_STATIC_DTOR_HAS_PARAMS), func.name, "Static destructor '~{}' must not have parameters; static destructors take no arguments", {std::string{func.name.content}});
        }

        for(auto param : func.params) {
            bool param_is_const = lex::keyword::has(param->specifiers, lex::keyword::CONST);
            auto param_type = from_type_specifier(*(param->type));
            // Normalize: if the type itself is const-qualified (e.g. "n : const T"),
            // strip the const from the type and promote it to param_is_const.
            // Makes "const n : T", "n : const T" and "const n : const T" semantically identical.
            if (type::is_const(param_type)) {
                param_type = type::remove_const(param_type);
                param_is_const = true;
            }
            std::shared_ptr<model::parameter> parameter = function->append_parameter(std::string{param->name->content}, param_type);
            parameter->set_const(param_is_const);
            parameter->set_varargs(param->is_varargs);
            parameter->set_pack_expansion(param->is_pack_expansion);
            // For pack expansion parameters, extract the pack param name from the type
            if (param->is_pack_expansion) {
                // The type specifier should be a simple identifier referencing the template pack param
                if (auto ident_type = std::dynamic_pointer_cast<parse::ast::identified_type_specifier>(param->type)) {
                    if (!ident_type->name.names.empty()) {
                        parameter->set_pack_param_name(std::string{ident_type->name.names.back().content});
                    }
                }
            }
            parameter->set_ast_parameter_spec(param);

            // Populate annotation instances from the AST annotation list
            for (auto& ast_ann : param->annotations) {
                if (ast_ann && ast_ann->name) {
                    std::string raw_name;
                    for (size_t i = 0; i < ast_ann->name->names.size(); ++i) {
                        if (i > 0) raw_name += "::";
                        raw_name += std::string{ast_ann->name->names[i].content};
                    }
                    parameter->add_annotation(model::annotation_instance{std::move(raw_name), ast_ann});
                }
            }

            // Build default expression if present
            if(param->default_expr) {
                _expr.reset();
                param->default_expr->visit(*this);
                if(_expr) {
                    parameter->set_default_expr(_expr);
                    _expr.reset();
                }
            }
        }


        if(auto ctor = std::dynamic_pointer_cast<constructor>(function)) {
            for(auto& ast_mi : func.member_inits) {
                std::vector<std::shared_ptr<model::expression>> init_args;
                for(auto& ast_arg : ast_mi.args) {
                    _expr.reset();
                    ast_arg->visit(*this);
                    if(_expr) {
                        init_args.push_back(_expr);
                        _expr.reset();
                    }
                }
                ctor->add_member_init(std::string{ast_mi.name.content}, std::move(init_args));
            }
        } else if (auto sctor = std::dynamic_pointer_cast<static_constructor>(function)) {
            // For a static constructor, the mem-init list declares dependency ordering:
            // `static S() : A(), gvar() {}` means S must be initialized after A and gvar.
            // No initialization arguments are accepted; we validate and record the names only.
            for (auto& ast_mi : func.member_inits) {
                if (!ast_mi.args.empty()) {
                    throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_RETURN_VAR_TYPE_MISMATCH), func.name,
                        "Static constructor dependency '{}' must not have arguments; "
                        "the mem-init list of a static constructor declares ordering dependencies only, not initializers",
                        {std::string{ast_mi.name.content}});
                }
                sctor->add_static_dep(std::string{ast_mi.name.content});
            }
        }

        if(func.content) {
            // Named return variable: if present, inject a synthetic variable_decl AST node
            // at the beginning of the block_statement so it gets processed with proper scope.
            if (func.has_named_return && func.return_var_name) {
                if (!func.type) {
                    throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_RETURN_VAR_NAME_MISMATCH), *func.return_var_name,
                        "Named return variable '{}' requires the function to have a return type",
                        {std::string{func.return_var_name->content}});
                }
                // Create a synthetic variable_decl AST node
                auto ret_var_decl = std::make_shared<parse::ast::variable_decl>(
                    std::vector<lex::keyword>{}, *func.return_var_name, func.type,
                    func.return_var_init_expr, func.return_var_is_ctor_init);
                // Insert at the beginning of the block's statements
                func.content->statements.insert(func.content->statements.begin(), ret_var_decl);
            }

            visit_block_statement(*func.content);
            if(auto block = std::dynamic_pointer_cast<model::block>(_stmt)) {
                function->set_block(block);

                // If named return: find the first variable_statement and register it
                if (func.has_named_return && func.return_var_name) {
                    auto& stmts = block->get_statements();
                    if (!stmts.empty()) {
                        if (auto var_stmt = std::dynamic_pointer_cast<model::variable_statement>(stmts.front())) {
                            function->set_named_return_var(var_stmt);
                        }
                    }
                }
            }
        } else if (!function->is_abstract_func()
                   && !function->has_annotations()
                   && func.aliasing_spec == parse::ast::function_decl::aliasing_spec_t::NONE) {
            // A non-abstract function with no body is only valid inside an interface
            // (where it is implicitly abstract), when using '-> default'/'-> delete'/'-> target',
            // or when carrying an FFI annotation (validated later by the symbol resolver).
            throw_error(static_cast<unsigned int>(k::diag::model_diag::WARN_IFACE_NON_VIRTUAL_FUNC), func.name,
                "Function '{}' has no body; a function body is required unless the function is abstract or declared inside an interface",
                {func_name});
        }

        // Pop template parameter scope if this was a template function
        if (func.is_template()) {
            _context->pop_template_param_scope();
        }
    }

    void model_builder::visit_block_statement(parse::ast::block_statement &block_stmt) {
        auto parent_scope = current_context_content<element>(); // Could be a function or a block
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_BLOCK_UNEXPECTED), block_stmt.open_brace, "Unexpected block '{{...}}': a block statement can only appear inside a function or another block, not at the current scope");
        }

        std::shared_ptr<model::block> block = std::make_shared<model::block>(parent_scope);
        block->set_ast_block_statement(block_stmt.shared_as<parse::ast::block_statement>());

        // Push function context
        stack<block_context> push(_contexts, block);

        // Visit all children statements
        for(auto& stmt : block_stmt.statements) {
            _stmt.reset();
            // Track declaration pointer for diamond-inheritance types (variable_decl)
            _current_ast_decl = std::dynamic_pointer_cast<parse::ast::declaration>(stmt);
            stmt->visit(*this);
            _current_ast_decl.reset();
            if(_stmt) {
                block->append_statement(_stmt);
                _stmt.reset();
            }
        }

        _stmt = block;
    }

    void model_builder::visit_return_statement(parse::ast::return_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_STATIC_CTOR_BAD_SCOPE), stmt.ret, "'return' statement cannot appear here; it must be inside a function body");
        }

        std::shared_ptr<model::return_statement> ret_stmt = std::make_shared<model::return_statement>(parent_scope);
        ret_stmt->set_ast_return_statement(stmt.shared_as<parse::ast::return_statement>());

        // Push function context
        stack<return_context> push(_contexts, ret_stmt);

        _expr.reset();
        if(stmt.expr) {
            stmt.expr->visit(*this);
        }
        if(_expr) {
            ret_stmt->set_expression(_expr);
            _expr.reset();
        }

        _stmt = ret_stmt;
    }

    void model_builder::visit_break_statement(parse::ast::break_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_BREAK_NOT_IN_LOOP), stmt.break_kw, "'break' statement cannot appear here; it must be inside a function or block body");
        }

        // Verify that the break statement is inside a loop (while or for)
        bool in_loop = false;
        for (auto it = _contexts.rbegin(); it != _contexts.rend(); ++it) {
            if (std::dynamic_pointer_cast<model::function>((*it)->content)) break; // jumps never cross a function or lambda boundary
            if (std::dynamic_pointer_cast<while_context>(*it) && std::dynamic_pointer_cast<model::while_statement>((*it)->content)) {
                in_loop = true;
                break;
            }
            if (std::dynamic_pointer_cast<for_context>(*it) && std::dynamic_pointer_cast<model::for_statement>((*it)->content)) {
                in_loop = true;
                break;
            }
            if (std::dynamic_pointer_cast<foreach_context>(*it) && std::dynamic_pointer_cast<model::foreach_statement>((*it)->content)) {
                in_loop = true;
                break;
            }
            if (std::dynamic_pointer_cast<switch_context>(*it) && std::dynamic_pointer_cast<model::switch_statement>((*it)->content)) {
                in_loop = true;
                break;
            }
        }
        if (!in_loop) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_BREAK_NOT_IN_LOOP), stmt.break_kw, "'break' statement can only appear inside a loop body (while, for or foreach) or a switch statement");
        }

        std::shared_ptr<model::break_statement> break_stmt = std::make_shared<model::break_statement>(parent_scope);
        break_stmt->set_ast_break_statement(stmt.shared_as<parse::ast::break_statement>());

        _stmt = break_stmt;
    }

    void model_builder::visit_continue_statement(parse::ast::continue_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_CONTINUE_NOT_IN_LOOP), stmt.continue_kw, "'continue' statement cannot appear here; it must be inside a function or block body");
        }

        // Verify that the continue statement is inside a loop (while or for)
        bool in_loop = false;
        for (auto it = _contexts.rbegin(); it != _contexts.rend(); ++it) {
            if (std::dynamic_pointer_cast<model::function>((*it)->content)) break; // jumps never cross a function or lambda boundary
            if (std::dynamic_pointer_cast<while_context>(*it) && std::dynamic_pointer_cast<model::while_statement>((*it)->content)) {
                in_loop = true;
                break;
            }
            if (std::dynamic_pointer_cast<for_context>(*it) && std::dynamic_pointer_cast<model::for_statement>((*it)->content)) {
                in_loop = true;
                break;
            }
            if (std::dynamic_pointer_cast<foreach_context>(*it) && std::dynamic_pointer_cast<model::foreach_statement>((*it)->content)) {
                in_loop = true;
                break;
            }
        }
        if (!in_loop) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_CONTINUE_NOT_IN_LOOP), stmt.continue_kw, "'continue' statement can only appear inside a loop body (while or for)");
        }

        std::shared_ptr<model::continue_statement> continue_stmt = std::make_shared<model::continue_statement>(parent_scope);
        continue_stmt->set_ast_continue_statement(stmt.shared_as<parse::ast::continue_statement>());

        _stmt = continue_stmt;
    }

    void model_builder::visit_throw_statement(parse::ast::throw_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_BREAK_NOT_IN_LOOP), stmt.throw_kw, "'throw' statement cannot appear here; it must be inside a function body");
        }

        auto throw_stmt = std::make_shared<model::throw_statement>(parent_scope);
        throw_stmt->set_ast_throw_statement(stmt.shared_as<parse::ast::throw_statement>());

        // Build expression
        if(stmt.expr) {
            stmt.expr->visit(*this);
            throw_stmt->set_expression(_expr);
        }

        _stmt = throw_stmt;
    }

    void model_builder::visit_try_catch_statement(parse::ast::try_catch_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_BREAK_NOT_IN_LOOP), stmt.try_kw, "'try' statement cannot appear here; it must be inside a function body");
        }

        auto try_stmt = std::make_shared<model::try_catch_statement>(parent_scope);
        try_stmt->set_ast_try_catch_statement(stmt.shared_as<parse::ast::try_catch_statement>());

        // Build try body
        if(stmt.try_body) {
            auto block_model = std::make_shared<model::block>(try_stmt);
            block_model->set_ast_block_statement(stmt.try_body);
            stack<block_context> push(_contexts, block_model);
            for(auto& s : stmt.try_body->statements) {
                _stmt.reset();
                _current_ast_decl = std::dynamic_pointer_cast<parse::ast::declaration>(s);
                s->visit(*this);
                _current_ast_decl.reset();
                if(_stmt) {
                    block_model->append_statement(_stmt);
                    _stmt.reset();
                }
            }
            try_stmt->set_try_body(block_model);
        }

        // Build catch clauses
        for(auto& clause : stmt.catch_clauses) {
            auto catch_model = std::make_shared<model::catch_clause>(try_stmt);
            catch_model->set_ast_catch_clause(clause);
            catch_model->set_const(clause->is_const);

            // Create the exception variable
            std::string var_name = std::string{clause->var_name.content};
            auto var = catch_model->append_variable(var_name, false);
            if(var && clause->var_type) {
                var->set_type(from_type_specifier(*clause->var_type));
            }
            catch_model->set_exception_var(std::dynamic_pointer_cast<model::variable_statement>(var));

            // Build catch body
            if(clause->body) {
                auto body_block = std::make_shared<model::block>(catch_model);
                body_block->set_ast_block_statement(clause->body);
                stack<block_context> push2(_contexts, body_block);
                for(auto& s : clause->body->statements) {
                    _stmt.reset();
                    _current_ast_decl = std::dynamic_pointer_cast<parse::ast::declaration>(s);
                    s->visit(*this);
                    _current_ast_decl.reset();
                    if(_stmt) {
                        body_block->append_statement(_stmt);
                        _stmt.reset();
                    }
                }
                catch_model->set_body(body_block);
            }

            try_stmt->add_catch_clause(catch_model);
        }

        // Build finally body
        if(stmt.finally_body) {
            auto finally_block = std::make_shared<model::block>(try_stmt);
            finally_block->set_ast_block_statement(stmt.finally_body);
            stack<block_context> push3(_contexts, finally_block);
            for(auto& s : stmt.finally_body->statements) {
                _stmt.reset();
                _current_ast_decl = std::dynamic_pointer_cast<parse::ast::declaration>(s);
                s->visit(*this);
                _current_ast_decl.reset();
                if(_stmt) {
                    finally_block->append_statement(_stmt);
                    _stmt.reset();
                }
            }
            try_stmt->set_finally_body(finally_block);
        }

        _stmt = try_stmt;
    }

    void model_builder::visit_catch_clause(parse::ast::catch_clause &) {
        // Catch clauses are handled directly by visit_try_catch_statement
    }

    void model_builder::visit_if_else_statement(parse::ast::if_else_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_IF_STMT_BAD_SCOPE), stmt.if_kw, "'if' statement cannot appear here; it must be inside a function or block body");
        }

        std::shared_ptr<model::if_else_statement> if_else_stmt = std::make_shared<model::if_else_statement>(parent_scope);
        if_else_stmt->set_ast_if_else_stmt(stmt.shared_as<parse::ast::if_else_statement>());

        // Push function context
        stack<if_else_context> push(_contexts, if_else_stmt);

        if(stmt.has_cond_var()) {
            // Visit all condition variable declarations in order
            for(auto& var_decl : stmt.cond_var_decls) {
                _stmt.reset();
                var_decl->visit(*this);
                // Variable is registered via variable_holder mechanism
                _stmt.reset();
            }

            if(stmt.has_cond_var_with_test()) {
                // if(var; test) or if(var1; var2; ...; test) form: visit the separate test expression
                _expr.reset();
                stmt.test_expr->visit(*this);
                if(_expr) {
                    if_else_stmt->set_test_expr(_expr);
                    _expr.reset();
                } else {
                    throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_IF_STMT_NEEDS_CONDITION), stmt.if_kw, "'if(var; test)' statement requires a valid test expression after ';'");
                }
            }
            // else: Test expression is derived from the variable — no explicit test_expr
        } else {
            // Classic form: test expression
            _expr.reset();
            if(stmt.test_expr) {
                stmt.test_expr->visit(*this);
            } /* else process absence in next if */
            if(_expr) {
                if_else_stmt->set_test_expr(_expr);
                _expr.reset();
            } else {
                // Test expression is mandatory
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_IF_STMT_NEEDS_CONDITION), stmt.if_kw, "'if' statement requires a condition expression between the parentheses: 'if (condition) ...'");
            }
        }

        // Then statement
        _stmt.reset();
        if(stmt.then_stmt) {
            stmt.then_stmt->visit(*this);
        } /* else process absence in next if */
        if(_stmt) {
            if_else_stmt->set_then_stmt(_stmt);
            _stmt.reset();
        } else {
            // Then statement is mandatory
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_IF_STMT_NEEDS_BODY), stmt.if_kw, "'if' statement requires a body: 'if (condition) {{ ... }}'");
        }

        // Else statement
        _stmt.reset();
        if(stmt.else_stmt) {
            stmt.else_stmt->visit(*this);
            if(_stmt) {
                if_else_stmt->set_else_stmt(_stmt);
                _stmt.reset();
            } else {
                // Error in processing else statement
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_ELSE_CLAUSE_BAD_BODY), *stmt.else_kw, "'else' clause is present but its body could not be built; check that the else body is a valid statement or block");
            }
        } /* else else statement is not mandatory */

        _stmt = if_else_stmt;
    }

    void model_builder::visit_while_statement(parse::ast::while_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_WHILE_STMT_BAD_SCOPE), stmt.while_kw, "'while' statement cannot appear here; it must be inside a function or block body");
        }

        auto while_stmt = std::make_shared<model::while_statement>(parent_scope);
        while_stmt->set_ast_while_stmt(stmt.shared_as<parse::ast::while_statement>());

        // Push function context
        stack<while_context> push(_contexts, while_stmt);

        // Test expression
        _expr.reset();
        if(stmt.test_expr) {
            stmt.test_expr->visit(*this);
        } /* else process absence in next if */
        if(_expr) {
            while_stmt->set_test_expr(_expr);
            _expr.reset();
        } else {
            // Test expression is mandatory
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_WHILE_STMT_NEEDS_CONDITION), stmt.while_kw, "'while' statement requires a condition expression between the parentheses: 'while (condition) ...'");
        }

        // Nested statement
        _stmt.reset();
        if(stmt.nested_stmt) {
            stmt.nested_stmt->visit(*this);
        } /* else process absence in next if */
        if(_stmt) {
            while_stmt->set_nested_stmt(_stmt);
            _stmt.reset();
        } else {
            // Nested statement is mandatory
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_WHILE_STMT_NEEDS_BODY), stmt.while_kw, "'while' statement requires a body: 'while (condition) {{ ... }}'");
        }

        _stmt = while_stmt;
    }

    void model_builder::visit_switch_statement(parse::ast::switch_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_SWITCH_STMT_BAD_SCOPE), stmt.switch_kw, "'switch' statement cannot appear here; it must be inside a function or block body");
        }

        auto switch_stmt = std::make_shared<model::switch_statement>(parent_scope);
        switch_stmt->set_ast_switch_stmt(stmt.shared_as<parse::ast::switch_statement>());

        stack<switch_context> push(_contexts, switch_stmt);

        // Header variables are registered through the variable_holder mechanism, in order.
        switch_stmt->set_defining_header(true);
        for(auto& var_decl : stmt.cond_var_decls) {
            _stmt.reset();
            var_decl->visit(*this);
            _stmt.reset();
        }
        switch_stmt->set_defining_header(false);

        if(stmt.has_cond_var() && !stmt.selector_expr) {
            // The final header variable is the selector: it is bound by the type-reference resolver.
            switch_stmt->set_selector_omitted(true);
        } else {
            _expr.reset();
            if(stmt.selector_expr) {
                stmt.selector_expr->visit(*this);
            }
            if(_expr) {
                switch_stmt->set_selector_expr(_expr);
                _expr.reset();
            } else {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_SWITCH_STMT_NEEDS_SELECTOR), stmt.switch_kw, "'switch' statement requires a selector expression between the parentheses: 'switch (value) ...'");
            }
        }

        _stmt.reset();
        if(stmt.body_stmt) {
            stmt.body_stmt->visit(*this);
        }
        if(_stmt) {
            switch_stmt->set_body_stmt(_stmt);
            switch_stmt->rebuild_binding_scopes();
            _stmt.reset();
        } else {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_SWITCH_STMT_NEEDS_BODY), stmt.switch_kw, "'switch' statement requires a body: 'switch (value) { ... }'");
        }

        _stmt = switch_stmt;
    }

    template<typename Contexts>
    static bool is_inside_switch_context(const Contexts& contexts) {
        for (auto it = contexts.rbegin(); it != contexts.rend(); ++it) {
            if (std::dynamic_pointer_cast<model::function>((*it)->content)) return false;
            if (std::dynamic_pointer_cast<model::switch_statement>((*it)->content)) return true;
        }
        return false;
    }

    // A declaration directly under a label is registered by the declaration builders
    // in the enclosing block before the label exists. Remember the block counters
    // so that the label can take it back afterwards.
    struct label_declaration_snapshot {
        std::shared_ptr<model::block> blk;
        size_t statements = 0;
        size_t variables = 0;
        size_t aliases = 0;
        size_t usings = 0;
    };

    template<typename Contexts>
    static label_declaration_snapshot snapshot_label_declarations(const Contexts& contexts) {
        label_declaration_snapshot snap;
        for (auto it = contexts.rbegin(); it != contexts.rend(); ++it) {
            if (auto blk = std::dynamic_pointer_cast<model::block>((*it)->content)) {
                snap.blk = blk;
                snap.statements = blk->get_statements().size();
                snap.variables = blk->variables().size();
                snap.aliases = blk->get_aliases().size();
                snap.usings = blk->get_using_directives().size();
                break;
            }
        }
        return snap;
    }

    // A local variable becomes the label's statement, so it is initialized only when
    // the label is reached. 'static', 'using' and 'alias' declarations add no statement
    // (statics are initialized by the global constructor and are visible block-wide),
    // so an empty block stands for them.
    static std::shared_ptr<model::statement> take_labeled_declaration(const label_declaration_snapshot& snap,
                                                                      const std::shared_ptr<model::statement>& label,
                                                                      const std::shared_ptr<parse::ast::statement>& nested_ast) {
        if (snap.blk) {
            auto& list = snap.blk->get_statements();
            // A local variable adds its statement; a thread-local one adds the access
            // statement that triggers its lazy per-thread initialization. Both belong
            // to the label so that they run only when the label is reached.
            if (list.size() == snap.statements + 1
                && (std::dynamic_pointer_cast<model::variable_statement>(list.back())
                    || std::dynamic_pointer_cast<parse::ast::variable_decl>(nested_ast))) {
                auto taken = list.back();
                list.pop_back();
                return taken;
            }
        }
        const bool is_declaration = std::dynamic_pointer_cast<parse::ast::using_decl>(nested_ast)
            || std::dynamic_pointer_cast<parse::ast::alias_decl>(nested_ast)
            || std::dynamic_pointer_cast<parse::ast::variable_decl>(nested_ast);
        if (is_declaration && (!snap.blk || snap.blk->get_statements().size() == snap.statements)) {
            return std::make_shared<model::block>(label);
        }
        return nullptr;
    }

    void model_builder::visit_case_statement(parse::ast::case_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope || !is_inside_switch_context(_contexts)) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_CASE_LABEL_NOT_IN_SWITCH), stmt.case_kw, "'case' label can only appear inside a switch statement");
        }

        auto case_stmt = std::make_shared<model::case_statement>(parent_scope);
        case_stmt->set_ast_case_stmt(stmt.shared_as<parse::ast::case_statement>());
        if(stmt.binding_name) {
            case_stmt->set_binding_name(std::string(stmt.binding_name->content));
            case_stmt->ensure_binding();
        }

        _expr.reset();
        if(stmt.value_expr) {
            stmt.value_expr->visit(*this);
        }
        if(_expr) {
            case_stmt->set_value_expr(_expr);
            _expr.reset();
        }
        if(stmt.type_spec) {
            case_stmt->set_label_type(from_type_specifier(*stmt.type_spec));
        }
        if(!case_stmt->get_value_expr() && !case_stmt->get_label_type()) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_CASE_LABEL_NEEDS_VALUE), stmt.case_kw, "'case' label requires a constant expression or a type: 'case value: ...' or 'case Type: ...'");
        }

        _stmt.reset();
        const auto declarations_before = snapshot_label_declarations(_contexts);
        if(stmt.nested_stmt) {
            _current_ast_decl = std::dynamic_pointer_cast<parse::ast::declaration>(stmt.nested_stmt);
            stmt.nested_stmt->visit(*this);
            _current_ast_decl.reset();
        }
        if(!_stmt) {
            _stmt = take_labeled_declaration(declarations_before, case_stmt, stmt.nested_stmt);
        }
        if(_stmt) {
            case_stmt->set_nested_stmt(_stmt);
            _stmt.reset();
        } else {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_CASE_LABEL_NEEDS_BODY), stmt.case_kw, "'case' label must be followed by a statement or a declaration: 'case value: statement'");
        }

        if(stmt.alt_binding) {
            // Binding reading of the same tokens, selected by the symbol resolution.
            stmt.alt_binding->visit(*this);
            case_stmt->set_alternative(std::dynamic_pointer_cast<model::case_statement>(_stmt));
        }

        _stmt = case_stmt;
    }

    void model_builder::visit_default_statement(parse::ast::default_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope || !is_inside_switch_context(_contexts)) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_LABEL_NOT_IN_SWITCH), stmt.default_kw, "'default' label can only appear inside a switch statement");
        }

        auto default_stmt = std::make_shared<model::default_statement>(parent_scope);
        default_stmt->set_ast_default_stmt(stmt.shared_as<parse::ast::default_statement>());

        _stmt.reset();
        const auto declarations_before = snapshot_label_declarations(_contexts);
        if(stmt.nested_stmt) {
            _current_ast_decl = std::dynamic_pointer_cast<parse::ast::declaration>(stmt.nested_stmt);
            stmt.nested_stmt->visit(*this);
            _current_ast_decl.reset();
        }
        if(!_stmt) {
            _stmt = take_labeled_declaration(declarations_before, default_stmt, stmt.nested_stmt);
        }
        if(_stmt) {
            default_stmt->set_nested_stmt(_stmt);
            _stmt.reset();
        } else {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_DEFAULT_LABEL_NEEDS_BODY), stmt.default_kw, "'default' label must be followed by a statement or a declaration: 'default: statement'");
        }

        _stmt = default_stmt;
    }

    void model_builder::visit_for_statement(parse::ast::for_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FOR_STMT_BAD_SCOPE), stmt.for_kw, "'for' statement cannot appear here; it must be inside a function or block body");
        }

        auto for_stmt = std::make_shared<model::for_statement>(parent_scope);
        for_stmt->set_ast_for_stmt(stmt.shared_as<parse::ast::for_statement>());

        // Push function context
        stack<for_context> push(_contexts, for_stmt);

        // Variable decl
        _stmt.reset();
        if(stmt.decl_expr) {
            stmt.decl_expr->visit(*this);
            // Varable supposed to be already registered.
        }
        _stmt.reset();

        // Test expression
        _expr.reset();
        if(stmt.test_expr) {
            stmt.test_expr->visit(*this);
            if(_expr) {
                for_stmt->set_test_expr(_expr);
                _expr.reset();
            } else {
                // Test expression failed
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FOR_STMT_BAD_CONDITION), stmt.first_semicolon_kw, "Failed to build the condition expression of the 'for' statement; check the expression between the two semicolons: 'for (init; condition; step)'");
            }
        }
        _expr.reset();

        // Step expression
        _expr.reset();
        if(stmt.step_expr) {
            stmt.step_expr->visit(*this);
            if(_expr) {
                for_stmt->set_step_expr(_expr);
                _expr.reset();
            } else {
                // Step expression failed
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FOR_STMT_BAD_STEP), stmt.second_semicolon_kw, "Failed to build the step expression of the 'for' statement; check the expression after the second semicolon: 'for (init; condition; step)'");
            }
        }
        _expr.reset();

        // Nested statement
        _stmt.reset();
        if(stmt.nested_stmt) {
            stmt.nested_stmt->visit(*this);
        } /* else process absence in next if */
        if(_stmt) {
            for_stmt->set_nested_stmt(_stmt);
            _stmt.reset();
        } else {
            // Nested statement is mandatory
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FOR_STMT_NEEDS_BODY), stmt.for_kw, "'for' statement requires a body: 'for (init; condition; step) {{ ... }}'");
        }

        _stmt = for_stmt;
    }

    void model_builder::visit_foreach_statement(parse::ast::foreach_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FOREACH_STMT_BAD_SCOPE), stmt.for_kw, "'for' (foreach) statement cannot appear here; it must be inside a function or block body");
        }

        auto foreach_stmt = std::make_shared<model::foreach_statement>(parent_scope);
        foreach_stmt->set_ast_foreach_stmt(stmt.shared_as<parse::ast::foreach_statement>());

        // Push loop context (recognized by visit_break_statement/visit_continue_statement)
        stack<foreach_context> push(_contexts, foreach_stmt);

        // Build the loop variable directly. Unlike a normal variable_decl, the AST's
        // 'init' field holds the foreach *source* expression (array/iterator/sequence),
        // NOT a constructor-invocation initializer — so we must NOT delegate to
        // visit_variable_decl here.
        if (!stmt.decl_expr) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FOREACH_STMT_NEEDS_BODY), stmt.for_kw, "'for' (foreach) statement requires a loop-variable declaration: 'for (name : type = source) {{ ... }}'");
        }
        auto& decl = *stmt.decl_expr;

        bool is_static = lex::keyword::has(decl.specifiers, lex::keyword::STATIC);
        bool is_const  = lex::keyword::has(decl.specifiers, lex::keyword::CONST);

        std::shared_ptr<model::variable_definition> loop_var_def = foreach_stmt->append_variable(std::string{decl.name.content}, is_static);
        if (auto var_stmt = std::dynamic_pointer_cast<model::variable_statement>(loop_var_def)) {
            var_stmt->set_ast_variable_decl(stmt.decl_expr);
        }

        auto var_type = from_type_specifier(*decl.type);
        // Normalize: if the type itself is const-qualified, strip the const from the
        // type and promote it to the is_const flag (same normalization as visit_variable_decl).
        if (type::is_const(var_type)) {
            var_type = type::remove_const(var_type);
            is_const = true;
        }
        loop_var_def->set_type(var_type);
        loop_var_def->set_const(is_const);

        // Source expression (array / iterator / sequence).
        _expr.reset();
        if (decl.init) {
            decl.init->visit(*this);
        }
        if (_expr) {
            foreach_stmt->set_source_expr(_expr);
            _expr.reset();
        } else {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FOREACH_STMT_NEEDS_BODY), stmt.for_kw, "'for' (foreach) statement requires a source expression: 'for (name : type = source) {{ ... }}'");
        }

        // Nested statement
        _stmt.reset();
        if(stmt.nested_stmt) {
            stmt.nested_stmt->visit(*this);
        } /* else process absence in next if */
        if(_stmt) {
            foreach_stmt->set_nested_stmt(_stmt);
            _stmt.reset();
        } else {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FOREACH_STMT_NEEDS_BODY), stmt.for_kw, "'for' (foreach) statement requires a body: 'for (name : type = source) {{ ... }}'");
        }

        _stmt = foreach_stmt;
    }

    void model_builder::visit_expression_statement(parse::ast::expression_statement &stmt) {
        auto parent_scope = current_context_content<statement>();
        if(!parent_scope) {
            // Use the opt_ref_any_lexeme overload (no direct token available on expression_statement)
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_EXPR_STMT_BAD_SCOPE), lex::opt_ref_any_lexeme{}, "Expression statement cannot appear here; expression statements are only allowed inside a function or block body");
        }

        std::shared_ptr<model::expression_statement> expr = std::make_shared<model::expression_statement>(parent_scope);
        expr->set_ast_expression_statement(stmt.shared_as<parse::ast::expression_statement>());

        // Push function context
        stack<expr_stmt_context> push(_contexts, expr);

        _expr.reset();
        if(stmt.expr) {
            stmt.expr->visit(*this);
        }
        if(_expr) {
            expr->set_expression(_expr);
            _expr.reset();
        }

        _stmt = expr;
    }

    void model_builder::visit_literal_expr(parse::ast::literal_expr &expr) {
        if (std::holds_alternative<lex::integer>(expr.literal)) {
            // Rejects out-of-range or malformed literals before any later consumer sees them.
            auto& int_lit = expr.literal.get<lex::integer>();
            if (auto conv = int_lit.convert(); !conv) {
                auto error = make_integer_literal_error(int_lit, conv.error);
                logger_relay::report(error.get_diagnostic());
                throw parse::parsing_error(error.get_diagnostic());
            }
        }
        _expr = model::value_expression::from_literal(expr.literal);
        if (_expr) {
            _expr->set_ast_expression(expr.shared_as<parse::ast::literal_expr>());
        }
    }

    void model_builder::visit_keyword_expr(parse::ast::keyword_expr &expr) {
        // Note: Must not happen
    }

    void model_builder::visit_this_expr(parse::ast::keyword_expr &expr) {
        _expr = model::symbol_expression::from_identifier(name("this"));
        if (_expr) {
            _expr->set_ast_expression(expr.shared_as<parse::ast::keyword_expr>());
        }
    }

    void model_builder::visit_expr_list_expr(parse::ast::expr_list_expr &) {

    }

    void model_builder::visit_conditional_expr(parse::ast::conditional_expr& expr) {
        _expr = nullptr;

        // Condition
        expr.lexpr()->visit(*this);
        std::shared_ptr<model::expression> cond = _expr;

        // Then branch
        expr.mexpr()->visit(*this);
        std::shared_ptr<model::expression> then_expr = _expr;

        // Else branch
        expr.rexpr()->visit(*this);
        std::shared_ptr<model::expression> else_expr = _expr;

        _expr = model::conditional_expression::make_shared(cond, then_expr, else_expr);
        if (_expr) {
            _expr->set_ast_expression(expr.shared_as<parse::ast::conditional_expr>());
        }
    }

    void model_builder::visit_binary_operator_expr(parse::ast::binary_operator_expr & expr) {

        expr.lexpr()->visit(*this);
        std::shared_ptr<model::expression> lexpr = _expr;
        expr.rexpr()->visit(*this);
        std::shared_ptr<model::expression> rexpr = _expr;

        switch(expr.op.type) {
            case lex::operator_::PLUS:
                _expr = model::addition_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::MINUS:
                _expr = model::substraction_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::STAR:
                _expr = model::multiplication_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::SLASH:
                _expr = model::division_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::PERCENT:
                _expr = model::modulo_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::AMPERSAND:
                _expr = model::bitwise_and_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::PIPE:
                _expr = model::bitwise_or_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::CARET:
                _expr = model::bitwise_xor_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::DOUBLE_CHEVRON_OPEN:
                _expr = model::left_shift_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::DOUBLE_CHEVRON_CLOSE:
                _expr = model::right_shift_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::EQUAL:
                _expr = model::simple_assignation_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::PLUS_EQUAL:
                _expr = model::additition_assignation_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::MINUS_EQUAL:
                _expr = model::substraction_assignation_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::STAR_EQUAL:
                _expr = model::multiplication_assignation_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::SLASH_EQUAL:
                _expr = model::division_assignation_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::PERCENT_EQUAL:
                _expr = model::modulo_assignation_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::AMPERSAND_EQUAL:
                _expr = model::bitwise_and_assignation_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::PIPE_EQUAL:
                _expr = model::bitwise_or_assignation_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::CARET_EQUAL:
                _expr = model::bitwise_xor_assignation_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::DOUBLE_CHEVRON_OPEN_EQUAL:
                _expr = model::left_shift_assignation_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::DOUBLE_CHEVRON_CLOSE_EQUAL:
                _expr = model::right_shift_assignation_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::DOUBLE_AMPERSAND:
                _expr = model::logical_and_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::DOUBLE_PIPE:
                _expr = model::logical_or_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::DOUBLE_EQUAL:
                _expr = model::equal_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::DOT_STAR:
                _expr = model::pm_expression::make_shared(lexpr, rexpr, false);
                break;
            case lex::operator_::ARROW_STAR:
                _expr = model::pm_expression::make_shared(lexpr, rexpr, true);
                break;
            case lex::operator_::EXCLAMATION_MARK_EQUAL:
                _expr = model::different_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::CHEVRON_OPEN:
                _expr = model::lesser_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::CHEVRON_CLOSE:
                _expr = model::greater_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::CHEVRON_OPEN_EQUAL:
                _expr = model::lesser_equal_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::CHEVRON_CLOSE_EQUAL:
                _expr = model::greater_equal_expression::make_shared(lexpr, rexpr);
                break;
            case lex::operator_::CHEVRON_OPEN_EQUAL_CHEVRON_CLOSE:
                _expr = model::spaceship_expression::make_shared(lexpr, rexpr);
                break;
            default: // TODO other operations
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_UNSUPPORTED_BINARY_OP), expr.op, "Binary operator '{}' is not supported", {std::string{expr.op.content}});
                break;
        }
        if (_expr) {
            _expr->set_ast_expression(expr.shared_as<parse::ast::binary_operator_expr>());
        }
    }

    void model_builder::visit_cast_expr(parse::ast::cast_expr& expr) {
        _expr = nullptr;
        expr.expr()->visit(*this);
        _expr = model::cast_expression::make_shared(_expr, from_type_specifier(*expr.type));
        if (_expr) {
            _expr->set_ast_expression(expr.shared_as<parse::ast::cast_expr>());
        }
    }

    void model_builder::visit_unary_prefix_expr(parse::ast::unary_prefix_expr& expr) {
        _expr = nullptr;
        expr.expr()->visit(*this);
        auto sub = _expr;

        std::shared_ptr<model::unary_expression> unary;
        switch(expr.op.type) {
            case lex::operator_::PLUS:
                unary = model::unary_plus_expression::make_shared(sub);
                break;
            case lex::operator_::MINUS:
                unary = model::unary_minus_expression::make_shared(sub);
                break;
            case lex::operator_::TILDE:
                unary = model::bitwise_not_expression::make_shared(sub);
                break;
            case lex::operator_::EXCLAMATION_MARK:
                unary = model::logical_not_expression::make_shared(sub);
                break;
            case lex::operator_::AMPERSAND:
                unary = model::address_of_expression::make_shared(sub);
                break;
            case lex::operator_::HASH:
                unary = model::drain_expression::make_shared(sub);
                break;
            case lex::operator_::STAR:
                unary = model::dereference_expression::make_shared(sub);
                break;
            case lex::operator_::DOUBLE_PLUS:
                unary = model::prefix_increment_expression::make_shared(sub);
                break;
            case lex::operator_::DOUBLE_MINUS:
                unary = model::prefix_decrement_expression::make_shared(sub);
                break;
            default:
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_UNSUPPORTED_UNARY_PREFIX_OP), expr.op, "Unary prefix operator '{}' is not supported", {std::string{expr.op.content}});
                break;
        }
        unary->set_ast_unary_expr(expr.shared_as<parse::ast::unary_prefix_expr>());
        _expr = unary;
    }

    void model_builder::visit_unary_postfix_expr(parse::ast::unary_postfix_expr &expr) {
        _expr = nullptr;
        expr.expr()->visit(*this);
        auto sub = _expr;

        std::shared_ptr<model::unary_expression> unary;
        switch(expr.op.type) {
            case lex::operator_::DOUBLE_PLUS:
                unary = model::postfix_increment_expression::make_shared(sub);
                break;
            case lex::operator_::DOUBLE_MINUS:
                unary = model::postfix_decrement_expression::make_shared(sub);
                break;
            default:
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_UNSUPPORTED_POSTFIX_OP), expr.op, "Unary postfix operator '{}' is not supported", {std::string{expr.op.content}});
                break;
        }
        unary->set_ast_unary_expr(expr.shared_as<parse::ast::unary_postfix_expr>());
        _expr = unary;
    }

    void model_builder::visit_bracket_postifx_expr(parse::ast::bracket_postifx_expr &expr) {
        expr.lexpr()->visit(*this);
        std::shared_ptr<model::expression> lexpr = _expr;
        expr.rexpr()->visit(*this);
        std::shared_ptr<model::expression> rexpr = _expr;
        _expr = model::subscript_expression::make_shared(lexpr, rexpr);
        if (_expr) {
            _expr->set_ast_expression(expr.shared_as<parse::ast::bracket_postifx_expr>());
        }
    }

    void model_builder::visit_parenthesis_postifx_expr(parse::ast::parenthesis_postifx_expr &expr) {
        expr.lexpr()->visit(*this);
        std::shared_ptr<model::expression> callee = _expr;

        _expr = nullptr;
        std::vector<std::shared_ptr<model::expression>> args;
        if(auto list = std::dynamic_pointer_cast<parse::ast::expr_list_expr>(expr.rexpr())) {
            for(auto arg : list->exprs()) {
                arg->visit(*this);
                args.push_back(_expr);
                _expr = nullptr;
            }
        } else if(expr.rexpr()) {
            expr.rexpr()->visit(*this);
            args.push_back(_expr);
        }

        _expr = model::function_invocation_expression::make_shared(callee, args);
        if (_expr) {
            _expr->set_ast_expression(expr.shared_as<parse::ast::parenthesis_postifx_expr>());
        }
    }

    void model_builder::visit_member_access_postfix_expr(parse::ast::member_access_postfix_expr &expr) {
        expr.expr()->visit(*this);
        std::shared_ptr<model::expression> callee = _expr;

        _expr = nullptr;
        expr.ident_expr->visit(*this);
        std::shared_ptr<model::symbol_expression> member = std::dynamic_pointer_cast<symbol_expression>(_expr);
        if(!member) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_MEMBER_ACCESS_NOT_IDENTIFIER), expr.op, "The right-hand side of '{}' must be a plain identifier (e.g. 'obj.field'), not a complex expression", {std::string{expr.op.content}});
        }

        switch (expr.op.type) {
            case lex::operator_::DOT:
                _expr = model::member_of_object_expression::make_shared(callee, member);
                break;
            case lex::operator_::ARROW:
                _expr = model::member_of_pointer_expression::make_shared(callee, member);
                break;
            default:
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_UNSUPPORTED_MEMBER_ACCESS_OP), expr.op, "Member access operator '{}' is not supported; expected '.' to access a member of an object, or '->' to access a member through a pointer", {std::string{expr.op.content}});
                break;
        }
        if (_expr) {
            _expr->set_ast_expression(expr.shared_as<parse::ast::member_access_postfix_expr>());
        }
    }

    void model_builder::visit_brace_postfix_expr(parse::ast::brace_postfix_expr &expr) {
        // Brace-init postfix: S{...} or T[]{...}
        // The callee should be an identifier expression (type name).
        auto ident = std::dynamic_pointer_cast<parse::ast::identifier_expr>(expr.callee);
        if (!ident) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_BRACE_INIT_INTERNAL),
                expr.brace_init->open_brace,
                "Brace-init postfix requires a type name identifier as callee");
        }

        std::string type_name;
        if (ident->qident.initial_doublecolon) type_name += "::";
        for (size_t i = 0; i < ident->qident.names.size(); ++i) {
            if (i > 0) type_name += "::";
            type_name += std::string{ident->qident.names[i].content};
        }

        if (expr.is_array_type_form) {
            if (expr.brace_init && expr.brace_init->is_designated) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_BRACE_INIT_INTERNAL),
                    expr.brace_init->open_brace,
                    "Array temporary brace-init does not support designated initializers; use positional elements");
            }

            std::vector<std::shared_ptr<model::expression>> elements;
            if (expr.brace_init) {
                for (auto& elem_ast : expr.brace_init->elements) {
                    if (elem_ast) {
                        _expr.reset();
                        elem_ast->visit(*this);
                        elements.push_back(_expr);
                        _expr.reset();
                    } else {
                        elements.push_back(nullptr); // default-init slot
                    }
                }
            }

            _expr = model::array_init_expression::make_temporary_shared(k::name::from(type_name), elements);
            if (_expr) {
                _expr->set_ast_expression(expr.shared_as<parse::ast::brace_postfix_expr>());
            }
            return;
        }

        if (expr.brace_init && expr.brace_init->is_designated) {
            // Designated struct init temporary: S{.x=10, .y=20}
            std::vector<model::designated_struct_init_expression::member_init_entry> members;
            for (auto& elem_ast : expr.brace_init->elements) {
                auto desig = std::dynamic_pointer_cast<parse::ast::designated_init_element>(elem_ast);
                if (!desig) continue;
                model::designated_struct_init_expression::member_init_entry entry;
                entry.member_name = std::string{desig->member_name.content};
                std::string qual;
                for (auto& q : desig->qualifier) {
                    if (!qual.empty()) qual += "::";
                    qual += std::string{q.content};
                }
                entry.qualifier = qual;
                entry.is_call_form = desig->is_call_form;
                if (desig->is_call_form) {
                    for (auto& arg_ast : desig->args) {
                        _expr.reset();
                        arg_ast->visit(*this);
                        entry.args.push_back(_expr);
                        _expr.reset();
                    }
                } else {
                    if (desig->value) {
                        _expr.reset();
                        desig->value->visit(*this);
                        entry.value = _expr;
                        _expr.reset();
                    }
                }
                members.push_back(std::move(entry));
            }
            _expr = model::designated_struct_init_expression::make_temporary_shared(type_name, members);
        } else {
            // Positional brace init temporary: S{} or S{expr, expr, ...}
            // For empty brace: treat as designated init with no members (zero-init + default ctors)
            if (!expr.brace_init || expr.brace_init->elements.empty()) {
                _expr = model::designated_struct_init_expression::make_temporary_shared(type_name, {});
            } else {
                // Positional brace init: build element expressions
                // Currently only supported for struct temporaries (treated as constructor args)
                // Convert to temporary_construction_expression later in type_reference_resolver
                std::vector<std::shared_ptr<model::expression>> args;
                for (auto& elem_ast : expr.brace_init->elements) {
                    if (elem_ast) {
                        _expr.reset();
                        elem_ast->visit(*this);
                        args.push_back(_expr);
                        _expr.reset();
                    } else {
                        args.push_back(nullptr);
                    }
                }
                // For now, create as function invocation (will be resolved by type_reference_resolver)
                auto callee_model = model::symbol_expression::from_identifier(
                    name(ident->qident.has_root_prefix(), [&]{
                        std::vector<std::string> idents;
                        for (auto& id : ident->qident.names) idents.emplace_back(id.content);
                        return idents;
                    }()));
                _expr = model::function_invocation_expression::make_shared(callee_model, args);
            }
        }
        if (_expr) {
            _expr->set_ast_expression(expr.shared_as<parse::ast::brace_postfix_expr>());
        }
    }

    void model_builder::visit_identifier_expr(parse::ast::identifier_expr &expr) {
        bool has_prefix = expr.qident.initial_doublecolon.has_value();
        std::vector<std::string> idents;
        for(auto ident : expr.qident.names){
            idents.emplace_back(ident.content);
        }
        _expr = model::symbol_expression::from_identifier(name(has_prefix, std::move(idents)));
        if (_expr) {
            _expr->set_ast_expression(expr.shared_as<parse::ast::identifier_expr>());
            // Transfer template arguments from AST (e.g. identity<int>) to model
            if (expr.has_template_args()) {
                auto sym = std::dynamic_pointer_cast<model::symbol_expression>(_expr);
                if (sym) {
                    sym->set_ast_template_args(expr.template_args);
                    sym->set_template_args_on_qualifier(expr.has_qualifier_template_args());
                }
            }
        }
    }

    void model_builder::visit_pack_expansion_expr(parse::ast::pack_expansion_expr &expr) {
        // Visit the inner expression to get the symbol
        _expr = nullptr;
        if (expr.inner) {
            expr.inner->visit(*this);
        }
        auto inner_expr = _expr;
        // Extract the pack name from the inner symbol expression
        std::string pack_name;
        if (auto sym = std::dynamic_pointer_cast<model::symbol_expression>(inner_expr)) {
            if (sym->get_name().size() == 1) {
                pack_name = sym->get_name().front();
            }
        }
        _expr = std::make_shared<model::pack_expansion_expression>(inner_expr, pack_name);
        _expr->set_ast_expression(expr.shared_as<parse::ast::pack_expansion_expr>());
    }

    void model_builder::visit_lambda_expression(parse::ast::lambda_expression &expr) {
        std::shared_ptr<model::function> enclosing_function;
        for (auto it = _contexts.rbegin(); it != _contexts.rend(); ++it) {
            if (*it && (enclosing_function = (*it)->content_as<model::function>())) break;
        }
        auto lambda_template_info = [&]() -> std::unique_ptr<tpl_info> {
            if (!enclosing_function || !enclosing_function->is_template()
                || enclosing_function->get_owner()) return nullptr;
            // Namespace-level synthetic declarations must remain dependent on
            // their free template function until its arguments are substituted.
            auto info = std::make_unique<tpl_info>();
            info->params = enclosing_function->get_tpl_info()->params;
            info->binder_scope = enclosing_function->get_tpl_info()->binder_scope;
            return info;
        };
        std::shared_ptr<model::element> decl_owner;
        for (auto it = _contexts.rbegin(); it != _contexts.rend(); ++it) {
            if (*it) {
                decl_owner = (*it)->content;
                if (std::dynamic_pointer_cast<model::ns>(decl_owner)
                    || std::dynamic_pointer_cast<model::aggregate>(decl_owner)) {
                    break;
                }
            }
        }
        if (!decl_owner) {
            throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_NO_IMPL_NO_ABSTRACT), lex::identifier{"lambda"},
                "Lambda expression cannot be declared here");
        }

        if (expr.captures.empty()) {
            // ── Capture-free lambda: compile as static/free function ──
            auto holder = std::dynamic_pointer_cast<model::function_holder>(decl_owner);
            if (!holder) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_NO_IMPL_NO_ABSTRACT), lex::identifier{"lambda"},
                    "Lambda expression cannot be declared here");
            }

            const std::string lambda_name = "__lambda_" + std::to_string(++lambda_synth_counter);
            std::vector<lex::keyword> lambda_specifiers;
            lambda_specifiers.emplace_back("private", lex::keyword::PRIVATE);
            if (std::dynamic_pointer_cast<model::aggregate>(decl_owner)) {
                lambda_specifiers.emplace_back("static", lex::keyword::STATIC);
            }

            auto lambda_decl = std::make_shared<parse::ast::function_decl>(
                lambda_specifiers,
                lex::identifier{lambda_name},
                expr.return_type,
                expr.params,
                expr.body,
                false);

            auto previous_expr = _expr;
            auto previous_stmt = _stmt;
            if (auto ns_scope = std::dynamic_pointer_cast<model::ns>(decl_owner)) {
                stack<ns_context> push(_contexts, ns_scope);
                visit_function_decl(*lambda_decl);
            } else if (auto agg_scope = std::dynamic_pointer_cast<model::aggregate>(decl_owner)) {
                stack<struct_context> push(_contexts, agg_scope);
                visit_function_decl(*lambda_decl);
            }
            _expr = previous_expr;
            _stmt = previous_stmt;

            auto target = holder->get_function(lambda_name);
            if (!target) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_DUPLICATE_DEFINITION), lex::identifier{"lambda"},
                    "Failed to materialise lambda target '{}'",
                    {lambda_name});
            }
            target->set_lambda(true);
            target->set_has_explicit_return_type(expr.return_type != nullptr);
            if (auto info = lambda_template_info()) target->set_tpl_info(std::move(info));
            auto bind = model::callable_bind_expression::make_shared(
                model::callable_bind_expression::kind::lambda,
                target,
                nullptr);
            _expr = model::lambda_expression::make_shared(bind, {});
            if (_expr) {
                callable_type_builder builder(_context);
                builder.addresser(callable_type::addresser::reference);
                if (target && target->has_return_type()) {
                    builder.return_type(target->get_return_type());
                }
                for (const auto& param : expr.params) {
                    if (param && param->type) {
                        builder.append_parameter_type(from_type_specifier(*param->type));
                    }
                }
                _expr->set_type(builder.build());
                _expr->set_ast_expression(expr.shared_as<parse::ast::lambda_expression>());
            }
        } else {
            // ── Capturing lambda: synthesize closure struct + invoke method ──
            auto agg_holder = std::dynamic_pointer_cast<model::aggregate_holder>(decl_owner);
            if (!agg_holder) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_NO_IMPL_NO_ABSTRACT), lex::identifier{"lambda"},
                    "Capturing lambda expression cannot be declared here");
            }

            const std::string closure_name = "__lambda_closure_" + std::to_string(++lambda_synth_counter);
            auto closure_agg = agg_holder->define_structure(closure_name);
            // A closure owns only its explicit captures, never an implicit parent.
            closure_agg->set_static_nested(true);
            closure_agg->set_visibility(model::PRIVATE);
            if (auto info = lambda_template_info()) closure_agg->set_tpl_info(std::move(info));
            auto closure_st = std::make_shared<model::struct_type>(closure_name, closure_agg);
            if (!closure_agg->is_template()) _context->add_struct(closure_st);
            closure_agg->set_struct_type(closure_st);

            auto byte_ptr_type = _context->from_type(primitive_type::BYTE)->get_pointer();
            auto drop_var = closure_agg->append_variable("__drop", false);
            drop_var->set_type(byte_ptr_type);
            if (auto mv = std::dynamic_pointer_cast<member_variable_definition>(drop_var)) {
                mv->set_visibility(model::PUBLIC);
            }

            auto ctor = model::constructor::make_shared(closure_agg);
            ctor->assign_name(closure_agg->get_name().with_back(closure_agg->get_short_name()));
            ctor->set_visibility(model::PUBLIC);
            closure_agg->_constructors.push_back(ctor);
            closure_agg->_children.push_back(ctor);

            std::vector<std::shared_ptr<model::expression>> capture_args;

            for (size_t ci = 0; ci < expr.captures.size(); ++ci) {
                auto& cap = expr.captures[ci];
                if (cap.is_this) {
                    auto outer_agg = current_context_content<model::aggregate>();
                    if (!outer_agg) {
                        throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_BAD_SCOPE), lex::identifier{"this"},
                            "Cannot capture 'this' outside of a member function");
                    }
                    auto this_link_type = outer_agg->get_struct_type()->get_link();
                    auto field_var = closure_agg->append_variable("__this", false);
                    field_var->set_type(this_link_type);
                    if (auto mv = std::dynamic_pointer_cast<member_variable_definition>(field_var)) {
                        mv->set_visibility(model::PUBLIC);
                    }

                    if (ctor) {
                        auto param = ctor->append_parameter("__this_p", this_link_type);
                        std::vector<std::shared_ptr<model::expression>> minit_args{
                            model::symbol_expression::from_variable(param)};
                        ctor->add_member_init("__this", minit_args);
                    }
                    capture_args.push_back(model::symbol_expression::from_identifier(name("this")));
                } else if (cap.name) {
                    std::string cap_name = std::string{cap.name->content};
                    std::shared_ptr<model::type> var_type;
                    std::shared_ptr<model::expression> capture_arg;

                    if (cap.init_expr) {
                        _expr = nullptr;
                        cap.init_expr->visit(*this);
                        capture_arg = _expr;
                        var_type = capture_arg ? capture_arg->get_type() : nullptr;
                        if (!var_type) var_type = _context->from_type(primitive_type::INT);
                    } else {
                        for (auto it = _contexts.rbegin(); it != _contexts.rend(); ++it) {
                            if (!*it) continue;
                            if (auto blk = (*it)->content_as<model::block>()) {
                                if (auto var = blk->get_variable(cap_name)) {
                                    var_type = var->get_type();
                                    capture_arg = model::symbol_expression::from_variable(var);
                                    break;
                                }
                            }
                            if (auto fn = (*it)->content_as<model::function>()) {
                                if (auto p = fn->get_parameter(cap_name)) {
                                    var_type = p->get_type();
                                    capture_arg = model::symbol_expression::from_variable(p);
                                    break;
                                }
                            }
                        }
                        if (!var_type) {
                            var_type = _context->from_type(primitive_type::INT);
                            capture_arg = model::symbol_expression::from_identifier(name(cap_name));
                        }
                    }

                    std::shared_ptr<model::type> field_type;
                    if (cap.is_reference) {
                        field_type = var_type ? var_type->get_reference() : _context->from_type(primitive_type::INT)->get_reference();
                    } else {
                        field_type = var_type ? type::remove_const(var_type) : _context->from_type(primitive_type::INT);
                    }

                    auto field_var = closure_agg->append_variable(cap_name, false);
                    field_var->set_type(field_type);
                    if (auto mv = std::dynamic_pointer_cast<member_variable_definition>(field_var)) {
                        mv->set_visibility(model::PUBLIC);
                    }

                    if (ctor) {
                        auto param = ctor->append_parameter(cap_name + "_p", field_type);
                        param->set_ast_parameter_spec(std::make_shared<parse::ast::parameter_spec>(
                            parse::ast::annotation_def_list{}, std::vector<lex::keyword>{}, cap.name,
                            std::shared_ptr<parse::ast::type_specifier>{}));
                        std::vector<std::shared_ptr<model::expression>> minit_args{
                            model::symbol_expression::from_variable(param)};
                        ctor->add_member_init(cap_name, minit_args);
                    }
                    capture_args.push_back(capture_arg);
                }
            }

            std::vector<lex::keyword> invoke_specifiers{lex::keyword{"public", lex::keyword::PUBLIC}};
            if (expr.is_const) invoke_specifiers.emplace_back("const", lex::keyword::CONST);
            auto invoke_decl = std::make_shared<parse::ast::function_decl>(
                invoke_specifiers,
                lex::identifier{"__invoke"},
                expr.return_type,
                expr.params,
                expr.body,
                false);

            auto previous_expr = _expr;
            auto previous_stmt = _stmt;
            {
                stack<struct_context> push_struct(_contexts, closure_agg);
                visit_function_decl(*invoke_decl);
            }
            _expr = previous_expr;
            _stmt = previous_stmt;

            auto invoke_fn = closure_agg->get_function("__invoke");
            if (!invoke_fn) {
                throw_error(static_cast<unsigned int>(k::diag::model_diag::ERR_FUNC_DUPLICATE_DEFINITION), lex::identifier{"lambda"},
                    "Failed to materialise lambda invoke method '{}'",
                    {"__invoke"});
            }
            invoke_fn->set_lambda(true);
            invoke_fn->set_has_explicit_return_type(expr.return_type != nullptr);

            auto ctor_call = model::temporary_construction_expression::make_shared(closure_st, capture_args);
            ctor_call->set_ast_expression(expr.shared_as<parse::ast::lambda_expression>());
            auto bind = model::callable_bind_expression::make_shared(
                model::callable_bind_expression::kind::bound_method,
                invoke_fn,
                ctor_call);
            bind->set_ast_expression(expr.shared_as<parse::ast::lambda_expression>());
            _expr = model::lambda_expression::make_shared(bind, capture_args);
            if (_expr) {
                callable_type_builder builder(_context);
                builder.addresser(callable_type::addresser::reference);
                if (invoke_fn && invoke_fn->has_return_type()) {
                    builder.return_type(invoke_fn->get_return_type());
                }
                for (const auto& param : expr.params) {
                    if (param && param->type) {
                        builder.append_parameter_type(from_type_specifier(*param->type));
                    }
                }
                _expr->set_type(builder.build());
                _expr->set_ast_expression(expr.shared_as<parse::ast::lambda_expression>());
            }
        }
    }

    void model_builder::visit_new_expr(parse::ast::new_expr& expr) {
        // Resolve the allocated type from the AST type specifier
        auto alloc_type = from_type_specifier(*expr.type);

        if (expr.is_uniform_array) {
            // ── Uniform array form: new T(args)[N] ──

            // Build the array size expression
            std::shared_ptr<model::expression> size_expr;
            if (expr.array_size_expr) {
                _expr = nullptr;
                expr.array_size_expr->visit(*this);
                size_expr = _expr;
            }

            // Build constructor argument expressions (flatten expr_list_expr)
            std::vector<std::shared_ptr<model::expression>> ctor_args;
            for (auto& arg : expr.uniform_ctor_args) {
                if (auto list = std::dynamic_pointer_cast<parse::ast::expr_list_expr>(arg)) {
                    for (auto& sub : list->exprs()) {
                        _expr = nullptr;
                        sub->visit(*this);
                        ctor_args.push_back(_expr);
                    }
                } else {
                    _expr = nullptr;
                    arg->visit(*this);
                    ctor_args.push_back(_expr);
                }
            }

            _expr = model::new_expression::make_uniform_array_shared(alloc_type, size_expr, ctor_args);
        } else if (expr.is_array) {
            // ── Array form: new T[N]{e0, e1, ...} ──

            // Build array size expression (may be nullptr for inferred size)
            std::shared_ptr<model::expression> size_expr;
            if (expr.array_size_expr) {
                _expr = nullptr;
                expr.array_size_expr->visit(*this);
                size_expr = _expr;
            }

            // Build per-element initializer expressions
            std::vector<std::shared_ptr<model::expression>> init_elements;
            if (expr.brace_init) {
                for (auto& elem : expr.brace_init->elements) {
                    if (elem) {
                        _expr = nullptr;
                        elem->visit(*this);
                        init_elements.push_back(_expr);
                    } else {
                        init_elements.push_back(nullptr); // empty slot → default init
                    }
                }
            }

            _expr = model::new_expression::make_array_shared(alloc_type, size_expr, init_elements, expr.brace_init != nullptr);
        } else {
            // ── Single-object form: new T(args...) ──

            // Build argument expressions.
            // parse_expression() may return an expr_list_expr for multi-arg lists ("3, 4").
            // Flatten those so that new_expression always holds individual argument expressions.
            std::vector<std::shared_ptr<model::expression>> args;
            for (auto& arg : expr.args) {
                if (auto list = std::dynamic_pointer_cast<parse::ast::expr_list_expr>(arg)) {
                    for (auto& sub : list->exprs()) {
                        _expr = nullptr;
                        sub->visit(*this);
                        args.push_back(_expr);
                    }
                } else {
                    _expr = nullptr;
                    arg->visit(*this);
                    args.push_back(_expr);
                }
            }

            _expr = model::new_expression::make_shared(alloc_type, args);
        }
        if (_expr) {
            _expr->set_ast_expression(expr.shared_as<parse::ast::new_expr>());
        }
    }

    void model_builder::visit_delete_expr(parse::ast::delete_expr& expr) {
        _expr = nullptr;
        expr.expr()->visit(*this);
        auto target = _expr;
        _expr = model::delete_expression::make_shared(target);
        if (_expr) _expr->set_ast_expression(expr.shared_as<parse::ast::delete_expr>());
    }

    void model_builder::visit_brace_init_list(parse::ast::brace_init_list& init) {
        if (init.is_designated) {
            // Nested designated init: { .a = expr, .b(args) }
            // Build model member init entries from the AST designated elements
            std::vector<model::designated_struct_init_expression::member_init_entry> members;
            for (auto& elem_ast : init.elements) {
                auto desig = std::dynamic_pointer_cast<parse::ast::designated_init_element>(elem_ast);
                if (!desig) continue;
                model::designated_struct_init_expression::member_init_entry entry;
                entry.member_name = std::string{desig->member_name.content};
                std::string qual;
                for (auto& q : desig->qualifier) {
                    if (!qual.empty()) qual += "::";
                    qual += std::string{q.content};
                }
                entry.qualifier = qual;
                entry.is_call_form = desig->is_call_form;
                if (desig->is_call_form) {
                    for (auto& arg_ast : desig->args) {
                        _expr.reset();
                        arg_ast->visit(*this);
                        entry.args.push_back(_expr);
                        _expr.reset();
                    }
                } else {
                    if (desig->value) {
                        _expr.reset();
                        desig->value->visit(*this);
                        entry.value = _expr;
                        _expr.reset();
                    }
                }
                members.push_back(std::move(entry));
            }
            // No constructed_symbol for nested inits — target_aggregate resolved later
            _expr = model::designated_struct_init_expression::make_shared(
                std::shared_ptr<model::symbol_expression>{}, nullptr, members);
            if (_expr) _expr->set_ast_expression(init.shared_as<parse::ast::brace_init_list>());
        } else {
            // Positional brace init list used as nested/anonymous array expression: { expr1, expr2, ... }
            std::vector<std::shared_ptr<model::expression>> elements;
            for (auto& elem_ast : init.elements) {
                if (elem_ast) {
                    _expr.reset();
                    elem_ast->visit(*this);
                    elements.push_back(_expr);
                    _expr.reset();
                } else {
                    elements.push_back(nullptr); // default-init slot
                }
            }
            _expr = model::array_init_expression::make_shared(
                std::shared_ptr<model::symbol_expression>{}, elements);
            if (_expr) _expr->set_ast_expression(init.shared_as<parse::ast::brace_init_list>());
        }
    }

    void model_builder::visit_comma_expr(parse::ast::expr_list_expr &) {

    }


} // k::parse
