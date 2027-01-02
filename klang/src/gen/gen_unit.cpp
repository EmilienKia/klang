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
// Note: Last gen_unit log number: 0x0035
//
#include "resolvers.hpp"
#include "generators.hpp"
#include "gen_helpers.hpp"
#include "gen_redirect.hpp"

#include "../model/imported.hpp"
#include "../model/expressions.hpp"
#include "../model/mangler.hpp"

#include "../common/llvm_scope_exit.hpp"
#include <llvm/IR/Verifier.h>
#include <llvm/IR/GlobalAlias.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <cctype>
#include <queue>
#include <unordered_map>
#include <utility>
#include "../errors.hpp"

namespace k::model::gen {

//
// Named element
//

void symbol_resolver::visit_named_element(named_element& named) {
    // Assign fully qualified name if not already assigned, and compute the mangled name accordingly
    if (named.get_fq_name().empty()) {
        if (named.get_short_name().empty()) {
            // TODO correctly handle unnamed elements
        } else {
            auto elem = dynamic_cast<element*>(&named);
            if (elem) {
                named.assign_name(elem->ancestor<named_element>()->get_name().with_back(named.get_short_name()));
            }
        }
    }
}

//
// Unit
// Note : Global constructor and destructor method objects are always created but generated and registered only if needed.
// But Global main method is
//

// is_k_object() moved to gen_helpers.hpp (shared with gen_class.cpp's
// universal destructor vtable slot seeding).

/// Return true if the given aggregate is ::k::Annotation (the root annotation base).
static bool is_k_annotation(const aggregate& agg) {
    if (agg.get_short_name() != "Annotation") return false;
    auto parent_ns = agg.parent<ns>();
    if (!parent_ns) return false;
    if (parent_ns->get_short_name() != "k") return false;
    return true;
}

/// Check if a type name is available locally or via imports.
static bool is_type_available(unit& unit, const std::string& type_name) {
    auto root_ns = unit.get_root_namespace();
    if (root_ns->get_short_name() == "k") {
        if (root_ns->get_aggregate(type_name)) return true;
    } else if (auto k_ns = root_ns->get_child_namespace("k")) {
        if (k_ns->get_aggregate(type_name)) return true;
    }
    k::name qname{false, {"k", type_name}};
    if (unit.find_imported_type(qname)) return true;
    return false;
}

// ── Phase 4: ::k::Application abstract-chain helpers ─────────────────────────
//
// A "chain" is the sequence of classes from the first (outermost) abstract
// class deriving directly/transitively from ::k::Application (but not
// ::k::Application itself), down to the final concrete `class Application`.
// See gen_unit.cpp Pre-pass 1b for the validation algorithm using these.

/// The shape of a 'main' overload, matched against the 4 standard signatures.
enum class std_main_sig { NONE_STD, VOID_NOARGS, INT_NOARGS, VOID_ARGS, INT_ARGS };

/// Classify a 'main' function's signature: one of the 4 standard shapes, or
/// NONE_STD for any other ("custom") shape.
static std_main_sig classify_main_signature(const std::shared_ptr<function>& f) {
    if (!f) return std_main_sig::NONE_STD;
    size_t n = f->get_parameter_size();
    bool has_ret = f->has_return_type();
    if (n == 0) {
        return has_ret ? std_main_sig::INT_NOARGS : std_main_sig::VOID_NOARGS;
    }
    if (n == 1) {
        auto p = f->parameters().front();
        if (!p || !p->get_type()) return std_main_sig::NONE_STD;
        auto pt = p->get_type();
        auto no_ref = type::is_reference(pt) ? pt->get_subtype() : pt;
        auto nc = type::remove_const(no_ref);
        if (!type::is_array(nc)) return std_main_sig::NONE_STD;
        return has_ret ? std_main_sig::INT_ARGS : std_main_sig::VOID_ARGS;
    }
    return std_main_sig::NONE_STD;
}

/// True if two 'main' functions share the exact same parameter/return shape
/// (used to match a delegation target's abstract declaration against its
/// override in a subsequent class of the chain).
static bool same_main_shape(const std::shared_ptr<function>& a, const std::shared_ptr<function>& b) {
    if (!a || !b) return false;
    if (a->has_return_type() != b->has_return_type()) return false;
    if (a->has_return_type()) {
        auto ra = a->get_return_type(), rb = b->get_return_type();
        if (!ra || !rb || ra->to_string() != rb->to_string()) return false;
    }
    if (a->get_parameter_size() != b->get_parameter_size()) return false;
    for (size_t i = 0; i < a->get_parameter_size(); ++i) {
        auto pa = a->parameters()[i], pb = b->parameters()[i];
        if (!pa || !pb) return false;
        auto ta = pa->get_type(), tb = pb->get_type();
        if (!ta || !tb || ta->to_string() != tb->to_string()) return false;
    }
    return true;
}

/// A function is "implemented" (has a real body) iff it is neither deleted
/// nor abstract. (A well-formed program cannot have any other reason for a
/// function to lack a body.)
static bool main_is_implemented(const std::shared_ptr<function>& f) {
    return f && !f->is_deleted() && !f->is_abstract_func();
}

/// Build the ::k::Application-derived chain for `final_class`, ordered from
/// the outermost abstract class (nearest to ::k::Application, exclusive) to
/// `final_class` itself (last element). Returns {final_class} alone if there
/// is no intermediate abstract class between it and ::k::Application.
static std::vector<std::shared_ptr<klass>> build_application_chain(
    const std::shared_ptr<klass>& final_class,
    const std::shared_ptr<aggregate>& k_application)
{
    std::vector<std::shared_ptr<klass>> chain;
    std::shared_ptr<klass> cur = final_class;
    std::unordered_set<klass*> visited;
    while (cur && cur.get() != k_application.get() && visited.insert(cur.get()).second) {
        chain.push_back(cur);
        std::shared_ptr<klass> next;
        for (auto& bs : cur->get_bases()) {
            if (!bs.base) continue;
            if (bs.base.get() == k_application.get()) {
                // Direct base is ::k::Application itself: `cur` is the top of the chain.
                next = nullptr;
                break;
            }
            if (auto bk = std::dynamic_pointer_cast<klass>(bs.base)) {
                if (bk->is_derived_from(k_application)) {
                    next = bk;
                    break;
                }
            }
        }
        cur = next;
    }
    std::reverse(chain.begin(), chain.end());
    return chain;
}

/// Human-readable rendering of a main signature for diagnostics.
static std::string main_sig_to_string(const std::shared_ptr<function>& f) {
    if (!f) return "main(...)";
    std::string s = "main(";
    bool first = true;
    for (auto& p : f->parameters()) {
        if (!first) s += ", ";
        first = false;
        s += p && p->get_type() ? p->get_type()->to_string() : "?";
    }
    s += ")";
    if (f->has_return_type() && f->get_return_type()) s += " : " + f->get_return_type()->to_string();
    return s;
}

/**
 * Visit the compilation unit during symbol resolution.
 *
 * Steps:
 *   1. Process import statements: load KDI files and resolve imported modules.
 *   2. Visit the root namespace (recursively resolves all symbols).
 *   3. Visit global constructor, destructor, and main functions.
 */
void symbol_resolver::visit_unit(unit& unit)
{
    trace("[symbol_resolver::visit_unit] begin");
    // Step 1: Process import statements: load KDI files and resolve imported modules
    auto root_ns = _unit.get_root_namespace();

    // ── Pre-pass 0: implicit Object inheritance ─────────────────────────────────
    // Every class OR interface that has no declared base classes (and is not
    // ::k::Object itself) implicitly (and virtually) inherits from ::k::Object.
    // We inject that base before any resolution so that the rest of the
    // pipeline sees it as a normal base.
    //
    // Interfaces are included (not just classes) so that ::k::Object — and in
    // particular its virtual destructor at vtable slot 0 — is reachable via the
    // primary vtable inheritance chain from ANY root type, including abstract
    // interfaces with no by-value representation (e.g. ::k::Iterator<T>,
    // ::k::Sequence<T>). Since K's inheritance is always virtual, a class that
    // implements several such interfaces still gets exactly one shared Object
    // sub-object (existing virtual-base deduplication handles this).
    //
    // The injection only triggers when k::Object is actually reachable:
    //   - the current compilation unit defines it (module k), or
    //   - it is available through an imported module (import k;).
    // In standalone test compilations that do not import k, the injection is skipped.
    {
        bool object_available = is_type_available(_unit, "Object");

        if (object_available) {
            std::function<void(const std::vector<std::shared_ptr<element>>&)> inject_implicit_object;
            inject_implicit_object = [&](const std::vector<std::shared_ptr<element>>& children) {
                for (auto& child : children) {
                    if (auto kl = std::dynamic_pointer_cast<klass>(child)) {
                        // Both classes and interfaces get implicit Object inheritance
                        // when they have no declared base of their own.
                        if (!kl->has_bases() && !is_k_object(*kl)) {
                            kl->add_base("Object", PUBLIC);
                        }
                        // Recurse into nested aggregates
                        inject_implicit_object(kl->get_children());
                    } else if (auto st = std::dynamic_pointer_cast<aggregate>(child)) {
                        inject_implicit_object(st->get_children());
                    } else if (auto nspace = std::dynamic_pointer_cast<ns>(child)) {
                        inject_implicit_object(nspace->get_children());
                    }
                }
            };
            inject_implicit_object(root_ns->get_children());
        }
    }

    // ── Pre-pass 0b: implicit Annotation inheritance ─────────────────────────────
    // Every annotation_type that has no declared base classes (and is not
    // ::k::Annotation itself) implicitly inherits from ::k::Annotation.
    {
        bool annotation_available = is_type_available(_unit, "Annotation");

        if (annotation_available) {
            std::function<void(const std::vector<std::shared_ptr<element>>&)> inject_implicit_annotation;
            inject_implicit_annotation = [&](const std::vector<std::shared_ptr<element>>& children) {
                for (auto& child : children) {
                    if (auto ann = std::dynamic_pointer_cast<annotation_type>(child)) {
                        if (!ann->has_bases() && !is_k_annotation(*ann)) {
                            ann->add_base("Annotation", PUBLIC);
                        }
                        inject_implicit_annotation(ann->get_children());
                    } else if (auto st = std::dynamic_pointer_cast<aggregate>(child)) {
                        inject_implicit_annotation(st->get_children());
                    } else if (auto nspace = std::dynamic_pointer_cast<ns>(child)) {
                        inject_implicit_annotation(nspace->get_children());
                    }
                }
            };
            inject_implicit_annotation(root_ns->get_children());
        }
    }

    // ── Pre-pass 0c: Application class synthesis / detection ─────────────────────
    // Only for non-k modules where ::k::Application is available:
    {
        // Skip if this IS module k (Application is defined here, not consumed)
        bool is_module_k = (root_ns->get_short_name() == "k");
        bool app_base_available = !is_module_k && is_type_available(_unit, "Application");

        if (app_base_available) {
            auto existing_app = std::dynamic_pointer_cast<klass>(root_ns->get_aggregate("Application"));
            auto main_funcs   = root_ns->get_functions("main");

            if (existing_app) {
                // Phase 3: user explicitly declared class Application in this module.
                _unit._application_class            = existing_app;
                _unit._application_class_synthesized = false;
            } else if (!main_funcs.empty()) {
                // Phase 2b: synthesise a private Application class and move all main
                // overloads into it.
                auto app_class = root_ns->define_class("Application");
                app_class->set_visibility(PRIVATE);
                app_class->add_base("k::Application", PUBLIC);

                for (auto& mfn : main_funcs) {
                    root_ns->remove_function(mfn);
                    element::set_parent(app_class, mfn);
                    app_class->add_existing_function(mfn);
                }

                _unit._application_class            = app_class;
                _unit._application_class_synthesized = true;
            }
        }
    }

    // ── Pre-pass 1: resolve base names for diamond detection ────────────────────
    // We need to call compute_virtual_bases() BEFORE visit_namespace() so that
    // is_virtual is set correctly before sub-objects are injected.
    // This pre-pass only sets base_spec::base pointers (name resolution),
    // without performing any injection or other work.
    {
        std::function<void(const std::vector<std::shared_ptr<element>>&)> prepass;
        prepass = [&](const std::vector<std::shared_ptr<element>>& children) {
            for (auto& child : children) {
                if (auto st = std::dynamic_pointer_cast<aggregate>(child)) {
                    // Resolve nested aggregates first (depth-first, matches visit_structure order)
                    prepass(st->get_children());
                    // Resolve base names for this aggregate
                    for (auto& bs : st->get_bases_mutable()) {
                        if (!bs.base) { // not yet resolved
                            // Skip template base names (e.g. "Collection<T>") —
                            // they require type resolution and will be handled in visit_structure.
                            if (bs.raw_name.find('<') != std::string::npos) continue;
                            // Use the qualified/imported-aware lookup so that diamond
                            // detection sees bases declared with a namespace-qualified
                            // name (e.g. "k::Object") or reachable only through an
                            // imported KDI module — not just simple local names.
                            auto base_st = scope_lookup::lookup_structure_or_import(
                                _unit, _context, st->shared_as<element>(), bs.raw_name);
                            if (base_st) bs.base = base_st;
                            // Errors (not found, final, cross-type) will be caught properly in visit_structure
                        }
                    }
                } else if (auto nspace = std::dynamic_pointer_cast<ns>(child)) {
                    prepass(nspace->get_children());
                }
            }
        };
        prepass(_unit.get_root_namespace()->get_children());

        // Now compute virtual bases (diamond detection) on the fully pre-resolved graph
        std::vector<std::shared_ptr<aggregate>> all_structs;
        std::function<void(const std::vector<std::shared_ptr<element>>&)> collect;
        collect = [&](const std::vector<std::shared_ptr<element>>& children) {
            for (auto& child : children) {
                if (auto agg = std::dynamic_pointer_cast<aggregate>(child)) {
                    all_structs.push_back(agg);
                    collect(agg->get_children());
                } else if (auto nspace = std::dynamic_pointer_cast<ns>(child)) {
                    collect(nspace->get_children());
                }
            }
        };
        collect(_unit.get_root_namespace()->get_children());
        klass::compute_virtual_bases(all_structs);

        // ── Generic-level template diamond detection ─────────────────────────
        // compute_virtual_bases() above only sees resolved (non-'<') base edges,
        // so diamonds that exist purely within a template hierarchy — e.g.
        // Vector<T> : IndexedCollection<T>, MutableCollection<T> both deriving
        // Collection<T> — are invisible to it. Detect them here by walking base
        // raw_names among the generic template definitions and mark the matching
        // generic base_spec edges virtual, so every future instantiation is born
        // (via clone in template_instantiator) with the correct is_virtual flags
        // BEFORE any on-demand layout materialisation. Only class/interface
        // templates participate (structs never use virtual bases).
        {
            auto simple_name = [](const std::string& raw) -> std::string {
                std::string r = raw;
                if (auto lt = r.find('<'); lt != std::string::npos) r = r.substr(0, lt);
                while (!r.empty() && r.back() == ' ') r.pop_back();
                if (auto cc = r.rfind("::"); cc != std::string::npos) r = r.substr(cc + 2);
                return r;
            };
            std::unordered_map<std::string, aggregate*> tpl_by_name;
            for (auto& agg : all_structs) {
                if (!agg->is_template()) continue;
                if (!(agg->is_class() || agg->is_interface())) continue;
                tpl_by_name[agg->get_short_name()] = agg.get();
            }
            auto lookup = [&](const std::string& raw) -> aggregate* {
                auto it = tpl_by_name.find(simple_name(raw));
                return it != tpl_by_name.end() ? it->second : nullptr;
            };
            std::function<void(aggregate*, std::unordered_map<aggregate*,int>&,
                               std::unordered_set<aggregate*>&)> count_bases;
            count_bases = [&](aggregate* cur, std::unordered_map<aggregate*,int>& counts,
                              std::unordered_set<aggregate*>& on_path) {
                if (on_path.count(cur)) return; // guard against inheritance cycles
                on_path.insert(cur);
                for (auto& bs : cur->get_bases()) {
                    aggregate* base = lookup(bs.raw_name);
                    if (!base) continue;
                    counts[base]++;
                    count_bases(base, counts, on_path);
                }
                on_path.erase(cur);
            };
            std::function<void(aggregate*, const std::unordered_set<aggregate*>&,
                               std::unordered_set<aggregate*>&)> mark_edges;
            mark_edges = [&](aggregate* cur, const std::unordered_set<aggregate*>& diamonds,
                             std::unordered_set<aggregate*>& visited) {
                if (visited.count(cur)) return;
                visited.insert(cur);
                // Imported recipes carry the originating module's promoted
                // edges. A consumer must not change the layout of a shared
                // specialization in response to its own hierarchy.
                if (auto* ti = cur->get_tpl_info(); ti && !ti->origin_module_ns_fq.empty()) return;
                for (auto& bs : cur->get_bases_mutable()) {
                    aggregate* base = lookup(bs.raw_name);
                    if (!base) continue;
                    if (diamonds.count(base)) {
                        bs.is_virtual = true;
                    } else {
                        mark_edges(base, diamonds, visited);
                    }
                }
            };
            for (auto& agg : all_structs) {
                if (!agg->is_template()) continue;
                if (!(agg->is_class() || agg->is_interface())) continue;
                std::unordered_map<aggregate*,int> counts;
                std::unordered_set<aggregate*> on_path;
                count_bases(agg.get(), counts, on_path);
                std::unordered_set<aggregate*> diamonds;
                for (auto& [b, c] : counts) if (c > 1) diamonds.insert(b);
                if (diamonds.empty()) continue;
                std::unordered_set<aggregate*> visited;
                mark_edges(agg.get(), diamonds, visited);
            }
        }
    }

    // ── Pre-pass 1b: Application class validation (Phase 3) ──────────────────
    // Runs after Pre-pass 1 has resolved base_spec::base pointers, so
    // is_derived_from() below sees the fully-resolved base graph.
    if (_unit._application_class && !_unit._application_class_synthesized) {
        auto app_class = _unit._application_class;
        lex::opt_any_lexeme app_lexeme;
        if (auto ast_ad = app_class->get_ast_aggregate_decl()) app_lexeme = lex::any_lexeme{ast_ad->name};

        if (app_class->is_abstract()) {
            auto d = k::log::diagnostic::make_error(
                static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_MUST_NOT_BE_ABSTRACT),
                "'class Application' must not be abstract: it is instantiated directly as the "
                "application's entry-point object", {});
            if (app_lexeme) d.at(*app_lexeme);
            logger_relay::report(d);
            throw resolution_error(std::move(d));
        }

        auto k_application = std::dynamic_pointer_cast<aggregate>(
            scope_lookup::lookup_structure_or_import(_unit, _context, app_class->shared_as<element>(), "k::Application"));
        if (!k_application || !app_class->is_derived_from(k_application)) {
            auto d = k::log::diagnostic::make_error(
                static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_MUST_EXTEND_K_APPLICATION),
                "'class Application' must (directly or transitively) extend '::k::Application'", {});
            if (app_lexeme) d.at(*app_lexeme);
            logger_relay::report(d);
            throw resolution_error(std::move(d));
        }

        // ── Phase 4: walk the ::k::Application abstract-class chain ──────────
        // Build the chain from the outermost abstract class deriving from
        // ::k::Application (exclusive) down to the final concrete `app_class`.
        auto chain = build_application_chain(app_class, k_application);
        // build_application_chain always includes at least app_class itself.

        auto lexeme_of = [](const std::shared_ptr<klass>& k) -> lex::opt_any_lexeme {
            lex::opt_any_lexeme lx;
            if (auto ast_ad = k->get_ast_aggregate_decl()) lx = lex::any_lexeme{ast_ad->name};
            return lx;
        };

        auto raise = [&](unsigned code, const lex::opt_any_lexeme& lx,
                          const std::string& msg, const std::vector<std::string>& args = {}) {
            auto d = k::log::diagnostic::make_error(code, msg, args);
            if (lx) d.at(*lx);
            logger_relay::report(d);
            throw resolution_error(std::move(d));
        };

        std::shared_ptr<function> chain_entry_main;   // topmost declared main (codegen target)
        std::shared_ptr<function> required_main;      // signature still needed at current chain position
        bool decided = false;

        for (size_t i = 0; i < chain.size(); ++i) {
            auto& level = chain[i];
            bool is_final_level = (i + 1 == chain.size());
            auto own_mains = level->get_functions("main");

            if (!decided) {
                if (own_mains.empty()) continue; // pure pass-through, keep looking

                std::vector<std::shared_ptr<function>> stds, customs;
                for (auto& f : own_mains) {
                    if (classify_main_signature(f) != std_main_sig::NONE_STD) stds.push_back(f);
                    else customs.push_back(f);
                }
                std::vector<std::shared_ptr<function>> active_stds;
                for (auto& f : stds) if (!f->is_deleted()) active_stds.push_back(f);

                if (active_stds.size() != 1) {
                    raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_BAD_ACTIVE_MAIN_COUNT),
                        lexeme_of(level),
                        "class '{}' must leave exactly one of the four standard 'main' signatures "
                        "non-deleted to decide the application entry point; found {}",
                        {level->get_short_name(), std::to_string(active_stds.size())});
                }
                auto entry_std = active_stds.front();
                chain_entry_main = entry_std;

                if (is_final_level && main_is_implemented(entry_std)) {
                    // Phase 3 terminal case: the final concrete class directly implements
                    // its own standard 'main' with no further delegation — any custom
                    // 'main' overloads here would be meaningless (nothing to delegate to).
                    if (!customs.empty()) {
                        raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_UNEXPECTED_MAIN),
                            lexeme_of(level),
                            "class '{}' implements '{}' directly (no further chain level exists); it must "
                            "not also declare custom 'main' overload(s)",
                            {level->get_short_name(), main_sig_to_string(entry_std)});
                    }
                    decided = true;
                    continue;
                }

                if (main_is_implemented(entry_std)) {
                    // Delegating implementation: must pair with exactly one custom abstract main.
                    if (customs.size() != 1) {
                        raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_BAD_DELEGATE_COUNT),
                            lexeme_of(level),
                            "class '{}' implements '{}' as a delegating entry point, so it must also "
                            "declare exactly one custom abstract 'main' to delegate to; found {}",
                            {level->get_short_name(), main_sig_to_string(entry_std), std::to_string(customs.size())});
                    }
                    auto delegate = customs.front();
                    if (delegate->is_deleted() || !delegate->is_abstract_func()) {
                        raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_DELEGATE_NOT_ABSTRACT),
                            lexeme_of(level),
                            "class '{}': the custom 'main' delegation target '{}' must be declared 'abstract' "
                            "(no body, not deleted)",
                            {level->get_short_name(), main_sig_to_string(delegate)});
                    }
                    required_main = delegate;
                } else {
                    // entry_std left abstract: it becomes the required override for the next level.
                    if (!customs.empty()) {
                        raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_UNEXPECTED_MAIN),
                            lexeme_of(level),
                            "class '{}' leaves '{}' abstract (non-delegating); it must not also declare "
                            "custom 'main' overload(s)",
                            {level->get_short_name(), main_sig_to_string(entry_std)});
                    }
                    required_main = entry_std;
                }
                decided = true;
                if (is_final_level && !main_is_implemented(required_main)) {
                    raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_FINAL_MAIN_NOT_IMPLEMENTED),
                        app_lexeme,
                        "'class Application' must implement the required entry-point method '{}'",
                        {main_sig_to_string(required_main)});
                }
                if (is_final_level) { required_main = nullptr; }
                continue;
            }

            // required_main is set: look for its override at this level.
            std::shared_ptr<function> matching;
            std::vector<std::shared_ptr<function>> others;
            for (auto& f : own_mains) {
                if (same_main_shape(f, required_main)) matching = f;
                else others.push_back(f);
            }
            if (!matching) {
                if (!others.empty()) {
                    raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_UNEXPECTED_MAIN),
                        lexeme_of(level),
                        "class '{}' declares 'main' overload(s) that do not match the entry signature "
                        "'{}' required by an outer class in the ::k::Application chain",
                        {level->get_short_name(), main_sig_to_string(required_main)});
                }
                if (is_final_level) {
                    raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_FINAL_MAIN_NOT_IMPLEMENTED),
                        app_lexeme,
                        "'class Application' must implement the required entry-point method '{}'",
                        {main_sig_to_string(required_main)});
                }
                continue; // pass-through
            }
            if (matching->is_deleted()) {
                raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_REQUIRED_MAIN_DELETED),
                    lexeme_of(level),
                    "class '{}' marks the required entry-point method '{}' as deleted; it cannot be "
                    "deleted once selected by an outer class",
                    {level->get_short_name(), main_sig_to_string(required_main)});
            }
            if (!main_is_implemented(matching)) {
                if (!others.empty()) {
                    raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_UNEXPECTED_MAIN),
                        lexeme_of(level),
                        "class '{}' re-declares '{}' abstract; it must not also declare custom 'main' overload(s)",
                        {level->get_short_name(), main_sig_to_string(matching)});
                }
                if (is_final_level) {
                    raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_FINAL_MAIN_NOT_IMPLEMENTED),
                        app_lexeme,
                        "'class Application' must implement the required entry-point method '{}'",
                        {main_sig_to_string(required_main)});
                }
                continue; // still abstract, keep looking further down
            }
            // matching is implemented.
            if (is_final_level) {
                required_main = nullptr; // resolved
                continue;
            }
            // Intermediate class implements it: must further delegate via exactly one new abstract main.
            if (others.size() != 1) {
                raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_BAD_DELEGATE_COUNT),
                    lexeme_of(level),
                    "class '{}' implements '{}' as a delegating entry point, so it must also declare "
                    "exactly one new custom abstract 'main' to continue the chain; found {}",
                    {level->get_short_name(), main_sig_to_string(matching), std::to_string(others.size())});
            }
            auto new_delegate = others.front();
            if (new_delegate->is_deleted() || !new_delegate->is_abstract_func()) {
                raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_CHAIN_DELEGATE_NOT_ABSTRACT),
                    lexeme_of(level),
                    "class '{}': the custom 'main' delegation target '{}' must be declared 'abstract' "
                    "(no body, not deleted)",
                    {level->get_short_name(), main_sig_to_string(new_delegate)});
            }
            required_main = new_delegate;
        }

        if (!decided) {
            raise(static_cast<unsigned int>(k::diag::application_diag::ERR_APPLICATION_NO_USABLE_MAIN),
                app_lexeme,
                "'class Application' must declare exactly one usable 'main' method", {});
        }

        _unit._application_entry_main = chain_entry_main;
        // The entry call must go through virtual dispatch iff the topmost
        // declared entry-point 'main' is itself abstract (its real body lives
        // in a subclass further down the chain). If it has a body directly
        // (the "delegating implementation" case), a direct call is correct:
        // the body's own internal calls to the abstract delegate already
        // dispatch virtually per normal language semantics.
        _unit._application_entry_main_is_virtual = !main_is_implemented(chain_entry_main);
    }

    // Step 2: Visit the root namespace (recursively resolves all symbols)
    visit_namespace(*_unit.get_root_namespace());

    if (!_unit.get_annotations().empty()) {
        const auto& first = _unit.get_annotations().front();
        lex::opt_any_lexeme annotation_lexeme =
            first.ast_node ? first.ast_node->get_interest_lexeme() : std::nullopt;
        resolve_and_validate_annotations(
            _unit, *_unit.get_root_namespace(), _unit.get_unit_name().to_string(),
            annotation_lexeme, "MODULE");
    }

    // Step 3: Visit global constructor, destructor, and main functions
    visit_global_constructor_function(_unit.get_global_constructor_function());
    visit_global_destructor_function(_unit.get_global_destructor_function());
}

void type_reference_resolver::visit_unit(unit& unit)
{
    trace("[type_reference_resolver::visit_unit] begin");
    // Choose every generated copy's source form and leaf constructors before any body
    // is resolved, so no call site can bind to a form that is changed afterwards.
    plan_unit_generated_copies();
    visit_namespace(*_unit.get_root_namespace());

    // Late declaration resolution can append signature-only dependencies to an
    // imported namespace whose body walk has finished. Drain those bodies before
    // leaving this pass; their already-resolved signatures cannot trigger catch-up.
    // Planning a late generated copy can itself instantiate declarations, so
    // both run to a joint fixed point.
    do {
    for (;;) {
        std::vector<std::shared_ptr<aggregate>> pending;
        auto collect = [&](auto&& self, const auto& scope) -> void {
            for (const auto& child : scope.get_children()) {
                if (auto nested_ns = std::dynamic_pointer_cast<ns>(child)) {
                    self(self, *nested_ns);
                } else if (auto agg = std::dynamic_pointer_cast<aggregate>(child)) {
                    if (agg->is_template() || agg->is_imported()) continue;
                    if (agg->is_instantiation() && !_resolved_instantiations.contains(agg.get())
                        && std::any_of(agg->get_children().begin(), agg->get_children().end(),
                            [&](const auto& member) {
                                auto fn = std::dynamic_pointer_cast<function>(member);
                                return fn && !fn->is_template() && !fn->is_deleted()
                                    && !_resolved_functions.contains(fn.get());
                            })) {
                        pending.push_back(agg);
                    }
                    self(self, *agg);
                }
            }
        };
        collect(collect, *_unit.get_root_namespace());
        if (pending.empty()) break;
        // Resolution can append more declarations, so visit a separate worklist
        // and rescan until no unvisited concrete bodies remain.
        for (const auto& agg : pending) resolve_instantiated_aggregate(*agg);
    }
    } while ([&] {
        const bool flushed = flush_deferred_plan_work();
        const bool planned = plan_unit_generated_copies();
        return flushed || planned;
    }());

    // Compute unified initialization/finalization order over all static constructors
    // and global variables, resolving cross-dependencies.
    init_order_resolver order_resolver(_log, _context, _unit);
    order_resolver.resolve();

    visit_global_constructor_function(_unit.get_global_constructor_function());
    visit_global_destructor_function(_unit.get_global_destructor_function());

    std::shared_ptr<function> main_fn = unit.get_root_namespace()->get_function("main");
    if (!main_fn && unit._application_class) {
        // main() may have been moved into the (synthesised or user-declared)
        // Application class — look it up there instead.
        // Phase 4: if the Application class sits atop an abstract
        // ::k::Application chain, use the chain-derived entry point (the
        // topmost declared standard 'main' overload) instead of blindly
        // picking the first function named "main" directly on the final
        // class (which, in a chain, is very likely a different, non-entry
        // overload).
        main_fn = unit._application_entry_main
            ? unit._application_entry_main
            : unit._application_class->get_function("main");
    }
    if (main_fn) {
        if (auto main_func = unit.generate_main_function(main_fn)) {
            visit_global_main_function(*main_func);
        }
    }
}

/**
 * First-pass IR generation: emit all declarations (globals, functions, vtables).
 *
 * Steps:
 *   1. Set LLVM module metadata (target triple, data layout).
 *   2. Visit root namespace to emit all function/variable declarations.
 *   3. Emit vtable stubs for polymorphic classes.
 *   4. Emit redirect aliases for forwarded functions.
 *   5. Emit global constructor/destructor/main function declarations.
 */
void declaration_generator::visit_unit(unit &unit) {
    trace("[declaration_generator::visit_unit] begin");
    visit_namespace(*_unit.get_root_namespace());

    visit_global_constructor_function(_unit.get_global_constructor_function());
    visit_global_destructor_function(_unit.get_global_destructor_function());

    if (unit._global_main_func) {
        visit_global_main_function(*unit._global_main_func);
    }

    // Step 1: Set LLVM module metadata (target triple, data layout)
    // ── Emit LLVM declarations for all imported entities ──────────────────
    // Native prototypes must agree with the resolved raw-C model. Unmarked
    // legacy and K declarations retain the previous type-derived fallback.

    auto normalize_prototype = [](const std::string& text) {
        std::string result;
        bool quoted = false, escaped = false, pending_space = false;
        for (unsigned char ch : text) {
            if (!quoted && std::isspace(ch)) {
                pending_space = !result.empty();
                continue;
            }
            if (pending_space) result += ' ';
            pending_space = false;
            result += static_cast<char>(ch);
            if (quoted && escaped) escaped = false;
            else if (quoted && ch == '\\') escaped = true;
            else if (ch == '"') quoted = !quoted;
        }
        return result;
    };

    auto declare_imported_fn = [&](const std::shared_ptr<function>& fn,
                                   const std::string& llvm_def,
                                   const std::string& mangled) {
        // Registration is per source declaration: a shared native entry found
        // by symbol name must not skip a re-export's own binding.
        if (_context->_functions.contains(fn)) return;
        if (fn->is_extern()) {
            auto fail = [&](const std::string& reason) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_KDI_NATIVE_ABI_UNPROVEN),
                    fn->get_first_lexeme(),
                    "Cannot establish native ABI for imported function '{}' (symbol '{}'): {}",
                    {fn->get_fq_name(), mangled, reason});
            };
            if (llvm_def.empty() || mangled.empty()) {
                fail("missing LLVM prototype or symbol");
                return;
            }
            std::vector<llvm::Type*> parameters;
            for (const auto& param : fn->parameters()) {
                auto* type = _context->get_llvm_type(param->get_type());
                if (!type || !llvm::FunctionType::isValidArgumentType(type) || !type->isSized()) {
                    fail("parameter has no valid LLVM ABI type");
                    return;
                }
                parameters.push_back(type);
            }
            auto* result = fn->get_return_type()
                ? _context->get_llvm_type(fn->get_return_type())
                : llvm::Type::getVoidTy(**_context);
            if (!result || !llvm::FunctionType::isValidReturnType(result)
                || (!result->isVoidTy() && !result->isSized())) {
                fail("return type has no valid LLVM ABI type");
                return;
            }
            auto* expected = llvm::FunctionType::get(result, parameters, false);
            llvm::Function* declared = nullptr;
            try {
                declared = _context->declare_llvm_function_from_def(llvm_def, mangled, true);
            } catch (const std::exception& error) {
                fail(error.what());
                return;
            }
            if (declared) {
                if (declared->getFunctionType() != expected) {
                    fail("LLVM prototype disagrees with the resolved KDI signature");
                    return;
                }
                _context->_functions[fn] = declared;
                return;
            }

            llvm::Module candidate_module("<kdi-native-model>", **_context);
            auto* candidate = llvm::Function::Create(expected, llvm::Function::ExternalLinkage,
                                                      mangled, candidate_module);
            std::string printed;
            llvm::raw_string_ostream stream(printed);
            candidate->print(stream, nullptr, false, true);
            stream.flush();
            if (normalize_prototype(printed) != normalize_prototype(llvm_def)) {
                fail("LLVM prototype could not be parsed or proven equivalent to the resolved signature");
                return;
            }
            if (auto* named = _context->_module->getNamedValue(mangled)) {
                declared = llvm::dyn_cast<llvm::Function>(named);
                if (!declared || declared->getFunctionType() != expected
                    || declared->getCallingConv() != llvm::CallingConv::C
                    || declared->getAttributes() != candidate->getAttributes()) {
                    fail("symbol has an incompatible existing LLVM declaration");
                    return;
                }
            } else {
                declared = llvm::Function::Create(expected, llvm::Function::ExternalLinkage,
                                                  mangled, *_context->_module);
            }
            _context->_functions[fn] = declared;
            return;
        }
        if (!llvm_def.empty() && !mangled.empty()) {
            auto* llvm_fn = _context->declare_llvm_function_from_def(llvm_def, mangled);
            if (llvm_fn) {
                // A shared entry does not identify its source declaration:
                // re-exports retain independent defaults and receiver bindings.
                _context->_functions[fn] = llvm_fn;
                return;
            }
            if (has_redirect_contract(*fn)) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F01B),
                    fn->get_first_lexeme(),
                    "Cannot declare imported redirect '{}' from provider prototype '{}'",
                    {fn->get_fq_name(), mangled});
            }
        }
        // Fallback: derive signature from K types (old path). A provider symbol that is
        // already declared must never be silently auto-renamed to a symbol nobody exports.
        auto* occupied = mangled.empty() ? nullptr : _context->_module->getNamedValue(mangled);
        fn->accept(*this);
        if (occupied) {
            if (auto declared = _context->_functions.find(fn);
                declared != _context->_functions.end() && declared->second != occupied) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::ERR_DUPLICATE_MANGLED_NAME),
                    fn->get_first_lexeme(),
                    "Imported symbol '{0}' for '{1}' collides with another declaration and its "
                    "provider metadata does not identify a distinct body",
                    {mangled, fn->get_fq_name()});
            }
        }
    };

    // imported_function
    for (const auto& [descriptor, fn] : unit.get_imported_functions()) {
        const auto* kfn = fn->get_kdi_function();
        declare_imported_fn(fn,
            kfn ? kfn->llvm_def : "",
            kfn ? kfn->mangled_name : "");
    }

    // imported_aggregate: constructors, destructor, methods
    for (const auto& [fq, agg] : unit.get_imported_aggregates()) {
        const auto* kdi_agg = agg->get_kdi_aggregate();

        // Constructors
        for (size_t i = 0; i < agg->constructors().size(); ++i) {
            const auto& ic = agg->constructors()[i];
            std::string def, mng;
            if (kdi_agg && i < kdi_agg->constructors.size()) {
                def = kdi_agg->constructors[i].llvm_def;
                mng = kdi_agg->constructors[i].mangled_name;
            }
            declare_imported_fn(ic, def, mng);
        }
        // Destructor
        if (auto id = agg->get_destructor()) {
            std::string def, mng;
            if (kdi_agg && kdi_agg->destructor.has_value()) {
                def = kdi_agg->destructor->llvm_def;
                mng = kdi_agg->destructor->mangled_name;
            }
            declare_imported_fn(id, def, mng);
        }
        // Methods
        size_t method_idx = 0;
        for (const auto& child : agg->get_children()) {
            if (auto im = std::dynamic_pointer_cast<imported_method>(child)) {
                const kdi::kdi_method* km = im->get_kdi_method();
                declare_imported_fn(im,
                    km ? km->llvm_def : "",
                    km ? km->mangled_name : "");
                ++method_idx;
            } else if (auto fn = std::dynamic_pointer_cast<function>(child);
                       fn && fn->is_instantiation() && !fn->is_external()) {
                // A classic member recipe belongs to the imported host, but its
                // concrete body and ODR declaration belong to this compilation.
                if (!_context->lookup_llvm_function(fn)) fn->accept(*this);
            }
        }
    }

    // imported_variable — emit ExternalLinkage GlobalVariable with no initialiser
    for (const auto& [mangled, var] : unit.get_imported_variables()) {
        if (!var || !var->get_type()) continue;
        auto llvm_type = _context->get_llvm_type(var->get_type());
        if (!llvm_type) continue;
        if (_context->_module->getGlobalVariable(var->get_mangled_name())) continue;
        auto* gv = new llvm::GlobalVariable(
            *_context->_module,
            llvm_type,
            /*isConstant=*/false,
            llvm::GlobalValue::ExternalLinkage,
            /*Initializer=*/nullptr,
            var->get_mangled_name());
        _context->_global_vars.insert({var, gv});
    }

    // Step 2: Visit root namespace to emit all function/variable declarations
    // ── Emit GlobalAlias for redirected functions ─────────────────────────
    // After all normal function declarations are emitted, create LLVM
    // GlobalAlias entries for redirected functions pointing to their
    // resolved targets.
    emit_redirect_aliases(*_unit.get_root_namespace());

    // Step 3: Emit vtable stubs for polymorphic classes
    // ── Emit Unit RTTI global (::k::Unit instance) ──────────────────────────
    // Only emit when libk is available (Unit is a class from module k).
    // Layout: { ptr __vptr__, ptr __vptr_Object__, ptr name, ptr fullName,
    //           ptr functions, ptr rootNamespace, ptr types, ptr annotations }
    // K implicitly adds Object as a base class for all classes, so Unit
    // has an Object sub-object at field 1.
    // All fields except name and fullName are null placeholders; patched in
    // implementation_generator::visit_unit.
    {
        bool has_libk = _unit.get_unit_name().to_string() == "k"
                     || _unit.find_import(k::name("k")) != nullptr;
        if (!has_libk) {
            for (const auto& tdep : _unit.get_transitive_kdis()) {
                if (tdep && tdep->header.module_name == "k") { has_libk = true; break; }
            }
        }
        if (has_libk) {
        llvm::LLVMContext& llvm_ctx = **_context;
        llvm::Type* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
        llvm::Type* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);

        // Step 4: Emit redirect aliases for forwarded functions
        std::string unit_rtti_struct_name = "__rtti_unit_" + _unit.get_unit_name().to_string() + "__";
        std::vector<llvm::Type*> unit_rtti_fields = {
            ptr_ty,     // __vptr__
            ptr_ty,     // __vptr_Object__ (Object base sub-object)
            ptr_ty,     // name
            ptr_ty,     // fullName
            ptr_ty,     // functions
            ptr_ty,     // rootNamespace
            ptr_ty,     // types
            ptr_ty      // annotations
        };
        llvm::StructType* unit_rtti_llvm_type = llvm::StructType::create(
            llvm_ctx, unit_rtti_fields, unit_rtti_struct_name);

        // Step 5: Emit global constructor/destructor/main function declarations
        std::string unit_rtti_name = mangler::mangle_rtti_unit(_unit.get_unit_name());

        // Helper: emit a K-sized-array string constant { i32 size, [N x i8] data }.
        auto make_name_gv = [&](const std::string& str, const std::string& suffix) -> llvm::Constant* {
            uint32_t len = static_cast<uint32_t>(str.size() + 1);
            // char is UTF-32: emit the name as [N x i32] code points (ASCII identifiers).
            std::vector<uint32_t> name_u32;
            for (unsigned char name_ch : str) name_u32.push_back(name_ch);
            name_u32.push_back(0); // null terminator
            llvm::Constant* str_data = llvm::ConstantDataArray::get(llvm_ctx, name_u32);
            llvm::StructType* str_struct_ty = llvm::StructType::get(
                llvm_ctx, {i32_ty, str_data->getType()}, /*isPacked=*/false);
            llvm::Constant* str_struct_init = llvm::ConstantStruct::get(
                str_struct_ty,
                {llvm::ConstantInt::get(i32_ty, len), str_data});
            auto* gv = new llvm::GlobalVariable(
                _context->module(), str_struct_ty,
                true, llvm::GlobalValue::PrivateLinkage,
                str_struct_init, unit_rtti_name + suffix);
            gv->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
            return gv;
        };

        std::string unit_short_name = _unit.get_root_namespace()->get_short_name();
        std::string unit_fq_name = "::" + unit_short_name;

        llvm::Constant* name_cstr = make_name_gv(unit_short_name, "_name");
        llvm::Constant* fullname_cstr = make_name_gv(unit_fq_name, "_fullname");

        llvm::Constant* null_ptr = llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_ty));
        std::vector<llvm::Constant*> unit_rtti_init = {
            null_ptr,       // field 0: __vptr__         → patched later
            null_ptr,       // field 1: __vptr_Object__  (null — no Object dispatch needed)
            name_cstr,      // field 2: name
            fullname_cstr,  // field 3: fullName
            null_ptr,       // field 4: functions        → patched later
            null_ptr,       // field 5: rootNamespace    → patched later
            null_ptr,       // field 6: types            → patched later
            null_ptr        // field 7: annotations      → patched later
        };
        llvm::Constant* unit_rtti_const = llvm::ConstantStruct::get(unit_rtti_llvm_type, unit_rtti_init);
        new llvm::GlobalVariable(
            _context->module(), unit_rtti_llvm_type,
            /*isConstant=*/false,  // mutable for patching, made constant after
            llvm::GlobalValue::ExternalLinkage,
            unit_rtti_const, unit_rtti_name);
        }  // if (has_libk)
    }
}

void declaration_generator::emit_redirect_aliases(ns& nspc) {
    for (auto& child : nspc.get_children()) {
        if (auto fn = std::dynamic_pointer_cast<function>(child)) {
            emit_redirect_alias(*fn);
        } else if (auto agg = std::dynamic_pointer_cast<aggregate>(child)) {
            emit_redirect_aliases_from_aggregate(*agg);
        } else if (auto child_ns = std::dynamic_pointer_cast<ns>(child)) {
            emit_redirect_aliases(*child_ns);
        }
    }
}

void declaration_generator::emit_redirect_aliases_from_aggregate(aggregate& agg) {
    for (auto& fn : agg.functions()) {
        emit_redirect_alias(*fn);
    }
    // Recurse into nested aggregates
    for (auto& [name, nested] : agg.aggregates()) {
        emit_redirect_aliases_from_aggregate(*nested);
    }
}

void declaration_generator::emit_redirect_alias(function& fn) {
    if (!fn.is_redirected()) return;
    auto target = fn.get_redirect_target();
    if (!target) return;

    // Find the LLVM function for the target
    auto target_it = _context->_functions.find(target);
    if (target_it == _context->_functions.end()) {
        throw std::runtime_error("Redirect target has no LLVM declaration: " + target->get_fq_name());
    }
    llvm::Function* target_llvm = target_it->second;

    // An imported entry already names the provider's data alias. ELF aliases
    // cannot target an external declaration; preserve that linkage identity.
    if (!implementation_provider_is_external(fn)) {
        llvm::GlobalAlias::create(
            target_llvm->getValueType(),
            target_llvm->getAddressSpace(),
            llvm::GlobalValue::ExternalLinkage,
            fn.get_mangled_name(),
            target_llvm,
            _context->_module.get());
    }

    // Register in the context so the alias can be found by symbol name
    _context->_functions.insert({fn.shared_as<k::model::function>(), target_llvm});
}

/**
 * Second-pass IR generation: emit all function implementations and global initializers.
 *
 * Steps:
 *   1. Visit root namespace to emit all function bodies.
 *   2. Fill vtables with resolved function pointers.
 *   3. Emit global variable initializers.
 *   4. Emit global constructor, destructor, and main function bodies.
 */
void implementation_generator::visit_unit(unit &unit) {
    trace("[implementation_generator::visit_unit] begin");
    // Step 1: Visit root namespace to emit all function bodies
    visit_namespace(*_unit.get_root_namespace());

    // Imported hosts are not traversed by the namespace walk. Only their locally
    // instantiated methods have bodies here; original imported methods stay external.
    for (const auto& [fq, agg] : unit.get_imported_aggregates()) {
        if (agg) visit_aggregate(*agg);
    }

    visit_global_constructor_function(_unit.get_global_constructor_function());
    visit_global_destructor_function(_unit.get_global_destructor_function());

    if (unit._global_main_func) {
        visit_global_main_function(*unit._global_main_func);
    }

    // ── Patch Unit RTTI global with Function descriptors ────────────────────
    // Collect all public non-member functions from the unit, emit Function RTTI
    // globals for each, and patch the Unit RTTI global.
    {
        std::string unit_rtti_name = mangler::mangle_rtti_unit(_unit.get_unit_name());
        auto* unit_rtti_gv = _context->module().getNamedGlobal(unit_rtti_name);
        if (unit_rtti_gv) {
            llvm::LLVMContext& llvm_ctx = **_context;
            llvm::Type* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
            llvm::Type* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);
            llvm::Constant* null_ptr = llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_ty));

            // Look up ::k::Unit vtable symbol
            std::string unit_vtable_name = "_KTVN1k4UnitE";
            llvm::Constant* unit_vt = _context->module().getNamedGlobal(unit_vtable_name);
            if (!unit_vt) {
                bool has_libk = _unit.get_unit_name().to_string() == "k"
                             || _unit.find_import(k::name("k")) != nullptr;
                if (!has_libk) {
                    for (const auto& tdep : _unit.get_transitive_kdis()) {
                        if (tdep && tdep->header.module_name == "k") { has_libk = true; break; }
                    }
                }
                if (has_libk) {
                    unit_vt = new llvm::GlobalVariable(
                        _context->module(), ptr_ty,
                        true, llvm::GlobalValue::ExternalLinkage,
                        nullptr, unit_vtable_name);
                }
            }

            // Look up ::k::Function vtable symbol
            std::string func_vtable_name = "_KTVN1k8FunctionE";
            llvm::Constant* func_vt = _context->module().getNamedGlobal(func_vtable_name);
            if (!func_vt) {
                bool has_libk = _unit.get_unit_name().to_string() == "k"
                             || _unit.find_import(k::name("k")) != nullptr;
                if (!has_libk) {
                    for (const auto& tdep : _unit.get_transitive_kdis()) {
                        if (tdep && tdep->header.module_name == "k") { has_libk = true; break; }
                    }
                }
                if (has_libk) {
                    func_vt = new llvm::GlobalVariable(
                        _context->module(), ptr_ty,
                        true, llvm::GlobalValue::ExternalLinkage,
                        nullptr, func_vtable_name);
                }
            }

            llvm::Constant* func_vt_or_null = func_vt ? func_vt : null_ptr;

            // Look up ::k::Parameter vtable symbol
            std::string param_vtable_name = "_KTVN1k9ParameterE";
            llvm::Constant* param_vt = _context->module().getNamedGlobal(param_vtable_name);
            if (!param_vt) {
                bool has_libk = _unit.get_unit_name().to_string() == "k"
                             || _unit.find_import(k::name("k")) != nullptr;
                if (!has_libk) {
                    for (const auto& tdep : _unit.get_transitive_kdis()) {
                        if (tdep && tdep->header.module_name == "k") { has_libk = true; break; }
                    }
                }
                if (has_libk) {
                    param_vt = new llvm::GlobalVariable(
                        _context->module(), ptr_ty,
                        true, llvm::GlobalValue::ExternalLinkage,
                        nullptr, param_vtable_name);
                }
            }
            llvm::Constant* param_vt_or_null = param_vt ? param_vt : null_ptr;

            // Helper: emit a Parameter RTTI global for a single parameter
            auto make_param_rtti = [&](const std::shared_ptr<k::model::parameter>& param,
                                       const std::string& prefix, size_t idx) -> llvm::Constant* {
                std::string param_name_str = param->get_short_name();
                uint32_t len = static_cast<uint32_t>(param_name_str.size() + 1);
                // char is UTF-32: emit the name as [N x i32] code points (ASCII identifiers).
                std::vector<uint32_t> name_u32;
                for (unsigned char name_ch : param_name_str) name_u32.push_back(name_ch);
                name_u32.push_back(0); // null terminator
                llvm::Constant* str_data = llvm::ConstantDataArray::get(llvm_ctx, name_u32);
                llvm::StructType* str_struct_ty = llvm::StructType::get(
                    llvm_ctx, {i32_ty, str_data->getType()}, /*isPacked=*/false);
                llvm::Constant* str_struct_init = llvm::ConstantStruct::get(
                    str_struct_ty,
                    {llvm::ConstantInt::get(i32_ty, len), str_data});
                auto* name_gv = new llvm::GlobalVariable(
                    _context->module(), str_struct_ty,
                    true, llvm::GlobalValue::PrivateLinkage,
                    str_struct_init, prefix + "_param" + std::to_string(idx) + "_name");
                name_gv->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);

                // Parameter struct: { ptr vptr, ptr vptr_Object, ptr name, ptr annotations }
                llvm::StructType* param_rtti_type = llvm::StructType::get(
                    llvm_ctx, {ptr_ty, ptr_ty, ptr_ty, ptr_ty}, /*isPacked=*/false);
                std::vector<llvm::Constant*> param_init = {
                    param_vt_or_null,  // __vptr__ (Parameter primary vtable)
                    null_ptr,          // __vptr_Object__ (null)
                    name_gv,           // name
                    materialize_annotation_array(
                        *param, _context, _unit,
                        prefix + "_param" + std::to_string(idx),
                        nullptr)
                };
                llvm::Constant* param_const = llvm::ConstantStruct::get(param_rtti_type, param_init);
                auto* param_gv = new llvm::GlobalVariable(
                    _context->module(), param_rtti_type,
                    /*isConstant=*/true,
                    llvm::GlobalValue::PrivateLinkage,
                    param_const, prefix + "_param" + std::to_string(idx));
                param_gv->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
                return param_gv;
            };

            // Helper: emit a Function RTTI global for a free function
            auto make_func_rtti = [&](const std::shared_ptr<k::model::function>& fn) -> llvm::Constant* {
                std::string fn_rtti_name = mangler::mangle_rtti_function(fn->get_name());

                auto make_name_gv_fn = [&](const std::string& str, const std::string& suffix) -> llvm::Constant* {
                    uint32_t len = static_cast<uint32_t>(str.size() + 1);
                    // char is UTF-32: emit the name as [N x i32] code points (ASCII identifiers).
                    std::vector<uint32_t> name_u32;
                    for (unsigned char name_ch : str) name_u32.push_back(name_ch);
                    name_u32.push_back(0); // null terminator
                    llvm::Constant* str_data = llvm::ConstantDataArray::get(llvm_ctx, name_u32);
                    llvm::StructType* str_struct_ty = llvm::StructType::get(
                        llvm_ctx, {i32_ty, str_data->getType()}, /*isPacked=*/false);
                    llvm::Constant* str_struct_init = llvm::ConstantStruct::get(
                        str_struct_ty,
                        {llvm::ConstantInt::get(i32_ty, len), str_data});
                    auto* gv = new llvm::GlobalVariable(
                        _context->module(), str_struct_ty,
                        true, llvm::GlobalValue::PrivateLinkage,
                        str_struct_init, fn_rtti_name + suffix);
                    gv->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
                    return gv;
                };

                llvm::Constant* fn_name_gv    = make_name_gv_fn(fn->get_short_name(), "_name");
                llvm::Constant* fn_fullname_gv = make_name_gv_fn(fn->get_fq_name(), "_fullname");

                // Flags: bits 0-1 = visibility (always 0=PUBLIC here), bit 2 = is_static, bit 3 = is_member (0)
                uint32_t fn_flags = 0;  // PUBLIC, not member
                if (fn->is_static()) fn_flags |= 4;
                // is_member = false for free functions (bit 3 = 0)

                // Build parameter RTTI array
                std::vector<llvm::Constant*> fn_param_ptrs;
                {
                    size_t idx = 0;
                    for (auto& p : fn->parameters()) {
                        if (!p) continue;
                        fn_param_ptrs.push_back(make_param_rtti(p, fn_rtti_name, idx));
                        ++idx;
                    }
                }
                llvm::Constant* fn_params_gv = null_ptr;
                if (!fn_param_ptrs.empty()) {
                    uint32_t count = static_cast<uint32_t>(fn_param_ptrs.size());
                    llvm::ArrayType* arr_ty = llvm::ArrayType::get(ptr_ty, count);
                    llvm::StructType* karr_ty = llvm::StructType::get(llvm_ctx, {i32_ty, arr_ty}, /*isPacked=*/false);
                    llvm::Constant* arr_data = llvm::ConstantArray::get(arr_ty, fn_param_ptrs);
                    llvm::Constant* karr_init = llvm::ConstantStruct::get(karr_ty, {
                        llvm::ConstantInt::get(i32_ty, count), arr_data
                    });
                    auto* gv = new llvm::GlobalVariable(
                        _context->module(), karr_ty,
                        true, llvm::GlobalValue::PrivateLinkage,
                        karr_init, fn_rtti_name + "_parameters");
                    gv->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
                    fn_params_gv = gv;
                }

                // Build the Function struct: { ptr vptr, ptr vptr_Object, ptr name, ptr fullName, ptr owner, i32 flags, ptr annotations, ptr parameters }
                // K implicitly adds Object as a base class for all classes, so Function
                // has an Object sub-object at field 1 (containing the Object vptr).
                llvm::StructType* fn_rtti_type = llvm::StructType::get(
                    llvm_ctx, {ptr_ty, ptr_ty, ptr_ty, ptr_ty, ptr_ty, i32_ty, ptr_ty, ptr_ty}, /*isPacked=*/false);
                std::vector<llvm::Constant*> fn_init = {
                    func_vt_or_null,                       // __vptr__ (Function primary vtable)
                    null_ptr,                              // __vptr_Object__ (Object sub-object; null — no Object dispatch needed)
                    fn_name_gv,                            // name
                    fn_fullname_gv,                        // fullName
                    null_ptr,                              // owner (null for free functions)
                    llvm::ConstantInt::get(i32_ty, fn_flags),  // flags
                    materialize_annotation_array(*fn, _context, _unit, fn_rtti_name),
                    fn_params_gv                           // parameters
                };
                llvm::Constant* fn_const = llvm::ConstantStruct::get(fn_rtti_type, fn_init);
                auto* fn_gv = new llvm::GlobalVariable(
                    _context->module(), fn_rtti_type,
                    /*isConstant=*/true,
                    // Private: free-function RTTI reflection descriptors are referenced
                    // only by baked pointers in this module's unit RTTI (never looked up
                    // by mangled name). Module-local linkage avoids strong-symbol
                    // collisions when modules that re-emit the same descriptors are
                    // statically linked (mirrors the member-function descriptors).
                    llvm::GlobalValue::PrivateLinkage,
                    fn_const, fn_rtti_name);
                fn_gv->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
                return fn_gv;
            };

            auto make_ptr_array = [&](const std::string& symbol,
                                      const std::vector<llvm::Constant*>& values) -> llvm::Constant* {
                if (values.empty()) return null_ptr;
                uint32_t count = static_cast<uint32_t>(values.size());
                llvm::ArrayType* array_type = llvm::ArrayType::get(ptr_ty, count);
                llvm::StructType* karray_type = llvm::StructType::get(
                    llvm_ctx, {i32_ty, array_type}, /*isPacked=*/false);
                llvm::Constant* array_data = llvm::ConstantArray::get(array_type, values);
                llvm::Constant* initializer = llvm::ConstantStruct::get(karray_type, {
                    llvm::ConstantInt::get(i32_ty, count), array_data
                });
                auto* global = new llvm::GlobalVariable(
                    _context->module(), karray_type, true,
                    llvm::GlobalValue::PrivateLinkage, initializer, symbol);
                global->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
                return global;
            };

            auto make_namespace_name = [&](const std::string& str,
                                           const std::string& suffix) -> llvm::Constant* {
                uint32_t length = static_cast<uint32_t>(str.size() + 1);
                std::vector<uint32_t> codepoints;
                codepoints.reserve(length);
                for (unsigned char ch : str) codepoints.push_back(ch);
                codepoints.push_back(0);
                llvm::Constant* data = llvm::ConstantDataArray::get(llvm_ctx, codepoints);
                llvm::StructType* string_type = llvm::StructType::get(
                    llvm_ctx, {i32_ty, data->getType()}, /*isPacked=*/false);
                llvm::Constant* initializer = llvm::ConstantStruct::get(string_type, {
                    llvm::ConstantInt::get(i32_ty, length), data
                });
                auto* global = new llvm::GlobalVariable(
                    _context->module(), string_type, true,
                    llvm::GlobalValue::PrivateLinkage, initializer, suffix);
                global->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
                return global;
            };

            std::unordered_map<const k::model::function*, llvm::Constant*> function_rtti;

            // Step 2: Fill vtables with resolved function pointers
            // Recursively collect public non-member functions from namespaces
            std::vector<llvm::Constant*> fn_ptrs;
            std::function<void(const k::model::ns&)> collect_ns_functions;
            collect_ns_functions = [&](const k::model::ns& nspc) {
                for (auto& fn : const_cast<k::model::ns&>(nspc).functions()) {
                    if (!fn) continue;
                    if (fn->get_visibility() != PUBLIC) continue;
                    if (fn->is_compiler_generated()) continue;
                    if (std::dynamic_pointer_cast<k::model::imported_function>(fn)) continue;
                    if (!fn->get_ast_function_decl()) continue;
                    // Only non-member functions (defined at namespace level, not inside aggregates)
                    if (fn->is_member()) continue;

                    // Step 3: Emit global variable initializers
                    llvm::Constant* fn_gv = make_func_rtti(fn);
                    if (fn_gv) {
                        function_rtti.emplace(fn.get(), fn_gv);
                        fn_ptrs.push_back(fn_gv);
                    }
                }
                // Recurse into child namespaces
                for (auto& child : const_cast<k::model::ns&>(nspc).get_children()) {
                    if (auto child_ns = std::dynamic_pointer_cast<k::model::ns>(child)) {
                        if (!child_ns->get_ast_namespace_decl()) continue;
                        collect_ns_functions(*child_ns);
                    }
                }
            };
            collect_ns_functions(*_unit.get_root_namespace());

            // Step 4: Emit global constructor, destructor, and main function bodies
            // Build K-array of function pointers
            llvm::Constant* functions_gv = null_ptr;
            if (!fn_ptrs.empty()) {
                uint32_t count = static_cast<uint32_t>(fn_ptrs.size());
                llvm::ArrayType* arr_ty = llvm::ArrayType::get(ptr_ty, count);
                llvm::StructType* karr_ty = llvm::StructType::get(llvm_ctx, {i32_ty, arr_ty}, /*isPacked=*/false);
                llvm::Constant* arr_data = llvm::ConstantArray::get(arr_ty, fn_ptrs);
                llvm::Constant* karr_init = llvm::ConstantStruct::get(karr_ty, {
                    llvm::ConstantInt::get(i32_ty, count), arr_data
                });
                auto* gv = new llvm::GlobalVariable(
                    _context->module(), karr_ty,
                    true, llvm::GlobalValue::PrivateLinkage,
                    karr_init, unit_rtti_name + "_functions");
                gv->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
                functions_gv = gv;
            }

            // Build one immutable descriptor for every namespace owned by this
            // compiler model unit. Imported namespaces are not model children.
            auto* namespace_vtable = _context->module().getNamedGlobal("_KTVN1k9NamespaceE");
            if (!namespace_vtable) {
                namespace_vtable = new llvm::GlobalVariable(
                    _context->module(), ptr_ty, true,
                    llvm::GlobalValue::ExternalLinkage, nullptr, "_KTVN1k9NamespaceE");
            }

            llvm::StructType* namespace_type = llvm::StructType::get(
                llvm_ctx, {ptr_ty, ptr_ty, ptr_ty, ptr_ty, ptr_ty,
                           ptr_ty, ptr_ty, ptr_ty, ptr_ty, ptr_ty}, /*isPacked=*/false);
            std::unordered_map<const k::model::ns*, llvm::GlobalVariable*> namespace_globals;
            std::unordered_map<const k::model::ns*, std::vector<const k::model::ns*>> child_namespaces;
            std::unordered_map<const k::model::ns*, std::vector<llvm::Constant*>> namespace_types;
            std::unordered_map<const k::model::ns*, std::vector<llvm::Constant*>> namespace_functions;

            auto namespace_symbol = [](const k::model::ns& nspc) {
                std::string encoded = nspc.get_name().to_string();
                for (char& ch : encoded) {
                    if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
                }
                return "__rtti_namespace_" + encoded + "__";
            };

            std::function<void(const k::model::ns&, llvm::Constant*)> declare_namespace;
            declare_namespace = [&](const k::model::ns& nspc, llvm::Constant* parent) {
                const std::string local_name = nspc.is_root() ? "" : nspc.get_short_name();
                const std::string full_name = nspc.is_root() ? "" : nspc.get_fq_name();
                llvm::Constant* name_global =
                    make_namespace_name(local_name, namespace_symbol(nspc) + "_name");
                llvm::Constant* full_name_global =
                    make_namespace_name(full_name, namespace_symbol(nspc) + "_fullname");
                llvm::Constant* initializer = llvm::ConstantStruct::get(namespace_type, {
                    namespace_vtable, null_ptr, name_global, full_name_global, parent,
                    unit_rtti_gv, null_ptr, null_ptr, null_ptr, null_ptr
                });
                auto* global = new llvm::GlobalVariable(
                    _context->module(), namespace_type, false,
                    llvm::GlobalValue::PrivateLinkage, initializer, namespace_symbol(nspc));
                namespace_globals.emplace(&nspc, global);

                std::vector<const k::model::ns*> children;
                for (const auto& child : nspc.get_children()) {
                    if (auto child_ns = std::dynamic_pointer_cast<k::model::ns>(child)) {
                        if (!child_ns->get_ast_namespace_decl()) continue;
                        children.push_back(child_ns.get());
                        declare_namespace(*child_ns, global);
                    }
                }
                child_namespaces.emplace(&nspc, std::move(children));

                std::vector<llvm::Constant*> types;
                for (const auto& [name, aggregate] : nspc.aggregates()) {
                    if (!aggregate || aggregate->is_imported() || aggregate->is_template()) continue;
                    if (!aggregate->is_class() && !aggregate->is_interface()
                        && !aggregate->is_annotation()) continue;
                    const std::string rtti_name = mangler::mangle_rtti(aggregate->get_name());
                    llvm::Constant* descriptor = _context->module().getNamedGlobal(rtti_name);
                    if (!descriptor) {
                        descriptor = new llvm::GlobalVariable(
                            _context->module(), ptr_ty, true,
                            llvm::GlobalValue::ExternalLinkage, nullptr, rtti_name);
                    }
                    types.push_back(descriptor);
                }
                namespace_types.emplace(&nspc, std::move(types));

                std::vector<llvm::Constant*> functions;
                for (auto& fn : const_cast<k::model::ns&>(nspc).functions()) {
                    if (!fn || fn->get_visibility() != PUBLIC || fn->is_compiler_generated()
                        || fn->is_member()
                        || std::dynamic_pointer_cast<k::model::imported_function>(fn)
                        || !fn->get_ast_function_decl()) continue;
                    auto it = function_rtti.find(fn.get());
                    if (it != function_rtti.end()) functions.push_back(it->second);
                }
                namespace_functions.emplace(&nspc, std::move(functions));
            };

            auto root_ns = _unit.get_root_namespace();
            declare_namespace(*root_ns, null_ptr);

            std::function<void(const k::model::ns&)> patch_namespace;
            patch_namespace = [&](const k::model::ns& nspc) {
                auto* global = namespace_globals.at(&nspc);
                const std::string symbol = namespace_symbol(nspc);
                std::vector<llvm::Constant*> children;
                for (const auto* child : child_namespaces.at(&nspc)) {
                    children.push_back(namespace_globals.at(child));
                }
                llvm::Constant* child_array = make_ptr_array(symbol + "_namespaces", children);
                llvm::Constant* type_array = make_ptr_array(symbol + "_types", namespace_types.at(&nspc));
                llvm::Constant* function_array =
                    make_ptr_array(symbol + "_functions", namespace_functions.at(&nspc));

                auto* old_namespace = llvm::cast<llvm::ConstantStruct>(global->getInitializer());
                global->setInitializer(llvm::ConstantStruct::get(namespace_type, {
                    old_namespace->getOperand(0), old_namespace->getOperand(1),
                    old_namespace->getOperand(2), old_namespace->getOperand(3),
                    old_namespace->getOperand(4), old_namespace->getOperand(5),
                    child_array, type_array, function_array,
                    materialize_annotation_array(
                        *const_cast<k::model::ns*>(&nspc), _context, _unit, symbol)
                }));
                global->setConstant(true);
                for (const auto* child : child_namespaces.at(&nspc)) patch_namespace(*child);
            };
            patch_namespace(*root_ns);

            std::vector<llvm::Constant*> root_type_descriptors = namespace_types.at(root_ns.get());
            llvm::Constant* root_type_array =
                make_ptr_array(unit_rtti_name + "_types", root_type_descriptors);

            // Patch the Unit RTTI global.
            auto* rtti_type = llvm::cast<llvm::StructType>(unit_rtti_gv->getValueType());
            auto* old_init = unit_rtti_gv->getInitializer();
            auto* old_struct = llvm::cast<llvm::ConstantStruct>(old_init);

            llvm::Constant* vptr_field = unit_vt ? unit_vt : old_struct->getOperand(0);
            llvm::Constant* root_descriptor = namespace_globals.at(root_ns.get());

            std::vector<llvm::Constant*> new_unit_rtti_init = {
                vptr_field,                    // field 0: __vptr__
                old_struct->getOperand(1),     // field 1: __vptr_Object__ (keep null)
                old_struct->getOperand(2),     // field 2: name (keep as-is)
                old_struct->getOperand(3),     // field 3: fullName (keep as-is)
                functions_gv,                  // field 4: functions
                root_descriptor,               // field 5: rootNamespace
                root_type_array,               // field 6: direct root types
                materialize_annotation_array(_unit, _context, _unit, unit_rtti_name)
            };

            unit_rtti_gv->setInitializer(llvm::ConstantStruct::get(rtti_type, new_unit_rtti_init));
            unit_rtti_gv->setConstant(true);
        }
    }
}

//
// Namespace
//

void symbol_resolver::visit_namespace(ns& ns)
{
    trace("[symbol_resolver::visit_namespace] '{}'", {ns.get_short_name()});
    if (ns.get_fq_name().empty()) {
        if (ns.is_root()) {
            // Root namespace
            // Should not happen, supposed to be handled at model construction level
            if (ns.get_name().empty()) {
                throw_error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F001), std::nullopt,
                    "Internal error: root namespace has no name at code generation stage; "
                    "this should not happen and indicates a compiler bug");
            } else {
                ns.assign_name(ns.get_name().with_root_prefix());
            }
        } else {
            if (ns.get_short_name().empty()) {
                // TODO correctly handle unnamed namespaces
            } else {
                ns.assign_name(ns.parent<model::ns>()->get_name().with_back(ns.get_short_name()));
            }
        }
    }

    check_alias_declarations(ns, ns);

    for (size_t i = 0; i < ns.get_children().size(); ++i) {
        ns.get_children()[i]->accept(*this);
    }

    if (!ns.get_annotations().empty()) {
        const auto& first = ns.get_annotations().front();
        lex::opt_any_lexeme annotation_lexeme =
            first.ast_node ? first.ast_node->get_interest_lexeme() : std::nullopt;
        resolve_and_validate_annotations(
            ns, ns, ns.get_fq_name(), annotation_lexeme, "NAMESPACE");
    }

}

//
// signature_resolver — namespace-level entry points
// (element-specific methods are in gen_struct.cpp, gen_class.cpp, gen_function.cpp)
//

void signature_resolver::resolve_signatures(ns& ns) {
    visit_namespace(ns);
}

void signature_resolver::visit_namespace(ns& ns) {
    // Only visit aggregate children — free functions don't need the
    // signature pre-pass because they don't cause cross-type forward references.
    //
    // Exception: when the namespace declares aliases, free-function signatures
    // are pre-resolved too, so that overloads differing only by a typedef are
    // diagnosed before any call site is resolved (which would otherwise report
    // a plain ambiguity instead of the dedicated diagnostic).
    const bool visit_free_functions = !ns.get_aliases().empty();
    for (size_t i = 0; i < ns.get_children().size(); ++i) {
        auto& child = ns.get_children()[i];
        if (std::dynamic_pointer_cast<aggregate>(child)
            || (visit_free_functions && std::dynamic_pointer_cast<function>(child))) {
            child->accept(*this);
        }
    }
}

/**
 * Visit a namespace during type resolution.
 *
 * Steps:
 *   1. Run signature_resolver pre-pass on all aggregates in this namespace.
 *   2. Visit all children (namespaces, aggregates, functions, variables).
 *   3. Check overload collisions on free functions in this namespace.
 */
void type_reference_resolver::visit_namespace(ns& ns)
{
    trace("[type_reference_resolver::visit_namespace] '{}'", {ns.get_short_name()});
    // Step 1: Run signature_resolver pre-pass on all aggregates in this namespace
    // Pre-pass: resolve all aggregate function signatures (parameter + return types)
    // WITHOUT processing function bodies.  This ensures that when function bodies
    // reference types from sibling classes (e.g. String's operator+ returning
    // StringBuilder), those constructor/function parameter types are already resolved.
    {
        signature_resolver sig_resolver(_log, _context, _unit);
        sig_resolver.resolve_signatures(ns);
    }

    // Step 1b: Eagerly materialise the aliases declared here, so that an alias
    // that is never used in this module is still fully typed when exported.
    materialize_aliases(ns, ns);

    // Step 1c: Synthesise, once, every generic aggregate defined here, even if this module
    // never instantiates it: the single erased synthesis is what importing modules link
    // against (its layout and symbols are exported in the KDI).
    {
        std::vector<std::shared_ptr<aggregate>> generic_defs;
        for (auto& child : ns.get_children()) {
            auto agg = std::dynamic_pointer_cast<aggregate>(child);
            auto* ti = agg ? agg->get_tpl_info() : nullptr;
            if (agg && ti && agg->is_generic() && !ti->is_imported_signature_only) {
                generic_defs.push_back(agg);
            }
        }
        for (auto& agg : generic_defs) {
            auto* ti = agg->get_tpl_info();
            auto byte_type = _context->from_type(primitive_type::BYTE);
            if (!byte_type) continue;
            std::vector<template_argument> erased_args;
            for (const auto& param : ti->params) {
                if (param.is_type_param()) {
                    erased_args.push_back(template_argument::make_type(byte_type->get_erased_param()));
                }
            }
            (void)instantiate_template_aggregate(agg, erased_args, ns);
        }

        // Generic methods of the (non-generic) aggregates defined here: their erased synthesis
        // is exported as a regular method, which is what importing modules call.
        std::vector<std::shared_ptr<function>> generic_methods;
        for (auto& child : ns.get_children()) {
            auto agg = std::dynamic_pointer_cast<aggregate>(child);
            if (!agg || agg->is_template() || agg->is_imported()) continue;
            for (auto& member : agg->get_children()) {
                auto fn = std::dynamic_pointer_cast<function>(member);
                if (fn && fn->is_generic() && fn->is_template() && !fn->is_instantiation()) {
                    generic_methods.push_back(fn);
                }
            }
        }
        for (auto& fn : generic_methods) {
            (void)ensure_generic_synthesis(fn);
        }
    }

    // Step 2: Visit all children (namespaces, aggregates, functions, variables)
    // Full pass: visit everything (including function bodies).
    // Signature resolution is idempotent (already-resolved types are skipped),
    // so only the function bodies and expressions are newly processed.
    //
    // Use an index-based loop instead of range-based: template instantiation
    // triggered during body processing can add new aggregates to this namespace's
    // children list (via define_structure), which would invalidate range-based
    // iterators.  An index-based loop naturally picks up the new elements.
    for (size_t i = 0; i < ns.get_children().size(); ++i) {
        ns.get_children()[i]->accept(*this);
    }
    // Step 3: Check overload collisions on free functions in this namespace
    // After all children are resolved, check for overload collisions among free functions.
    check_overload_collisions(ns);
}

void declaration_generator::visit_namespace(ns &ns) {
    trace("[declaration_generator::visit_namespace] '{}'", {ns.get_short_name()});
    for (size_t i = 0; i < ns.get_children().size(); ++i) {
        ns.get_children()[i]->accept(*this);
    }
}

/**
 * Implementation of the C-ABI main proxy for the Application mode.
 *
 * When the unit has an Application class (_unit._application_class != nullptr),
 * emits LLVM IR directly to:
 *   1. Allocate the Application instance on the stack.
 *   2. Call the Application default constructor (sets up vtable pointers).
 *   3. Optionally build the args String[] from argc/argv.
 *   4. Call the entry-point 'main' — direct dispatch normally, or virtual
 *      dispatch (Phase 4) when the topmost declared 'main' in a
 *      ::k::Application abstract chain is itself abstract (its real
 *      implementation lives further down the chain, in an override).
 *   5. Drain the runtime, flush streams, and withdraw the active Application.
 *   6. Destroy the Application/argv and finalize main-thread TLS.
 *   7. Return the int result (or resume an exception after guarded cleanup).
 *
 * In legacy mode (no Application class) delegates to visit_function().
 *
 * In both modes the resulting body is then wrapped by an uncaught-exception
 * guard (see wrap_main_with_abort_guard): any exception reaching the C entry
 * point is passed to a handler which calls abort() unless the JIT replaced it.
 */
void implementation_generator::visit_global_main_function(global_main_function& main_func) {
    emit_global_main_body(main_func);

    auto proxy_it = _context->_functions.find(main_func.shared_as<function>());
    if (proxy_it != _context->_functions.end() && proxy_it->second) {
        wrap_main_with_abort_guard(*proxy_it->second);
    }
}

static std::shared_ptr<aggregate> find_application_base(const std::shared_ptr<aggregate>& type) {
    if (!type) return {};
    const auto& type_name = type->get_name();
    if (type_name.size() == 2 && type_name[0] == "k" && type_name[1] == "Application") {
        return type;
    }
    if (type->get_short_name() == "Application") {
        auto parent = type->parent<ns>();
        if (parent && parent->get_short_name() == "k") return type;
    }
    for (const auto& base : type->get_bases()) {
        if (auto result = find_application_base(base.base)) return result;
    }
    return {};
}

static size_t application_base_offset(const aggregate& containing,
                                      const aggregate& target,
                                      const llvm::DataLayout& data_layout,
                                      bool visit_virtual_bases = true) {
    auto containing_struct = containing.get_struct_type();
    auto* llvm_type = containing_struct
        ? llvm::dyn_cast_or_null<llvm::StructType>(containing_struct->get_llvm_type())
        : nullptr;
    if (!llvm_type) return SIZE_MAX;

    for (const auto& base : containing.get_bases()) {
        if (!base.base || base.is_virtual) continue;
        const std::string field_name = "__base_" + base.sanitised_name() + "__";
        auto field = containing_struct->get_member(field_name);
        if (!field) continue;
        const size_t offset = data_layout.getStructLayout(llvm_type)
            ->getElementOffset(static_cast<unsigned>(field->index));
        if (base.base.get() == &target) return offset;
        const size_t inner = application_base_offset(*base.base, target, data_layout, false);
        if (inner != SIZE_MAX) return offset + inner;
    }

    if (visit_virtual_bases) {
        for (const auto& base : containing.get_all_virtual_base_structs()) {
            if (!base) continue;
            const std::string field_name = "__vbase_" + base->get_short_name() + "__";
            auto field = containing_struct->get_member(field_name);
            if (!field) continue;
            const size_t offset = data_layout.getStructLayout(llvm_type)
                ->getElementOffset(static_cast<unsigned>(field->index));
            if (base.get() == &target) return offset;
            const size_t inner = application_base_offset(*base, target, data_layout, false);
            if (inner != SIZE_MAX) return offset + inner;
        }
    }
    return SIZE_MAX;
}

/**
 * Move the body of the C entry point into an internal function
 * '__k_main_body' and rebuild the entry point as a thin guard:
 *
 *   int main(argc, argv) {
 *       try { return __k_main_body(argc, argv); }
 *       catch (...) {
 *           __cxa_begin_catch(exc);
 *           (*__k_main_uncaught_handler)(exc);   // defaults to abort()
 *           __cxa_end_catch();
 *           return k_main_uncaught_status;
 *       }
 *   }
 *
 * The catch-all clause (null typeinfo) matches every exception, K Throwable or
 * foreign, so the unwinder's search phase succeeds and the stack is unwound up
 * to the entry point (cleanups of intermediate frames run) before the handler
 * is called.
 *
 * The handler is read through an internal global pointer, initialised to a
 * function calling abort(): compiled programs therefore die with SIGABRT.
 * jit::add_module() patches the initialiser with a host callback, so a JIT
 * execution gets control back instead of killing the host process. The pointer
 * is read with a volatile load so that optimisation cannot fold it away before
 * the JIT patches it.
 *
 * Global constructors/destructors are registered separately through
 * llvm.global_ctors/dtors and are not covered by this guard.
 */
void implementation_generator::wrap_main_with_abort_guard(llvm::Function& proxy_fn) {
    if (proxy_fn.isDeclaration()) return;

    auto& llvm_ctx = **_context;
    auto& mod = get_module();
    auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
    auto* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);
    auto* void_ty = llvm::Type::getVoidTy(llvm_ctx);

    // Move the existing body into the internal function.
    auto* body_fn = llvm::Function::Create(proxy_fn.getFunctionType(),
        llvm::Function::InternalLinkage, "__k_main_body", mod);
    body_fn->copyAttributesFrom(&proxy_fn);
    body_fn->setLinkage(llvm::Function::InternalLinkage);
    body_fn->setVisibility(llvm::GlobalValue::DefaultVisibility);
    body_fn->setSubprogram(proxy_fn.getSubprogram());
    auto personality = mod.getOrInsertFunction("__gxx_personality_v0",
        llvm::FunctionType::get(i32_ty, true));
    proxy_fn.setSubprogram(nullptr);
    body_fn->splice(body_fn->begin(), &proxy_fn);
    for (unsigned i = 0; i < proxy_fn.arg_size(); ++i) {
        body_fn->getArg(i)->setName(proxy_fn.getArg(i)->getName());
        proxy_fn.getArg(i)->replaceAllUsesWith(body_fn->getArg(i));
    }

    // Default uncaught-exception handler: void __k_main_abort_on_uncaught(ptr) { abort(); }
    auto* handler_ty = llvm::FunctionType::get(void_ty, {ptr_ty}, false);
    auto* default_handler = llvm::Function::Create(handler_ty,
        llvm::Function::InternalLinkage, "__k_main_abort_on_uncaught", mod);
    {
        auto abort_fn = mod.getOrInsertFunction("abort", llvm::FunctionType::get(void_ty, false));
        if (auto* abort_llvm = llvm::dyn_cast<llvm::Function>(abort_fn.getCallee())) {
            abort_llvm->addFnAttr(llvm::Attribute::NoReturn);
        }
        auto* bb = llvm::BasicBlock::Create(llvm_ctx, "entry", default_handler);
        _builder->SetInsertPoint(bb);
        _builder->CreateCall(abort_fn);
        _builder->CreateUnreachable();
    }
    auto* handler_gv = new llvm::GlobalVariable(mod, ptr_ty, false,
        llvm::GlobalValue::InternalLinkage, default_handler, k_main_uncaught_handler_global);

    // Rebuild the entry point as the guard.
    proxy_fn.setPersonalityFn(llvm::cast<llvm::Constant>(personality.getCallee()));

    auto* entry_bb = llvm::BasicBlock::Create(llvm_ctx, "entry", &proxy_fn);
    auto* ok_bb = llvm::BasicBlock::Create(llvm_ctx, "main_ok", &proxy_fn);
    auto* lpad_bb = llvm::BasicBlock::Create(llvm_ctx, "main_uncaught", &proxy_fn);

    _builder->SetInsertPoint(entry_bb);
    std::vector<llvm::Value*> args;
    for (auto& arg : proxy_fn.args()) args.push_back(&arg);
    auto* result = _builder->CreateInvoke(body_fn, ok_bb, lpad_bb, args, "main_ret");

    _builder->SetInsertPoint(ok_bb);
    _builder->CreateRet(result);

    _builder->SetInsertPoint(lpad_bb);
    auto* lpad_ty = llvm::StructType::get(llvm_ctx, {ptr_ty, i32_ty});
    auto* lpad = _builder->CreateLandingPad(lpad_ty, 1, "lpad_val");
    lpad->addClause(llvm::ConstantPointerNull::get(ptr_ty));
    auto* exc_ptr = _builder->CreateExtractValue(lpad, 0, "exc_ptr");

    auto cxa_begin = mod.getOrInsertFunction("__cxa_begin_catch",
        llvm::FunctionType::get(ptr_ty, {ptr_ty}, false));
    _builder->CreateCall(cxa_begin, {exc_ptr});

    auto* handler_load = _builder->CreateLoad(ptr_ty, handler_gv, "uncaught_handler");
    handler_load->setVolatile(true);
    _builder->CreateCall(handler_ty, handler_load, {exc_ptr});

    // Only reached when a host-provided handler returns (JIT execution).
    auto cxa_end = mod.getOrInsertFunction("__cxa_end_catch",
        llvm::FunctionType::get(void_ty, false));
    _builder->CreateCall(cxa_end);
    _builder->CreateRet(llvm::ConstantInt::get(i32_ty, k_main_uncaught_status));
}

void implementation_generator::emit_global_main_body(global_main_function& main_func) {
    if (!_unit._application_class) {
        // Legacy path: model body was built by type_reference_resolver
        visit_function(main_func);
        return;
    }

    auto& llvm_ctx = **_context;
    auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
    auto* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);

    // Retrieve the C proxy LLVM function (declared by declaration_generator)
    auto proxy_it = _context->_functions.find(main_func.shared_as<function>());
    if (proxy_it == _context->_functions.end()) {
        trace("[implementation_generator::visit_global_main_function] proxy function not found in function table");
        return;
    }
    llvm::Function* proxy_fn = proxy_it->second;

    // Create entry block
    llvm::BasicBlock* entry_bb = llvm::BasicBlock::Create(llvm_ctx, "entry", proxy_fn);
    _builder->SetInsertPoint(entry_bb);

    llvm::Value* argc_val = proxy_fn->getArg(0);  // i32
    llvm::Value* argv_val = proxy_fn->getArg(1);  // ptr

    auto app_class = _unit._application_class;

    // ── Allocate Application on stack ─────────────────────────────────────────
    auto app_struct_type = app_class->get_struct_type();
    llvm::Type* app_llvm_type = app_struct_type ? _context->get_llvm_type(app_struct_type) : nullptr;
    if (!app_llvm_type) {
        trace("[implementation_generator::visit_global_main_function] Application LLVM struct type not available");
        _builder->CreateRet(llvm::ConstantInt::get(i32_ty, 1));
        return;
    }
    llvm::AllocaInst* app_alloca = _builder->CreateAlloca(app_llvm_type, nullptr, "__app");
    auto* app_live = _builder->CreateAlloca(_builder->getInt1Ty(), nullptr, "__app_live");
    _builder->CreateStore(_builder->getFalse(), app_live);
    auto* app_active = _builder->CreateAlloca(_builder->getInt1Ty(), nullptr, "__app_active");
    _builder->CreateStore(_builder->getFalse(), app_active);
    auto* shutdown_done = _builder->CreateAlloca(_builder->getInt1Ty(), nullptr, "__shutdown_done");
    _builder->CreateStore(_builder->getFalse(), shutdown_done);
    auto* streams_flushed = _builder->CreateAlloca(_builder->getInt1Ty(), nullptr, "__streams_flushed");
    _builder->CreateStore(_builder->getFalse(), streams_flushed);
    auto* exit_status = _builder->CreateAlloca(i32_ty, nullptr, "__exit_status");
    _builder->CreateStore(llvm::ConstantInt::get(i32_ty, 0), exit_status);
    auto* args_owner = _builder->CreateAlloca(ptr_ty, nullptr, "__args_owner");
    _builder->CreateStore(llvm::ConstantPointerNull::get(ptr_ty), args_owner);

    auto k_application = find_application_base(app_class);
    if (!k_application) {
        throw_error(0, lex::opt_any_lexeme{},
            "Internal code generation error: ::k::Application base was not found");
    }
    const size_t base_offset = application_base_offset(
        *app_class, *k_application, get_module().getDataLayout());
    if (base_offset == SIZE_MAX) {
        throw_error(0, lex::opt_any_lexeme{},
            "Internal code generation error: ::k::Application base offset was not found");
    }
    llvm::Value* application_base = _builder->CreateBitCast(app_alloca, ptr_ty, "application_object");
    if (base_offset != 0) {
        auto* byte_ty = llvm::Type::getInt8Ty(llvm_ctx);
        application_base = _builder->CreateGEP(byte_ty, application_base,
            llvm::ConstantInt::get(llvm::Type::getInt64Ty(llvm_ctx), base_offset),
            "application_base");
    }

    auto personality = get_module().getOrInsertFunction("__gxx_personality_v0",
        llvm::FunctionType::get(i32_ty, true));
    proxy_fn->setPersonalityFn(llvm::cast<llvm::Constant>(personality.getCallee()));
    auto* cleanup_bb = llvm::BasicBlock::Create(llvm_ctx, "application_cleanup_lpad", proxy_fn);
    cleanup_lpad_context cleanup_ctx{};
    cleanup_ctx.lpad_bb = cleanup_bb;
    cleanup_ctx.continuation = cleanup_lpad_context::RESUME;
    cleanup_ctx.depth = ++_lpad_depth_counter;
    _cleanup_lpad_stack.push(cleanup_ctx);

    // The executable-owned anchor is the single process authority shared by
    // every linked or dynamically loaded copy of libk.
    auto* anchor_i32_ty = llvm::Type::getInt32Ty(llvm_ctx);
    auto* anchor_ty = llvm::StructType::get(llvm_ctx, {
        anchor_i32_ty, anchor_i32_ty, ptr_ty, ptr_ty, anchor_i32_ty
    });
    auto* anchor_init = llvm::ConstantStruct::get(anchor_ty, {
        llvm::ConstantInt::get(anchor_i32_ty, 2),
        llvm::ConstantInt::get(anchor_i32_ty,
            get_module().getDataLayout().getTypeAllocSize(anchor_ty).getFixedValue()),
        llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_ty)),
        llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_ty)),
        llvm::ConstantInt::get(anchor_i32_ty, 0)
    });
    auto* anchor_global = new llvm::GlobalVariable(get_module(), anchor_ty, false,
        llvm::GlobalValue::InternalLinkage, anchor_init, "__k_application_anchor_state_v1");
    auto* anchor_fn_ty = llvm::FunctionType::get(ptr_ty, false);
    auto* anchor_fn = llvm::Function::Create(anchor_fn_ty, llvm::Function::ExternalLinkage,
        "__k_application_anchor_v1", get_module());
    anchor_fn->setDSOLocal(true);
    auto* anchor_entry = llvm::BasicBlock::Create(llvm_ctx, "entry", anchor_fn);
    llvm::IRBuilder<> anchor_builder(anchor_entry);
    anchor_builder.CreateRet(anchor_global);

    // ── Call Application default constructor ──────────────────────────────────
    for (const auto& ctor : app_class->constructors()) {
        if (!ctor->is_deleted() && ctor->get_parameter_size() == 0) {
            auto ctor_it = _context->_functions.find(ctor->shared_as<function>());
            if (ctor_it != _context->_functions.end()) {
                create_call_or_invoke(ctor_it->second->getFunctionType(),
                                      ctor_it->second, {app_alloca});
                _builder->CreateStore(_builder->getTrue(), app_live);
            }
            break;
        }
    }

    // ── Build args array if needed (Phase 1 + Application) ───────────────────
    llvm::Value* args_llvm_val = nullptr;
    std::shared_ptr<type> args_array_type;
    if (main_func.has_args()) {
        k::name helper_name{false, {"k", "__k_argv_to_string_array"}};
        llvm::Function* helper_fn = nullptr;

        // Try _context->_functions (if declaration pass registered it)
        if (const kdi::kdi_function* kdi_h = _unit.find_imported_function(helper_name)) {
            auto imp = _unit.get_or_create_imported_function(kdi_h, _context);
            if (auto owner = std::dynamic_pointer_cast<owner_type>(
                    type::canonical(imp->get_return_type()))) {
                args_array_type = owner->get_owned_type();
            }
            auto h_it = _context->_functions.find(imp);
            if (h_it != _context->_functions.end()) {
                helper_fn = h_it->second;
            }
            // Fallback: declare by mangled name from KDI
            if (!helper_fn && !kdi_h->mangled_name.empty()) {
                auto* fn_ty = llvm::FunctionType::get(ptr_ty, {i32_ty, ptr_ty}, false);
                helper_fn = get_module().getFunction(kdi_h->mangled_name);
                if (!helper_fn) {
                    helper_fn = llvm::Function::Create(
                        fn_ty, llvm::Function::ExternalLinkage,
                        kdi_h->mangled_name, get_module());
                }
            }
        }

        if (helper_fn) {
            if (!args_array_type || !type::is_array(type::canonical(args_array_type))) {
                throw_error(static_cast<unsigned int>(k::diag::operator_diag::ERR_MAIN_WRONG_PARAMS),
                    std::nullopt, "The argv conversion helper must return an owned array", {});
            }
            args_llvm_val = create_call_or_invoke(
                helper_fn->getFunctionType(), helper_fn,
                {argc_val, argv_val}, "__k_args");
            _builder->CreateStore(args_llvm_val, args_owner);
        }
    }

    // ── Call the entry-point 'main' (direct or virtual dispatch — Phase 4) ────
    auto& real_fn   = main_func.get_real_func();
    llvm::Value* ret_val = llvm::ConstantInt::get(i32_ty, 0);

    std::vector<llvm::Value*> main_args = {app_alloca};
    if (main_func.has_args() && args_llvm_val) {
        main_args.push_back(args_llvm_val);
    }

    llvm::Function* flush_standard_streams_fn = nullptr;
    k::name flush_standard_streams_name{false, {"k", "__k_application_flush_standard_streams"}};
    if (const kdi::kdi_function* flush_helper =
            _unit.find_imported_function(flush_standard_streams_name)) {
        if (!flush_helper->mangled_name.empty()) {
            flush_standard_streams_fn = get_module().getFunction(flush_helper->mangled_name);
            if (!flush_standard_streams_fn) {
                auto* flush_type = llvm::FunctionType::get(
                    i32_ty, {ptr_ty}, false);
                flush_standard_streams_fn = llvm::Function::Create(
                    flush_type, llvm::Function::ExternalLinkage,
                    flush_helper->mangled_name, get_module());
            }
        }
    }
    auto* application_operation_ty = llvm::FunctionType::get(
        i32_ty, {ptr_ty}, false);
    auto activate_fn = get_module().getOrInsertFunction(
        "__k_application_activate", application_operation_ty);
    auto activation_error_fn = get_module().getOrInsertFunction(
        "__k_application_activation_error",
        llvm::FunctionType::get(llvm::Type::getVoidTy(llvm_ctx), {i32_ty}, false));
    auto* activation_status = _builder->CreateCall(
        activate_fn, {application_base}, "application_activation_status");
    auto* main_entry_bb = llvm::BasicBlock::Create(llvm_ctx, "application_active", proxy_fn);
    auto* activation_error_bb = llvm::BasicBlock::Create(llvm_ctx, "application_activation_error", proxy_fn);
    auto* main_return_bb = llvm::BasicBlock::Create(llvm_ctx, "application_main_return", proxy_fn);
    _builder->CreateCondBr(
        _builder->CreateICmpEQ(activation_status, llvm::ConstantInt::get(i32_ty, 0)),
        main_entry_bb, activation_error_bb);

    auto* void_ty = llvm::Type::getVoidTy(llvm_ctx);
    auto dtor = app_class->get_destructor();
    llvm::Function* dtor_llvm_fn = nullptr;
    if (dtor) {
        auto dtor_it = _context->_functions.find(dtor->shared_as<function>());
        if (dtor_it != _context->_functions.end()) dtor_llvm_fn = dtor_it->second;
    }

    // Activation-error helper locals must not share the Application setup scope.
    {
    _builder->SetInsertPoint(activation_error_bb);
    _builder->CreateCall(activation_error_fn, {activation_status});
    _builder->CreateStore(llvm::ConstantInt::get(i32_ty, 125), exit_status);
    _builder->CreateBr(main_return_bb);

    auto shutdown_fn = get_module().getOrInsertFunction("__k_application_shutdown",
        llvm::FunctionType::get(void_ty, false));
    // Main cleanup helpers must not share the activation-error helper scope.
    {
    auto* tls_exit_fn_ty = llvm::FunctionType::get(void_ty, false);
    auto* tls_exit_fn = get_module().getFunction("__k_tls_thread_exit");
    if (!tls_exit_fn) {
        tls_exit_fn = llvm::Function::Create(
            tls_exit_fn_ty, llvm::Function::ExternalLinkage,
            "__k_tls_thread_exit", get_module());
    }
    _builder->SetInsertPoint(main_entry_bb);
    _builder->CreateStore(_builder->getTrue(), app_active);

    llvm::Type* main_ret_type = real_fn.has_return_type()
        ? _context->get_llvm_type(real_fn.get_return_type())
        : llvm::Type::getVoidTy(llvm_ctx);
    if (!main_ret_type) main_ret_type = llvm::Type::getVoidTy(llvm_ctx);
    std::vector<llvm::Type*> main_param_types = {ptr_ty};
    for (auto& p : real_fn.parameters()) {
        auto* pty = p ? _context->get_llvm_type(p->get_type()) : nullptr;
        main_param_types.push_back(pty ? pty : ptr_ty);
    }
    auto* main_llvm_fn_type = llvm::FunctionType::get(main_ret_type, main_param_types, false);

    llvm::Value* call_ret = nullptr;
    if (_unit._application_entry_main_is_virtual) {
        // Phase 4: the entry declared 'main' is abstract at this level; its real
        // implementation is an override further down the ::k::Application chain.
        // Dispatch through the vtable slot of the aggregate that declares it.
        auto owner_klass = std::dynamic_pointer_cast<klass>(real_fn.get_owner());
        if (owner_klass && real_fn.get_vtable_slot() >= 0) {
            call_ret = emit_virtual_dispatch_call(*_builder, *owner_klass, app_alloca,
                real_fn.get_vtable_slot(), main_llvm_fn_type, main_args, _context,
                real_fn.has_return_type() ? "main_ret" : "", make_virtual_call_emitter());
        }
    } else {
        auto main_it = _context->_functions.find(real_fn.shared_as<function>());
        if (main_it != _context->_functions.end()) {
            llvm::Function* main_llvm_fn = main_it->second;
            call_ret = create_call_or_invoke(main_llvm_fn->getFunctionType(), main_llvm_fn,
                main_args, real_fn.has_return_type() ? "main_ret" : "");
        }
    }

    if (call_ret && real_fn.has_return_type()) {
        if (call_ret->getType() == i32_ty) {
            ret_val = call_ret;
        } else if (call_ret->getType()->isIntegerTy()) {
            ret_val = _builder->CreateZExtOrTrunc(call_ret, i32_ty, "main_ret_i32");
        }
    }

    _builder->CreateStore(ret_val, exit_status);
    _builder->CreateBr(main_return_bb);
    _builder->SetInsertPoint(main_return_bb);

    auto emit_cleanup = [&](bool unwinding) {
        // Drain callback captures before any concrete Application fields are destroyed.
        auto* drain_bb = llvm::BasicBlock::Create(llvm_ctx, "application_drain", proxy_fn);
        auto* drained_bb = llvm::BasicBlock::Create(llvm_ctx, "application_drained", proxy_fn);
        _builder->CreateCondBr(_builder->CreateLoad(_builder->getInt1Ty(), shutdown_done),
            drained_bb, drain_bb);
        _builder->SetInsertPoint(drain_bb);
        _builder->CreateCall(shutdown_fn);
        _builder->CreateStore(_builder->getTrue(), shutdown_done);
        _builder->CreateBr(drained_bb);
        _builder->SetInsertPoint(drained_bb);

        auto* active_bb = llvm::BasicBlock::Create(llvm_ctx, "application_withdraw", proxy_fn);
        auto* withdrawn_bb = llvm::BasicBlock::Create(llvm_ctx, "application_withdrawn", proxy_fn);
        _builder->CreateCondBr(_builder->CreateLoad(_builder->getInt1Ty(), app_active),
                              active_bb, withdrawn_bb);
        _builder->SetInsertPoint(active_bb);
        if (flush_standard_streams_fn) {
            auto* flush_bb = llvm::BasicBlock::Create(llvm_ctx, "application_flush", proxy_fn);
            auto* flushed_bb = llvm::BasicBlock::Create(llvm_ctx, "application_flushed", proxy_fn);
            _builder->CreateCondBr(_builder->CreateLoad(_builder->getInt1Ty(), streams_flushed),
                                  flushed_bb, flush_bb);
            _builder->SetInsertPoint(flush_bb);
            _builder->CreateStore(_builder->getTrue(), streams_flushed);
            auto* flush_status = create_call_or_invoke(flush_standard_streams_fn->getFunctionType(),
                flush_standard_streams_fn, {application_base});
            if (!unwinding) {
                auto* status = _builder->CreateLoad(i32_ty, exit_status);
                auto* flush_failed = _builder->CreateICmpNE(flush_status, llvm::ConstantInt::get(i32_ty, 0));
                auto* main_failed = _builder->CreateICmpNE(status, llvm::ConstantInt::get(i32_ty, 0));
                auto* result = _builder->CreateSelect(
                    _builder->CreateAnd(flush_failed, _builder->CreateNot(main_failed)),
                    llvm::ConstantInt::get(i32_ty, 1), status, "application_exit_status");
                _builder->CreateStore(result, exit_status);
            }
            _builder->CreateBr(flushed_bb);
            _builder->SetInsertPoint(flushed_bb);
        }
        _builder->CreateCall(get_module().getOrInsertFunction(
            "__k_application_deactivate", application_operation_ty), {application_base});
        _builder->CreateStore(_builder->getFalse(), app_active);
        _builder->CreateBr(withdrawn_bb);
        _builder->SetInsertPoint(withdrawn_bb);

        auto* destroy_bb = llvm::BasicBlock::Create(llvm_ctx, "application_destroy", proxy_fn);
        auto* destroyed_bb = llvm::BasicBlock::Create(llvm_ctx, "application_destroyed", proxy_fn);
        _builder->CreateCondBr(_builder->CreateLoad(_builder->getInt1Ty(), app_live),
                              destroy_bb, destroyed_bb);
        _builder->SetInsertPoint(destroy_bb);
        _builder->CreateStore(_builder->getFalse(), app_live);
        if (dtor_llvm_fn) {
            create_call_or_invoke(dtor_llvm_fn->getFunctionType(), dtor_llvm_fn, {app_alloca});
        }
        _builder->CreateBr(destroyed_bb);
        _builder->SetInsertPoint(destroyed_bb);
        if (main_func.has_args() && args_llvm_val) {
            emit_owner_cleanup_if_nonnull(_builder.get(), get_module(), _context->_functions,
                args_owner, args_array_type, "application_args", make_virtual_call_emitter());
        }
    };

    emit_cleanup(false);
    _cleanup_lpad_stack.pop();
    // All owned resources are gone, so a throwing TLS destructor must not
    // re-enter this cleanup and run TLS finalization again.
    create_call_or_invoke(tls_exit_fn_ty, tls_exit_fn, {});
    _builder->CreateRet(_builder->CreateLoad(i32_ty, exit_status));

    _builder->SetInsertPoint(cleanup_bb);
    auto* lpad_type = llvm::StructType::get(llvm_ctx, {ptr_ty, i32_ty});
    auto* exception = _builder->CreateLandingPad(lpad_type, 0, "application_exception");
    exception->setCleanup(true);
    // A failed constructor already unwinds its completed subobjects. The flag
    // only becomes true after construction; full destruction must not run then.
    emit_cleanup(true);
    create_call_or_invoke(tls_exit_fn_ty, tls_exit_fn, {});
    _builder->CreateResume(exception);
    }
    }
}

void implementation_generator::visit_namespace(ns &ns) {
    trace("[implementation_generator::visit_namespace] '{}'", {ns.get_short_name()});
    for (size_t i = 0; i < ns.get_children().size(); ++i) {
        ns.get_children()[i]->accept(*this);
    }
}

//
// Member variable definition
//
void symbol_resolver::visit_member_variable_definition(member_variable_definition& var) {
    visit_named_element(var);
    var.set_type(resolve_enum_reference_type(var.get_type(), var));

    if (!var.get_annotations().empty()) {
        lex::opt_any_lexeme var_lexeme;
        if (auto ast_vd = var.get_ast_variable_decl()) var_lexeme = lex::any_lexeme{ast_vd->name};
        resolve_and_validate_annotations(var, var, var.get_short_name(), var_lexeme, "FIELD");
    }

    // No symbol resolution today, because only primitive types are supported today.
    // TODO Add complex member resolution.
    // TODO visit the initialization expression if any
}

void type_reference_resolver::visit_member_variable_definition(member_variable_definition& var) {
    // __parent__ field is already assigned a resolved pointer type by symbol_resolver; skip.
    if (var.get_short_name() == "__parent__") return;
    // Do nothing for now
    // Everything is done at structure level
}

void declaration_generator::visit_member_variable_definition(member_variable_definition&) {
    // Do nothing for now
    // Everything is done at structure level
}

void implementation_generator::visit_member_variable_definition(member_variable_definition&) {
    // Do nothing for now
    // Everything is done at structure level
}


//
// Global variable definition
//

void symbol_resolver::visit_global_variable_definition(global_variable_definition& var)
{
    visit_named_element(var);

    if (!var.get_annotations().empty()) {
        lex::opt_any_lexeme var_lexeme;
        if (auto ast_vd = var.get_ast_variable_decl()) var_lexeme = lex::any_lexeme{ast_vd->name};
        resolve_and_validate_annotations(var, var, var.get_short_name(), var_lexeme, "FIELD");
    }

    if (auto expr = var.get_init_expr()) {
        expr->accept(*this);
    }
}

void type_reference_resolver::visit_global_variable_definition(global_variable_definition& var)
{
    debug("[type_reference_resolver::visit_global_variable_definition] '{}'", {var.get_short_name()});
    visit_variable_definition(var);

    // Thread-local variables are initialized per-thread, not as part of the process-global constructor.
    if (!var.is_thread_local()) {
        // Unconditionnally register global variable to global constructor for now, because we need to be sure it is registered before any possible use in other variable initialization expression.
        // TODO Add registering condition for trivial primitive initialization
        var.ancestor<unit>()->get_global_constructor_function().add_global_variable_definition(var.shared_as<global_variable_definition>());

        // If the variable's type is a struct with a destructor, also register it for global destruction.
        if (auto st_type = std::dynamic_pointer_cast<struct_type>(var.get_type())) {
            if (st_type->get_struct() && st_type->get_struct()->get_destructor()) {
                var.ancestor<unit>()->get_global_destructor_function().add_global_variable_definition(var.shared_as<global_variable_definition>());
            }
        } else if (auto array = std::dynamic_pointer_cast<sized_array_type>(
                       type::canonical(var.get_type()))) {
            auto leaf = array->get_aggregate_leaf();
            if (leaf && leaf->get_struct()->get_destructor()) {
                var.ancestor<unit>()->get_global_destructor_function().add_global_variable_definition(var.shared_as<global_variable_definition>());
            }
        }
    }
}

void declaration_generator::visit_global_tool_function(global_tool_function&) {
    // No-op: global tool functions (global ctor / dtor) are created directly
    // by the implementation_generator with InternalLinkage.
}

void declaration_generator::visit_global_variable_definition(global_variable_definition& var) {
    debug("[declaration_generator::visit_global_variable_definition] '{}'", {var.get_mangled_name()});
    auto type = var.get_type();
    llvm::Type *llvm_type = _context->get_llvm_type(type);
    if (!llvm_type) return; // type not yet resolved or unsupported

    // Static local variables (parent is a block) use InternalLinkage so they
    // are not visible outside the compilation unit.
    auto linkage = var.parent<block>()
        ? llvm::GlobalValue::InternalLinkage
        : llvm::GlobalValue::ExternalLinkage;

    auto variable = new llvm::GlobalVariable(*_context->_module, llvm_type, false, linkage, nullptr, var.get_mangled_name());
    if (var.is_thread_local()) {
        variable->setThreadLocalMode(llvm::GlobalValue::GeneralDynamicTLSModel);
    }
    _context->_global_vars.insert({var.shared_as<global_variable_definition>(), variable});
}


void implementation_generator::visit_global_variable_definition(global_variable_definition& var) {
    auto type = var.get_type();
    llvm::Type *llvm_type = _context->get_llvm_type(type);

    // Generate initialization
    llvm::Constant* constInitValue = nullptr;

    if (var.is_constant()) {
        constInitValue = _context->get_llvm_constant_from_constant_value(var.get_constant_value(), var.get_type());
    } else if (var.get_init_expr() && var.get_init_expr()->is_constant()) {
        constInitValue = _context->get_llvm_constant_from_constant_value(var.get_init_expr()->get_constant_value(), var.get_type());
    }

    if (!constInitValue) {
        auto init_expr_ctor = std::dynamic_pointer_cast<constructor_invocation_expression>(var.get_init_expr());
        if (type::is_primitive(var.get_type()) && init_expr_ctor && init_expr_ctor->size() == 1) {
            if (auto value = std::dynamic_pointer_cast<value_expression>(init_expr_ctor->argument(0))) {
                // Constant init expression
                if (auto constant = get_llvm_constant_from_value_expr(*value)) {
                    // TODO Implement type conversion
                    constInitValue = constant;
                }
            }
        }
    }

    // For sized arrays with brace init, try to build a static constant initializer
    if (!constInitValue && type::is_sized_array(var.get_type())) {
        auto arr_init = std::dynamic_pointer_cast<array_init_expression>(var.get_init_expr());
        auto arr_type = std::dynamic_pointer_cast<sized_array_type>(var.get_type());
        if (arr_type) {
            auto elem_type = arr_type->get_subtype();
            auto* struct_llvm = arr_type->get_llvm_struct_type();
            auto* arr_data_type = arr_type->get_llvm_data_array_type();
            llvm::Type* llvm_elem_type = _context->get_llvm_type(elem_type);
            size_t arr_size = arr_type->get_size();

            bool all_constant = true;
            std::vector<llvm::Constant*> elem_constants;

            if (arr_init) {
                for (size_t i = 0; i < arr_size; ++i) {
                    auto elem = (i < arr_init->size()) ? arr_init->element(i) : nullptr;
                    if (!elem) {
                        // Default-init = zero
                        elem_constants.push_back(llvm::Constant::getNullValue(llvm_elem_type));
                    } else if (auto value = std::dynamic_pointer_cast<value_expression>(elem)) {
                        auto c = get_llvm_constant_from_value_expr(*value);
                        if (c) {
                            elem_constants.push_back(c);
                        } else {
                            all_constant = false;
                            break;
                        }
                    } else if (auto cast = std::dynamic_pointer_cast<cast_expression>(elem)) {
                        // Handle cast_expression wrapping a value_expression
                        // (e.g. char→byte cast inserted by type resolver for byte[] { 'a', 'b' })
                        if (auto inner_val = std::dynamic_pointer_cast<value_expression>(cast->sub_expr())) {
                            auto c = get_llvm_constant_from_value_expr(*inner_val);
                            if (c && llvm_elem_type) {
                                // Perform the cast at constant level (e.g. i8→i8 for char→byte)
                                if (c->getType() == llvm_elem_type) {
                                    elem_constants.push_back(c);
                                } else if (c->getType()->isIntegerTy() && llvm_elem_type->isIntegerTy()) {
                                    // Integer-to-integer cast (trunc/zext/sext as needed)
                                    auto* ci = llvm::dyn_cast<llvm::ConstantInt>(c);
                                    if (ci) {
                                        elem_constants.push_back(llvm::ConstantInt::get(llvm_elem_type, ci->getZExtValue()));
                                    } else {
                                        all_constant = false;
                                        break;
                                    }
                                } else if (c->getType()->isFloatingPointTy() && llvm_elem_type->isFloatingPointTy()) {
                                    auto* cf = llvm::dyn_cast<llvm::ConstantFP>(c);
                                    if (cf) {
                                        bool lossy = false;
                                        llvm::APFloat val = cf->getValueAPF();
                                        val.convert(llvm_elem_type->isFloatTy() ? llvm::APFloat::IEEEsingle() : llvm::APFloat::IEEEdouble(),
                                                    llvm::APFloat::rmNearestTiesToEven, &lossy);
                                        elem_constants.push_back(llvm::ConstantFP::get(llvm_elem_type, val));
                                    } else {
                                        all_constant = false;
                                        break;
                                    }
                                } else {
                                    all_constant = false;
                                    break;
                                }
                            } else {
                                all_constant = false;
                                break;
                            }
                        } else {
                            all_constant = false;
                            break;
                        }
                    } else {
                        all_constant = false;
                        break;
                    }
                }
            }

            if (all_constant && elem_constants.size() == arr_size) {
                auto* size_const = llvm::ConstantInt::get(
                    llvm::Type::getInt32Ty(_context->llvm_context()), arr_size, false);
                auto* arr_const = llvm::ConstantArray::get(arr_data_type, elem_constants);
                llvm::Constant* struct_fields[] = {size_const, arr_const};
                constInitValue = llvm::ConstantStruct::get(struct_llvm, struct_fields);
            }
            // else: fall through to default zero init; dynamic init handled by global ctor
        }
    }

    if (!constInitValue) {
        // If no explicit initialization, or complex initialization, lets have 0-filled initialization:
        constInitValue = type->generate_default_value_initializer();
    }

    // Final fallback: if the type is an opaque pointer (e.g. callable_type),
    // use ConstantPointerNull; otherwise zeroinitializer.
    if (!constInitValue && llvm_type) {
        if (auto* ptr_ty = llvm::dyn_cast<llvm::PointerType>(llvm_type)) {
            constInitValue = llvm::ConstantPointerNull::get(ptr_ty);
        } else {
            constInitValue = llvm::Constant::getNullValue(llvm_type);
        }
    }

    auto variable_it = _context->_global_vars.find(var.shared_as<global_variable_definition>());
    if (variable_it == _context->_global_vars.end()) {
        // Not declared yet, should not append, but let's create it lazily anyway
        auto linkage = var.parent<block>()
            ? llvm::GlobalValue::InternalLinkage
            : llvm::GlobalValue::ExternalLinkage;
        auto variable = new llvm::GlobalVariable(*_context->_module, llvm_type, false, linkage, constInitValue, var.get_mangled_name());
        if (var.is_thread_local()) {
            variable->setThreadLocalMode(llvm::GlobalValue::GeneralDynamicTLSModel);
        }
        _context->_global_vars.insert({var.shared_as<global_variable_definition>(), variable});
    } else {
        // Already declared, just add initializer
        variable_it->second->setInitializer(constInitValue);
    }
}

bool implementation_generator::needs_tls_init_function(const global_variable_definition& var) {
    if (!var.is_thread_local()) return false;

    // Check if type has a destructor or requires cleanup
    auto var_type = var.get_type();
    if (var_type) {
        if (auto st_type = std::dynamic_pointer_cast<struct_type>(type::canonical(var_type))) {
            if (st_type->get_struct() && st_type->get_struct()->get_destructor()) {
                return true;
            }
        } else if (type::is_owner(var_type)) {
            return true;
        }
    }

    // Check if initialization is non-constant
    if (var.is_constant()) return false;

    auto init = var.get_init_expr();
    if (!init) return false;
    if (init->is_constant()) return false;

    // If it's a constructor_invocation_expression on a primitive with 1 constant arg:
    auto init_ctor = std::dynamic_pointer_cast<constructor_invocation_expression>(init);
    if (type::is_primitive(var_type) && init_ctor && init_ctor->size() == 1) {
        if (auto val = std::dynamic_pointer_cast<value_expression>(init_ctor->argument(0))) {
            if (_context->get_llvm_constant_from_value_expression(*val) != nullptr) {
                return false;
            }
        }
    }

    // Default empty constructor on a primitive or simple struct without ctor
    if (init_ctor && init_ctor->empty()) {
        if (type::is_primitive(var_type)) return false;
        if (auto st_type = std::dynamic_pointer_cast<struct_type>(type::canonical(var_type))) {
            if (st_type->get_struct() && st_type->get_struct()->constructors().empty()) {
                return false;
            }
        }
    }

    return true;
}

llvm::Value* implementation_generator::get_global_or_thread_local_variable_pointer(global_variable_definition& var) {
    auto var_shared = var.shared_as<global_variable_definition>();
    auto it = _context->_global_vars.find(var_shared);
    llvm::GlobalVariable* gv = (it != _context->_global_vars.end()) ? it->second : nullptr;
    if (!gv) {
        visit_global_variable_definition(var);
        gv = _context->_global_vars[var_shared];
    }

    if (!var.is_thread_local()) {
        return gv;
    }

    // If this variable is currently being constructed inside its own TLS init function,
    // return the raw storage pointer to avoid infinite recursion.
    if (_tls_constructing_vars.count(&var)) {
        return gv;
    }

    if (!needs_tls_init_function(var)) {
        return gv;
    }

    llvm::Function* init_fn = get_or_create_tls_init_function(var);
    return create_call_or_invoke(init_fn->getFunctionType(), init_fn, {}, var.get_short_name() + ".tls_ptr");
}

llvm::Function* implementation_generator::get_or_create_tls_init_function(global_variable_definition& var) {
    auto it = _tls_init_functions.find(&var);
    if (it != _tls_init_functions.end()) {
        return it->second;
    }

    auto var_shared = var.shared_as<global_variable_definition>();
    auto gv_it = _context->_global_vars.find(var_shared);
    llvm::GlobalVariable* storage = (gv_it != _context->_global_vars.end()) ? gv_it->second : nullptr;
    if (!storage) {
        visit_global_variable_definition(var);
        storage = _context->_global_vars[var_shared];
    }

    auto* ptr_ty = llvm::PointerType::get(**_context, 0);
    auto* fn_ty = llvm::FunctionType::get(ptr_ty, false);
    std::string fn_name = var.get_mangled_name() + ".tls_init";
    llvm::Function* init_fn = llvm::Function::Create(
        fn_ty, llvm::GlobalValue::InternalLinkage, fn_name, get_module());
    _tls_init_functions[&var] = init_fn;

    // Create the thread-local guard variable: i1 false
    auto* i1_ty = llvm::Type::getInt1Ty(**_context);
    std::string guard_name = var.get_mangled_name() + ".tls_guard";
    auto* guard_var = new llvm::GlobalVariable(
        get_module(), i1_ty, false, llvm::GlobalValue::InternalLinkage,
        llvm::ConstantInt::getFalse(**_context), guard_name);
    guard_var->setThreadLocalMode(llvm::GlobalValue::GeneralDynamicTLSModel);

    // The lazy initializer is a separate function, not a nested caller scope.
    // Its calls and temporary cleanup must never use the caller's blocks/slots.
    llvm::IRBuilderBase::InsertPointGuard insertion_guard(*_builder);
    auto previous_cleanup_lpads = std::exchange(_cleanup_lpad_stack, {});
    auto previous_catch_lpads = std::exchange(_landing_pad_stack, {});
    auto previous_caught_metadata = std::exchange(_caught_exception_metadata, {});
    auto previous_lpad_depth = std::exchange(_lpad_depth_counter, 0);
    auto* previous_exc_ptr_slot = std::exchange(_exc_ptr_slot, nullptr);
    auto* previous_exc_sel_slot = std::exchange(_exc_sel_slot, nullptr);
    auto* previous_sret_destination = std::exchange(_sret_destination, nullptr);
    auto previous_temporaries = std::exchange(_expression_temporaries, {});
    auto previous_guard = std::exchange(_statement_guard, nullptr);
    auto* previous_active_arguments = std::exchange(_active_argument_cleanup, nullptr);
    auto* previous_null_failure = std::exchange(_null_failure_bb, nullptr);
    auto* previous_union_failure = std::exchange(_union_failure_bb, nullptr);
    auto* previous_debug_scope = std::exchange(_current_debug_scope, nullptr);
    auto* previous_value = _value;
    auto restore_function_state = k::make_scope_exit([&]() {
        _cleanup_lpad_stack = std::move(previous_cleanup_lpads);
        _landing_pad_stack = std::move(previous_catch_lpads);
        _caught_exception_metadata = std::move(previous_caught_metadata);
        _lpad_depth_counter = previous_lpad_depth;
        _exc_ptr_slot = previous_exc_ptr_slot;
        _exc_sel_slot = previous_exc_sel_slot;
        _sret_destination = previous_sret_destination;
        _expression_temporaries = std::move(previous_temporaries);
        _statement_guard = std::move(previous_guard);
        _active_argument_cleanup = previous_active_arguments;
        _null_failure_bb = previous_null_failure;
        _union_failure_bb = previous_union_failure;
        _current_debug_scope = previous_debug_scope;
        _value = previous_value;
    });
    _builder->SetCurrentDebugLocation(llvm::DebugLoc{});

    // Create entry, do_init, and done basic blocks
    auto* entry_bb = llvm::BasicBlock::Create(**_context, "entry", init_fn);
    auto* do_init_bb = llvm::BasicBlock::Create(**_context, "do_init", init_fn);
    auto* enter_bb = llvm::BasicBlock::Create(**_context, "enter_once", init_fn);
    auto* construct_bb = llvm::BasicBlock::Create(**_context, "construct", init_fn);
    auto* unwind_bb = llvm::BasicBlock::Create(**_context, "init_unwind", init_fn);
    auto* done_bb = llvm::BasicBlock::Create(**_context, "done", init_fn);

    // The initializer may suspend a managed task while other tasks of the
    // thread access the variable: libk makes them wait for its completion.
    auto* i32_ty = llvm::Type::getInt32Ty(**_context);
    auto* void_ty = llvm::Type::getVoidTy(**_context);
    auto* enter_fn = weak_runtime_function("__k_tls_once_enter",
        llvm::FunctionType::get(i32_ty, {ptr_ty}, false));
    auto* leave_fn = weak_runtime_function("__k_tls_once_leave",
        llvm::FunctionType::get(void_ty, {ptr_ty}, false));
    auto emit_leave = [&]() {
        auto* leave_bb = llvm::BasicBlock::Create(**_context, "leave_once", init_fn);
        auto* left_bb = llvm::BasicBlock::Create(**_context, "left_once", init_fn);
        _builder->CreateCondBr(_builder->CreateIsNotNull(leave_fn), leave_bb, left_bb);
        _builder->SetInsertPoint(leave_bb);
        _builder->CreateCall(leave_fn->getFunctionType(), leave_fn, {guard_var});
        _builder->CreateBr(left_bb);
        _builder->SetInsertPoint(left_bb);
    };

    // entry block: check guard
    _builder->SetInsertPoint(entry_bb);
    _exc_ptr_slot = _builder->CreateAlloca(ptr_ty, nullptr, "exc_ptr_cleanup_slot");
    _exc_sel_slot = _builder->CreateAlloca(i32_ty, nullptr, "exc_sel_cleanup_slot");
    auto* is_init = _builder->CreateLoad(i1_ty, guard_var, "is_init");
    _builder->CreateCondBr(is_init, done_bb, do_init_bb);

    _builder->SetInsertPoint(do_init_bb);
    _builder->CreateCondBr(_builder->CreateIsNotNull(enter_fn), enter_bb, construct_bb);
    _builder->SetInsertPoint(enter_bb);
    auto* entered = _builder->CreateCall(enter_fn->getFunctionType(), enter_fn, {guard_var});
    _builder->CreateCondBr(_builder->CreateICmpNE(entered, _builder->getInt32(0)),
                           construct_bb, done_bb);

    // A throwing initializer releases the waiters, which then retry.
    auto personality = get_module().getOrInsertFunction("__gxx_personality_v0",
        llvm::FunctionType::get(i32_ty, true));
    init_fn->setPersonalityFn(llvm::cast<llvm::Constant>(personality.getCallee()));

    // construct block: initialize variable
    _builder->SetInsertPoint(construct_bb);
    cleanup_lpad_context cleanup{};
    cleanup.lpad_bb = unwind_bb;
    cleanup.cleanup_code_bb = llvm::BasicBlock::Create(**_context, "init_cleanup", init_fn);
    cleanup.continuation = cleanup_lpad_context::RESUME;
    cleanup.depth = ++_lpad_depth_counter;
    _cleanup_lpad_stack.push(cleanup);
    _tls_constructing_vars.insert(&var);
    auto constructing_guard = k::make_scope_exit([&]() {
        _tls_constructing_vars.erase(&var);
    });

    auto init = var.get_init_expr();
    auto var_type = type::canonical(var.get_type());

    if (type::is_owner(var_type) || type::is_pointer(var_type) || type::is_link(var_type) || type::is_view(var_type)) {
        _builder->CreateStore(llvm::ConstantPointerNull::get(ptr_ty), storage);
        if (init) {
            _value = nullptr;
            init->accept(*this);
            if (_value) {
                _builder->CreateStore(_value, storage);
            }
        }
    } else if (init) {
        bool set_sret = needs_sret_return(var_type);
        if (set_sret) {
            _sret_destination = storage;
        }
        _value = nullptr;
        init->accept(*this);
        if (set_sret) {
            _sret_destination = nullptr;
        }
    }

    emit_expression_temporaries_cleanup();

    // Register destructor if needed
    if (auto st_type = std::dynamic_pointer_cast<struct_type>(var_type)) {
        if (st_type->get_struct() && st_type->get_struct()->get_destructor()) {
            auto dtor = st_type->get_struct()->get_destructor();
            auto dtor_it = _context->_functions.find(dtor->shared_as<function>());
            if (dtor_it != _context->_functions.end()) {
                auto* dtor_llvm = dtor_it->second;
                auto* void_ty = llvm::Type::getVoidTy(**_context);
                auto* reg_fn_ty = llvm::FunctionType::get(void_ty, {ptr_ty, ptr_ty}, false);
                auto* reg_fn = get_module().getFunction("__k_tls_register_dtor");
                if (!reg_fn) {
                    reg_fn = llvm::Function::Create(reg_fn_ty, llvm::GlobalValue::ExternalLinkage,
                                                    "__k_tls_register_dtor", get_module());
                }
                _builder->CreateCall(reg_fn_ty, reg_fn, {storage, dtor_llvm});
            }
        }
    } else if (type::is_owner(var_type)) {
        auto own_type = std::dynamic_pointer_cast<owner_type>(var_type);
        auto inner_type = own_type ? own_type->get_owned_type() : nullptr;
        std::shared_ptr<struct_type> inner_st = inner_type ? std::dynamic_pointer_cast<struct_type>(type::canonical(type::remove_const(inner_type))) : nullptr;
        std::shared_ptr<destructor> inner_dtor = (inner_st && inner_st->get_struct()) ? inner_st->get_struct()->get_destructor() : nullptr;

        std::string thunk_name = var.get_mangled_name() + ".owner_dtor_thunk";
        auto* void_ty = llvm::Type::getVoidTy(**_context);
        auto* thunk_fn_ty = llvm::FunctionType::get(void_ty, {ptr_ty}, false);
        auto* thunk_fn = llvm::Function::Create(thunk_fn_ty, llvm::GlobalValue::InternalLinkage, thunk_name, get_module());

        auto* t_cur_b = _builder->GetInsertBlock();
        auto t_cur_p = _builder->GetInsertPoint();

        auto* t_entry = llvm::BasicBlock::Create(**_context, "entry", thunk_fn);
        auto* t_destroy = llvm::BasicBlock::Create(**_context, "destroy", thunk_fn);
        auto* t_done = llvm::BasicBlock::Create(**_context, "done", thunk_fn);

        _builder->SetInsertPoint(t_entry);
        auto* slot_arg = thunk_fn->getArg(0);
        auto* raw_ptr = _builder->CreateLoad(ptr_ty, slot_arg, "raw_ptr");
        auto* is_nonnull = _builder->CreateICmpNE(raw_ptr, llvm::ConstantPointerNull::get(ptr_ty), "is_nonnull");
        _builder->CreateCondBr(is_nonnull, t_destroy, t_done);

        _builder->SetInsertPoint(t_destroy);
        if (inner_dtor) {
            auto dtor_it = _context->_functions.find(inner_dtor->shared_as<function>());
            if (dtor_it != _context->_functions.end()) {
                _builder->CreateCall(dtor_it->second->getFunctionType(), dtor_it->second, {raw_ptr});
            }
        }
        auto* free_fn_ty = llvm::FunctionType::get(void_ty, {ptr_ty}, false);
        auto* free_fn = get_module().getFunction("free");
        if (!free_fn) {
            free_fn = llvm::Function::Create(free_fn_ty, llvm::GlobalValue::ExternalLinkage, "free", get_module());
        }
        _builder->CreateCall(free_fn_ty, free_fn, {raw_ptr});
        _builder->CreateStore(llvm::ConstantPointerNull::get(ptr_ty), slot_arg);
        _builder->CreateBr(t_done);

        _builder->SetInsertPoint(t_done);
        _builder->CreateRetVoid();

        _builder->SetInsertPoint(t_cur_b, t_cur_p);

        auto* reg_fn_ty = llvm::FunctionType::get(void_ty, {ptr_ty, ptr_ty}, false);
        auto* reg_fn = get_module().getFunction("__k_tls_register_dtor");
        if (!reg_fn) {
            reg_fn = llvm::Function::Create(reg_fn_ty, llvm::GlobalValue::ExternalLinkage,
                                            "__k_tls_register_dtor", get_module());
        }
        _builder->CreateCall(reg_fn_ty, reg_fn, {storage, thunk_fn});
    }

    // Mark initialized
    _cleanup_lpad_stack.pop();
    _builder->CreateStore(llvm::ConstantInt::getTrue(**_context), guard_var);
    emit_leave();
    _builder->CreateBr(done_bb);

    // unwind: nested cleanups chain into init_cleanup with the exception slots set
    auto* lpad_type = llvm::StructType::get(**_context, {ptr_ty, i32_ty});
    _builder->SetInsertPoint(unwind_bb);
    auto* lpad = _builder->CreateLandingPad(lpad_type, 0, "init_exception");
    lpad->setCleanup(true);
    _builder->CreateStore(_builder->CreateExtractValue(lpad, 0), _exc_ptr_slot);
    _builder->CreateStore(_builder->CreateExtractValue(lpad, 1), _exc_sel_slot);
    _builder->CreateBr(cleanup.cleanup_code_bb);
    _builder->SetInsertPoint(cleanup.cleanup_code_bb);
    emit_leave();
    llvm::Value* resume = llvm::UndefValue::get(lpad_type);
    resume = _builder->CreateInsertValue(resume, _builder->CreateLoad(ptr_ty, _exc_ptr_slot), 0);
    resume = _builder->CreateInsertValue(resume, _builder->CreateLoad(i32_ty, _exc_sel_slot), 1);
    _builder->CreateResume(resume);

    // done block: return storage
    _builder->SetInsertPoint(done_bb);
    _builder->CreateRet(storage);

    return init_fn;
}

} // namespace k::model::gen
