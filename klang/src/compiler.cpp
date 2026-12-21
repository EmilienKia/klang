/*
* K Language compiler
 *
 * Copyright 2026 Emilien Kia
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

#include "compiler.hpp"

#include "config.h"
#include "common/path_lookup_file_resolver.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <llvm/IR/Verifier.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/Transforms/Scalar.h>
#include <llvm/Transforms/InstCombine/InstCombine.h>
#include <llvm/Transforms/Scalar/GVN.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>

#include <llvm/ExecutionEngine/Orc/CompileUtils.h>
#include <llvm/ExecutionEngine/Orc/JITTargetMachineBuilder.h>
#include <llvm/ExecutionEngine/Orc/RTDyldObjectLinkingLayer.h>
#include <llvm/ExecutionEngine/SectionMemoryManager.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/IR/LegacyPassManager.h>

#include <fmt/core.h>
#include <fmt/format.h>
#include <fmt/args.h>

#include "common/process.hpp"
#include "gen/resolvers.hpp"
#include "gen/generators.hpp"
#include "parse/ast_dump.hpp"
#include "model/model_builder.hpp"
#include "model/context.hpp"
#include "model/imported.hpp"
#include "model/model_dump.hpp"
#include "model/mangler.hpp"
#include "model/tools/kdi_exporter.hpp"
#include "model/tools/kdi_importer.hpp"
#include "common/path_lookup_file_resolver.hpp"
#include "plugin/plugin_manager.hpp"

#include <kdi.hpp>
#include "errors.hpp"
#include "common/target_init.hpp"
#include "common/llvm_target_triple.hpp"

namespace k {

bool compiler::_compiler_class_init = false;

void compiler::initialize() {
    if (!_compiler_class_init) {
        k::initialize_llvm_targets();
        _compiler_class_init = true;
    }
}

compiler::compiler(llvm::TargetMachine* target):
    _context(k::model::context::create()),
    _model_unit(k::model::unit::create(_context)),
    _target(target),
    _plugin_manager(std::make_unique<plugin::plugin_manager>())
{
}

compiler::~compiler() = default;

void compiler::set_enable_default_plugins(bool enable) {
    if (_plugin_manager) {
        _plugin_manager->set_enable_default_plugins(enable);
    }
}

bool compiler::are_default_plugins_enabled() const {
    return _plugin_manager ? _plugin_manager->are_default_plugins_enabled() : true;
}

void compiler::disable_plugin(const std::string& name) {
    if (_plugin_manager) {
        _plugin_manager->disable_plugin(name);
    }
}

bool compiler::load_plugin(const std::filesystem::path& path) {
    if (_plugin_manager) {
        return _plugin_manager->load_dynamic_plugin(path, *this);
    }
    return false;
}

void compiler::register_model_pass(std::unique_ptr<plugin::model_pass> pass) {
    if (_plugin_manager) {
        _plugin_manager->register_model_pass(std::move(pass));
    }
}

std::shared_ptr<compiler> compiler::create(llvm::TargetMachine* target_machine) {
    initialize();

    if (target_machine == nullptr) {
        llvm::Triple target_triple{llvm::sys::getDefaultTargetTriple()};
        std::string error;
        auto target = llvm::TargetRegistry::lookupTarget(k::llvm_target_triple_arg(target_triple), error);
        if(!target) {
            std::cerr << "Problem to find target: " << error << std::endl;
        }

        std::string cpu = "generic";
        std::string features = "";

        llvm::TargetOptions target_options;
        std::optional<llvm::Reloc::Model> reloc_model;
        target_machine = target->createTargetMachine(
                k::llvm_target_triple_arg(target_triple), cpu,
                features,
                target_options,
                reloc_model);
    }
    return std::shared_ptr<compiler>{new compiler(target_machine)};
}

std::vector<std::shared_ptr<model::element>> compiler::find_elements(const name& name) const {
    std::vector<std::shared_ptr<model::element>> results;

    if (!_model_unit || name.empty()) {
        return results;
    }

    auto root_ns = _model_unit->get_root_namespace();
    if (!root_ns) {
        return results;
    }

    if (name.has_root_prefix()) {
        // Has root prefix : absolute search
        if(name.start_with(root_ns->get_name())) {
            // Explicitly look at the ns content
            auto search_name = name.without_front(root_ns->get_name().size()).without_root_prefix();
            if (!search_name.empty()) { // Cannot retrieve namespaces
               find_elements_from(search_name, root_ns,results);
            }
        }
        // TODO Look at imported modules
    } else {
        // No root prefix : relative search
        // 1. Look at members of root namespace
        find_elements_from(name, root_ns, results);
        // 2. Look at the root namespace with explicit path
        if(name.start_with(root_ns->get_name())) {
            // TODO look at the intermediate ns names of the root ns
            // Explicitly look at the ns content
            auto search_name = name.without_front(root_ns->get_name().size());
            if (!search_name.empty()) { // Cannot retrieve namespaces
                find_elements_from(search_name, root_ns,results);
            }
        }
        // 3. Look at imported modules
        // TODO Look at imported modules
    }
    return results;
}

void compiler::find_elements_from(const name& name, const std::shared_ptr<model::element>& element, std::vector<std::shared_ptr<model::element>>& res) const {
    auto [front, rest] = name.pop_front();
    bool is_leaf = rest.empty();

    if (is_leaf) {
        if (auto var_holder = std::dynamic_pointer_cast<model::variable_holder>(element)) {
            // Only resolve global or static variables ...
            if (auto var = std::dynamic_pointer_cast<model::global_variable_definition>(var_holder->get_variable(front))) {
                res.push_back(std::dynamic_pointer_cast<model::element>(var));
            }
        }
        if (auto fn_holder = std::dynamic_pointer_cast<model::function_holder>(element)) {
            // ... and functions
            if (auto fn = fn_holder->get_function(front)) {
                res.push_back(std::dynamic_pointer_cast<model::element>(fn));
            }
        }
        if (auto st_holder = std::dynamic_pointer_cast<model::aggregate_holder>(element)) {
            // ... and aggregates
            if (auto agg = st_holder->get_aggregate(front)) {
                res.push_back(std::dynamic_pointer_cast<model::element>(agg));
            }
        }
    } else {
        if (auto st_holder = std::dynamic_pointer_cast<model::aggregate_holder>(element)) {
            if (auto agg = st_holder->get_aggregate(front)) {
                // Recurse aggregates to find functions or static variables
                find_elements_from(rest, std::dynamic_pointer_cast<model::element>(agg), res);
            }
        }
        if (auto ns = std::dynamic_pointer_cast<model::ns>(element)) {
            if (auto subns = ns->get_child_namespace(front)) {
                // Recurse sub namespaces
                find_elements_from(rest, std::dynamic_pointer_cast<model::element>(subns), res);
            }
        }
    }
}

std::string compiler::get_element_mangled_name(const name& name) const {
    std::vector<std::shared_ptr<k::model::named_element>> filtered;
    for (const auto& elem : find_elements(name)) {
        if (std::dynamic_pointer_cast<k::model::global_variable_definition>(elem) || std::dynamic_pointer_cast<k::model::function>(elem)) {
            filtered.emplace_back(std::dynamic_pointer_cast<k::model::named_element>(elem));
        }
    }
    if (filtered.empty()) {
        throw std::runtime_error("No matching element found");
    } else if (filtered.size() > 1) {
        throw std::runtime_error("Too many elements found");
    } else {
        return filtered.front()->get_mangled_name();
    }
}

void compiler::parse_source(const std::string_view& path, const std::string_view& src, bool optimize, bool dump) {
    std::vector<std::pair<std::string, std::string>> sources;
    sources.emplace_back(std::string(path), std::string(src));
    parse_sources(std::move(sources), optimize, dump);
}

void compiler::run_declaration_resolution_passes(bool dump) {
    k::model::gen::symbol_resolver var_resolver(*this, _context, *_model_unit);
    trace("[compiler::run_declaration_resolution_passes] symbol resolution");
    if(dump) {
        std::cout << "#" << std::endl << "# Variable resolution" << std::endl << "#" << std::endl;
    }
    var_resolver.resolve();
    if (_has_compilation_error) return;

    if(dump) {
        k::model::dump::unit_dump unit_dump(std::cout);
        unit_dump.dump(*_model_unit);
    }

    _context->resolve_types();

    trace("[compiler::run_declaration_resolution_passes] generic constraint validation");
    k::model::gen::generic_constraint_validator generic_validator(*this, _context, *_model_unit);
    generic_validator.validate();
    if (_has_compilation_error) return;

    trace("[compiler::run_declaration_resolution_passes] aggregate type resolution");
    k::model::gen::aggregate_type_resolver agg_type_resolver(*this, _context, *_model_unit);
    agg_type_resolver.resolve();
    if (_has_compilation_error) return;

    // Re-resolve types for any template instantiations that were created
    // during aggregate type resolution (their LLVM struct types need to be built).
    _context->resolve_types();

    trace("[compiler::run_declaration_resolution_passes] model materialization");
    k::model::gen::model_materializer materializer(*this, _context, *_model_unit);
    materializer.materialize();
}

void compiler::run_type_reference_resolution_passes(bool dump) {
    trace("[compiler::run_type_reference_resolution_passes] type reference resolution");
    k::model::gen::type_reference_resolver type_ref_resolver(*this, _context, *_model_unit);
    type_ref_resolver.resolve();
    if (_has_compilation_error) return;

    // Rebuild any template-instantiation layouts whose LLVM body was frozen
    // before late-discovered virtual-base subobject fields were injected.
    _context->rebuild_instantiation_layouts();

    if(dump) {
        k::model::dump::unit_dump unit_dump(std::cout);
        std::cout << "#" << std::endl << "# Type resolution" << std::endl << "#" << std::endl;
        unit_dump.dump(*_model_unit);
    }
}

void compiler::run_resolution_passes(bool dump) {
    run_declaration_resolution_passes(dump);
    if (_has_compilation_error) return;
    run_type_reference_resolution_passes(dump);
}

void compiler::parse_sources(std::vector<std::pair<std::string, std::string>> sources,
                              bool optimize, bool dump,
                              const std::string& forced_module_name) {
    if (_plugin_manager) {
        _plugin_manager->init_static_plugins(*this);
    }

    // ── Phase 0 — Load all sources into _sources with a single reserve ─────
    trace("[compiler::parse_sources] Phase 0 — loading {} source file(s)", {std::to_string(sources.size())});
    assert(!_sources_locked && "Cannot add sources after lexing/parsing has started");
    _sources.clear();
    _sources.reserve(sources.size());
    for (auto& [path, content] : sources) {
        _sources.emplace_back(std::string_view(path), std::string_view(content));
        debug("[compiler::parse_sources] loaded source '{}' ({} bytes)", {path, std::to_string(content.size())});
    }
    _sources_locked = true;

    try {
        // ── Phase 1 — Pre-lookup: discover the module name ─────────────────
        trace("[compiler::parse_sources] Phase 1 — module name discovery");
        k::name resolved_unit_name;
        bool found_module_decl = false;

        if (!forced_module_name.empty()) {
            // CLI --module-name overrides everything
            resolved_unit_name = k::name::from(forced_module_name);
            found_module_decl = true;
            debug("[compiler::parse_sources] forced module name: '{}'", {forced_module_name});
        } else {
            // Scan each source for a module declaration
            for (size_t i = 0; i < _sources.size(); ++i) {
                // Lex/parse directly on the persisted _sources[i] entry (not a copy):
                // the returned lexeme's string_view must remain valid for the lifetime
                // of the compiler so it can be attached to diagnostics below (and even
                // reported later, e.g. when a subsequent file conflicts with this one).
                auto mod_name = k::parse::lookup_module_name(_sources[i], *this);
                if (mod_name) {
                    if (!found_module_decl) {
                        resolved_unit_name = mod_name->name;
                        found_module_decl = true;
                    } else if (!(mod_name->name == resolved_unit_name)) {
                        // Conflicting module declarations
                        auto diag = k::log::diagnostic::make_error(
                            static_cast<unsigned int>(k::diag::compiler_diag::ERR_CONFLICTING_MODULE_DECL),
                            "Conflicting module declarations: '{}' vs '{}'",
                            {resolved_unit_name.to_string(), mod_name->name.to_string()});
                        if (mod_name->lexeme) diag.at(*mod_name->lexeme);
                        report(diag);
                        _has_compilation_error = true;
                        throw k::log::compiler_error(std::move(diag));
                    }
                    // else same name — OK, ignore duplicate
                }
            }
            if (!found_module_decl) {
                // No module declaration in any file — warning, generate random name
                auto diag = k::log::diagnostic::make_warning(
                    static_cast<unsigned int>(k::diag::compiler_diag::WARN_NO_MODULE_DECL),
                    "No module declaration found in any source file; generating a random unit name");
                report(diag);
            }
        }

        if (found_module_decl) {
            debug("[compiler::parse_sources] resolved module name: '{}'", {resolved_unit_name.to_string()});
        }

        // ── Phase 2 — Full parse of each source, merge into single AST ─────
        trace("[compiler::parse_sources] Phase 2 — parsing and AST merge");
        // Preserve compiler input order. The unit name was already discovered
        // in Phase 1, and module declarations are merged separately from the
        // declaration stream.
        std::vector<size_t> parse_order;
        parse_order.reserve(_sources.size());
        for (size_t i = 0; i < _sources.size(); ++i)
            parse_order.push_back(i);

        _ast_unit = std::make_shared<k::parse::ast::unit>();

        // Keep per-file AST units alive so that their lexeme string_views stay valid
        std::vector<std::shared_ptr<k::parse::ast::unit>> per_file_asts;
        per_file_asts.reserve(_sources.size());

        for (size_t idx : parse_order) {
            trace("[compiler::parse_sources] parsing source '{}'", {_sources[idx].path});
            k::parse::parser parser(*this);
            parser.parse(_sources[idx]);
            auto file_ast = parser.parse_unit();
            per_file_asts.push_back(file_ast);

            // Merge module_name
            if (file_ast->module_name && !_ast_unit->module_name) {
                _ast_unit->module_name = file_ast->module_name;
            } else if (file_ast->module_name) {
                auto& merged_annotations = _ast_unit->module_name->annotations;
                merged_annotations.insert(merged_annotations.end(),
                                          file_ast->module_name->annotations.begin(),
                                          file_ast->module_name->annotations.end());
            }
            // Merge imports
            for (auto& imp : file_ast->imports) {
                _ast_unit->imports.push_back(imp);
            }
            // Merge declarations
            for (auto& decl : file_ast->declarations) {
                _ast_unit->declarations.push_back(decl);
            }
        }

        if(dump) {
            std::cout << "#" << std::endl << "# Parsing" << std::endl << "#" << std::endl;
            k::parse::dump::ast_dump_visitor visit(std::cout);
            visit.visit_unit(*_ast_unit);
        }

        // ── Phase 3 — Model building ───────────────────────────────────────
        trace("[compiler::parse_sources] Phase 3 — model building");
        if(dump) {
            std::cout << "#" << std::endl << "# Unit construction" << std::endl << "#" << std::endl;
        }

        // If we have a forced module name from the CLI, strip the module_name
        // from the merged AST so that model_builder::visit_module_name() does
        // not overwrite it, then pre-set the unit name.
        if (!forced_module_name.empty())
            _ast_unit->module_name.reset();
        if (found_module_decl)
            _model_unit->set_unit_name(resolved_unit_name);
        // Otherwise model_builder::visit_module_name will confirm the discovered
        // name from the AST. Pre-setting it keeps earlier module-less source files
        // in the same logical unit from being named under an anonymous unit.

        k::model::model_builder::visit(*this, _context, *_ast_unit, *_model_unit);
        if (_has_compilation_error) return;

        // ── Implicit import of base standard library (module "k") ───────
        // Every K module automatically imports "k" unless:
        //   - it IS "k" itself (bootstrap: stdlib cannot import itself)
        //   - the user already wrote "import k;" (add_import deduplicates)
        {
            const auto unit_name = _model_unit->get_unit_name().to_string();
            if (unit_name != "k") {
                _model_unit->add_import(k::name("k"));
                // Mark as implicit so it won't trigger unused-import warnings
                if (auto* imp = _model_unit->find_import(k::name("k"))) {
                    imp->implicit = true;
                }
            }
        }

        // ── Import resolution ──────────────────────────────────────────────
        trace("[compiler::parse_sources] import resolution");
        // Build a default resolver (current dir) if none was set by the caller.
        if (!_file_resolver) {
            auto r = std::make_shared<k::path_lookup_file_resolver>();
            r->add_search_dir(std::filesystem::current_path());
            _file_resolver = r;
        }
        k::model::kdi_importer importer(*_model_unit, *_file_resolver, *this,
                                        _enforce_ns_collision);
        importer.import_all();
        // Phase B: eagerly materialise all imported symbols (aggregates, functions,
        // variables) before any resolver pass runs.  This ensures that every
        // imported type is registered in the context before type resolution begins.
        // To switch to lazy loading in the future, simply remove this call.
        importer.materialise_all(_context);
        if (_has_compilation_error) return;

        if(dump) {
            k::model::dump::unit_dump unit_dump(std::cout);
            unit_dump.dump(*_model_unit);
        }

        // ── Phase 4 — Initial resolution pass ────────────────────────────
        if (_plugin_manager && _plugin_manager->has_model_passes()) {
            trace("[compiler::parse_sources] Phase 4 — initial declaration resolution pass for plugins");
            run_declaration_resolution_passes(dump);
            if (_has_compilation_error) return;

            // ── Phase 5 — Model visitor plugin passes ─────────────────────
            trace("[compiler::parse_sources] Phase 5 — executing model plugin passes");
            bool any_modified = false;
            for (const auto& pass : _plugin_manager->get_model_passes()) {
                debug("[compiler::parse_sources] running plugin pass '{}'", {std::string{pass->name()}});
                bool modified = pass->run(*this, *_model_unit, *_context);
                if (_has_compilation_error) return;
                if (modified) {
                    any_modified = true;
                    trace("[compiler::parse_sources] re-running full resolution after pass '{}'", {std::string{pass->name()}});
                    run_resolution_passes(dump);
                    if (_has_compilation_error) return;
                }
            }
            if (!any_modified) {
                run_type_reference_resolution_passes(dump);
                if (_has_compilation_error) return;
            }
        } else {
            trace("[compiler::parse_sources] Phase 4 — complete resolution pass");
            run_resolution_passes(dump);
            if (_has_compilation_error) return;
        }

        // ── Phase C — unused-import check ─────────────────────────────────
        trace("[compiler::parse_sources] unused-import check");
        // Must run after all resolver passes so that the 'used' flags are set.
        importer.check_unused_imports();

        process_generation(optimize, dump);
    } catch (k::model::context_resolution_error& e) {
        report(e.get_diagnostic());
        _has_compilation_error = true;
        throw;
    } catch (k::log::compiler_error& e) {
        // Some model helpers throw a diagnostic without posting it to the logger.
        if (!_has_compilation_error) report(e.get_diagnostic());
        _has_compilation_error = true;
        throw;
    } catch (std::exception& e) {
        auto diag = k::log::diagnostic::make_fatal(
            static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F001),
            "Unexpected compiler exception: {0}",
            {e.what()}
        );
        report(diag);
        _has_compilation_error = true;
        throw k::log::compiler_error(std::move(diag));
    }
}

bool compiler::has_main_method() const {
    return get_unit()!=nullptr && get_unit()->has_main_method();
}

void compiler::process_generation(bool optimize, bool dump) {
    if (_has_compilation_error) return;

    trace("[compiler::process_generation] verifying mangled names");
    verify_mangled_names();

    trace("[compiler::process_generation] initializing LLVM module");
    _context->init_module(_model_unit->get_unit_name());

    if (_target) {
        _context->module().setDataLayout(_target->createDataLayout());
        _context->module().setTargetTriple(k::llvm_target_triple_arg(_target->getTargetTriple()));
    }

    if(dump) {
        std::cout << "#" << std::endl << "# Generate declarations in LLVM module" << std::endl << "#" << std::endl;
    }
    trace("[compiler::process_generation] declaration generation");
    k::model::gen::declaration_generator gen_decl(*this, *this, _context, *_model_unit);

    _model_unit->accept(gen_decl);
    if (_has_compilation_error) return;

    if(dump) {
        std::cout << "#" << std::endl << "# Generate implementation in LLVM module" << std::endl << "#" << std::endl;
    }
    trace("[compiler::process_generation] implementation generation");
    k::model::gen::implementation_generator gen_impl(*this, *this, _context, *_model_unit);

    _model_unit->accept(gen_impl);
    if (_has_compilation_error) return;
    gen_impl.finalize_debug_info();
    if (!verify_gen_code()) return;
    if(dump) {
        dump_gen_code();
    }
    if (_ir_output_options.emit_raw_ir) {
        emit_ir(_ir_output_options.raw_ir_file);
    }

    if (optimize) {
        trace("[compiler::process_generation] optimization");
        if(dump) {
            std::cout << "#" << std::endl << "# Optimize LLVM module" << std::endl << "#" << std::endl;
        }
        optimize_gen_code();
        if (_has_compilation_error || !verify_gen_code()) return;
        if(dump) {
            dump_gen_code();
        }
        if (_ir_output_options.emit_opt_ir) {
            emit_ir(_ir_output_options.opt_ir_file);
        }
    }
}

void compiler::dump_gen_code() {
    if (_has_compilation_error) return;
    _context->module().print(llvm::outs(), nullptr);
}

void compiler::set_ir_output_options(const IrOutputOptions& opts) {
    _ir_output_options = opts;
    // Providing a file path implicitly enables the corresponding flag
    if (!opts.raw_ir_file.empty()) {
        _ir_output_options.emit_raw_ir = true;
    }
    if (!opts.opt_ir_file.empty()) {
        _ir_output_options.emit_opt_ir = true;
    }
}

void compiler::set_debug_info_options(const DebugInfoOptions& opts) {
    _debug_info_options = opts;
    if (_debug_info_options.dwarf_version == 0) {
        _debug_info_options.dwarf_version = 5;
    }
}

void compiler::set_file_resolver(std::shared_ptr<k::file_resolver> resolver) {
    _file_resolver = std::move(resolver);
}

void compiler::set_enforce_ns_collision(bool enforce) {
    _enforce_ns_collision = enforce;
}

void compiler::set_extra_object_files(std::vector<std::string> paths) {
    _extra_object_files = std::move(paths);
}

void compiler::set_extra_library_dirs(std::vector<std::string> dirs) {
    _extra_library_dirs = std::move(dirs);
}

void compiler::set_extra_libraries(std::vector<std::string> libs) {
    _extra_libraries = std::move(libs);
}

void compiler::set_log_level(log::diagnostic::severity level) {
    _log_level = level;
}

void compiler::set_ignored_diagnostic_codes(std::vector<unsigned int> codes) {
    _ignored_diagnostic_codes = std::set<unsigned int>(codes.begin(), codes.end());
}

void compiler::add_ignored_diagnostic_code(unsigned int code) {
    _ignored_diagnostic_codes.insert(code);
}

void compiler::set_log_file(const std::string& path) {
    if (path.empty()) {
        _log_stream = nullptr;
        _log_file_stream.reset();
    } else if (path == "stderr") {
        _log_stream = &std::cerr;
        _log_file_stream.reset();
    } else {
        _log_file_stream = std::make_unique<std::ofstream>(path, std::ios::out | std::ios::trunc);
        if (!_log_file_stream->is_open()) {
            std::cerr << "Warning: cannot open log file '" << path << "', falling back to stdout." << std::endl;
            _log_file_stream.reset();
            _log_stream = nullptr;
        } else {
            _log_stream = _log_file_stream.get();
        }
    }
}

void compiler::emit_ir(const std::string& filepath) {
    if (_has_compilation_error) return;
    if (filepath.empty()) {
        _context->module().print(llvm::outs(), nullptr);
    } else {
        std::error_code ec;
        llvm::raw_fd_ostream os(filepath, ec, llvm::sys::fs::OF_Text);
        if (ec) {
            llvm::errs() << "Could not open IR output file '" << filepath << "': " << ec.message() << "\n";
            return;
        }
        _context->module().print(os, nullptr);
    }
}

void compiler::resolve_ir_filenames(const std::string& output_file) {
    if (output_file.empty()) {
        return;
    }
    std::filesystem::path base(output_file);
    // Remove any existing extension to build a clean stem
    std::filesystem::path stem = base.parent_path() / base.stem();

    if (_ir_output_options.emit_raw_ir && _ir_output_options.raw_ir_file.empty()) {
        _ir_output_options.raw_ir_file = stem.string() + ".raw.ll";
    }
    if (_ir_output_options.emit_opt_ir && _ir_output_options.opt_ir_file.empty()) {
        _ir_output_options.opt_ir_file = stem.string() + ".opt.ll";
    }
}

namespace {

/// Human-readable description of a model element, used in mangled-name diagnostics.
std::string describe_element(const k::model::named_element& elem) {
    const std::string fq = elem.get_fq_name();
    return fq.empty() ? elem.get_short_name() : fq;
}

} // anonymous namespace

void compiler::verify_mangled_names() {
    // Preserve the first declaration for detailed collision diagnostics.
    std::unordered_map<std::string, const k::model::named_element*> seen;

    const auto same_native_contract = [&](const k::model::named_element& first,
                                         const k::model::named_element& second) {
        auto left = dynamic_cast<const k::model::function*>(&first);
        auto right = dynamic_cast<const k::model::function*>(&second);
        if (!left || !right || !left->is_extern() || !right->is_extern()) return false;
        const auto return_type = [&](const k::model::function& fn) {
            return fn.get_return_type() ? std::const_pointer_cast<k::model::type>(fn.get_return_type())
                : _context->from_string("void");
        };
        if (!k::model::type::are_layout_equal(return_type(*left), return_type(*right))
            || left->parameters().size() != right->parameters().size()
            || left->get_throws_spec().size() != right->get_throws_spec().size()) return false;
        for (size_t i = 0; i < left->parameters().size(); ++i) {
            if (!k::model::type::are_layout_equal(
                    left->parameters()[i]->get_type(), right->parameters()[i]->get_type())
                || left->parameters()[i]->is_ffi_cstring()
                    != right->parameters()[i]->is_ffi_cstring()
                || left->parameters()[i]->is_varargs()
                    != right->parameters()[i]->is_varargs()) return false;
        }
        for (size_t i = 0; i < left->get_throws_spec().size(); ++i) {
            if (!k::model::type::are_layout_equal(
                    std::const_pointer_cast<k::model::type>(left->get_throws_spec()[i]),
                    std::const_pointer_cast<k::model::type>(right->get_throws_spec()[i]))) return false;
        }
        return true;
    };
    const auto is_native_dependency = [](const k::model::function& fn) {
        auto owner = fn.parent<const k::model::ns>();
        return owner && owner->get_short_name().starts_with("__kdi_private_");
    };
    const auto same_native_declaration = [&](const k::model::named_element& first,
                                            const k::model::named_element& second) {
        auto left = dynamic_cast<const k::model::function*>(&first);
        auto right = dynamic_cast<const k::model::function*>(&second);
        if (!left || !right) return false;
        if (!is_native_dependency(*left) && !is_native_dependency(*right)
            && left->is_external() && right->is_external()
            && left->is_extern() && right->is_extern()) return true;
        if (!is_native_dependency(*left) && !is_native_dependency(*right)
            && (left->get_visibility() != k::model::PRIVATE
                || right->get_visibility() != k::model::PRIVATE)) return false;
        return same_native_contract(first, second);
    };

    std::unordered_map<std::string, std::vector<const k::model::function*>> callable_symbols;
    const auto check_callable = [&](const k::model::function& fn) {
        if (fn.get_mangled_name().empty()) return;
        auto& previous = callable_symbols[fn.get_mangled_name()];
        for (const auto* other : previous) {
            if (other == &fn) return;
            if (!other->is_extern() && !fn.is_extern()) continue;
            // Public aliases may have different K contracts; their LLVM
            // prototypes are checked when declarations are emitted.
            const bool private_contract = is_native_dependency(*other)
                || is_native_dependency(fn)
                || other->get_visibility() == k::model::PRIVATE
                || fn.get_visibility() == k::model::PRIVATE;
            if (other->is_extern() && fn.is_extern()
                && (!private_contract || same_native_contract(*other, fn))) continue;
            auto diag = k::log::diagnostic::make_fatal(
                static_cast<unsigned int>(k::diag::codegen_diag::ERR_DUPLICATE_MANGLED_NAME),
                "Native symbol '{0}' has incompatible declarations '{1}' and '{2}'",
                {fn.get_mangled_name(), describe_element(*other), describe_element(fn)});
            report(diag);
            throw k::log::compiler_error(std::move(diag));
        }
        previous.push_back(&fn);
    };

    const auto check = [&](const k::model::named_element& elem, const char* kind) {
        const std::string& mangled = elem.get_mangled_name();
        const std::string who = describe_element(elem);
        if (mangled.empty()) {
            auto diag = k::log::diagnostic::make_fatal(
                static_cast<unsigned int>(k::diag::codegen_diag::ERR_MANGLED_NAME_EMPTY),
                "Internal error: {0} '{1}' has an empty mangled name",
                {kind, who});
            report(diag);
            throw k::log::compiler_error(std::move(diag));
        }
        auto [it, inserted] = seen.emplace(mangled, &elem);
        const auto fn = dynamic_cast<const k::model::function*>(&elem);
        const auto previous_fn = inserted ? nullptr
            : dynamic_cast<const k::model::function*>(it->second);
        if (!inserted && (describe_element(*it->second) != who
                || (fn && previous_fn && fn != previous_fn && fn->is_extern() && previous_fn->is_extern()))
            && !same_native_declaration(*it->second, elem)) {
            auto diag = k::log::diagnostic::make_fatal(
                static_cast<unsigned int>(k::diag::codegen_diag::ERR_DUPLICATE_MANGLED_NAME),
                "Internal error: {0} '{1}' and '{2}' both mangle to '{3}'; "
                "distinct entities must never share a mangled name",
                {kind, who, describe_element(*it->second), mangled});
            report(diag);
            throw k::log::compiler_error(std::move(diag));
        }
    };

    std::function<void(const std::shared_ptr<k::model::element>&)> walk =
        [&](const std::shared_ptr<k::model::element>& elem) {
            if (!elem) return;

            if (auto fn = std::dynamic_pointer_cast<k::model::function>(elem)) {
                // Template definitions are blueprints; deleted functions are never emitted
                // and legitimately carry no mangled name. Generic-function facades are
                // never emitted (they forward to the erased synthesis).
                if (!fn->is_template() && !fn->is_deleted() && !fn->get_erased_target()) {
                    check(*fn, "function");
                    check_callable(*fn);
                }
                return;
            }
            if (auto un = std::dynamic_pointer_cast<k::model::union_type_def>(elem)) {
                if (!un->is_template()) check(*un, "union");
                return;
            }
            if (auto en = std::dynamic_pointer_cast<k::model::enumeration>(elem)) {
                check(*en, "enumeration");
                return;
            }
            if (auto agg = std::dynamic_pointer_cast<k::model::aggregate>(elem)) {
                if (agg->is_template()) return; // blueprint: children are not emitted either
                check(*agg, "aggregate");
                for (const auto& child : agg->get_children()) walk(child);
                return;
            }
            if (auto nspace = std::dynamic_pointer_cast<k::model::ns>(elem)) {
                for (const auto& child : nspace->get_children()) walk(child);
                return;
            }
        };

    if (_model_unit) {
        walk(_model_unit->get_root_namespace());
        for (const auto& [descriptor, fn] : _model_unit->get_imported_functions())
            if (fn) check_callable(*fn);
        for (const auto& [name, agg] : _model_unit->get_imported_aggregates()) {
            for (const auto& child : agg->get_children()) {
                if (auto method = std::dynamic_pointer_cast<k::model::imported_method>(child);
                    method && !method->is_deleted() && !method->is_abstract_func())
                    check_callable(*method);
            }
        }
    }
}

bool compiler::verify_gen_code() {
    std::string errors;
    llvm::raw_string_ostream err_stream(errors);
    bool has_errors = llvm::verifyModule(_context->module(), &err_stream);
    if (has_errors) {
        error(static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_F055),
              "Internal compiler error: generated LLVM module failed verification:\n{}",
              {errors});
    }
    return !has_errors;
}

void compiler::optimize_gen_code() {
    if (_has_compilation_error || !verify_gen_code()) return;
    // TODO switch to new pass manager
    std::shared_ptr<llvm::legacy::FunctionPassManager> passes;

    // Initialize Function pass manager
    passes = std::make_shared<llvm::legacy::FunctionPassManager>(&_context->module());
    // Do simple "peephole" optimizations and bit-twiddling options.
    passes->add(llvm::createInstructionCombiningPass());
    // Re-associate expressions.
    passes->add(llvm::createReassociatePass());
    // Eliminate Common SubExpressions.
    passes->add(llvm::createGVNPass());
    // Eliminate chains of dead computations.
    passes->add(llvm::createDeadCodeEliminationPass());
    // Simplify the control flow graph (deleting unreachable blocks, etc).
    passes->add(llvm::createCFGSimplificationPass());

    passes->doInitialization();

    for(auto& func : _context->module()) {
        passes->run(func);
    }
}

std::unique_ptr<k::model::gen::jit> compiler::to_jit(bool init_runtime) {

    if (!check_export_symbol_output(false)) return nullptr;
    if (_has_compilation_error || !verify_gen_code()) {
        return nullptr;
    }

    auto jit = model::gen::jit::create(shared_from_this());
    if (!jit) {
        error(static_cast<unsigned int>(k::diag::compiler_diag::ERR_JIT_INSTANTIATION_FAILED),
              "Failed to instantiate the JIT execution engine");
        return nullptr;
    }
    std::unique_ptr<llvm::Module> module = std::move(_context->_module);
    std::unique_ptr<llvm::LLVMContext> context = _context->move_llvm_context();
    jit->add_module(llvm::orc::ThreadSafeModule(std::move(module), std::move(context)));

    if (init_runtime) {
        if (auto err = jit->initialize_runtime()) {
            error(static_cast<unsigned int>(k::diag::compiler_diag::ERR_JIT_INSTANTIATION_FAILED),
                  "Failed to initialize the JIT runtime: {0}", {llvm::toString(std::move(err))});
            return nullptr;
        }
    }

    return jit;
}

bool compiler::gen_object_file(const std::string& output_file) {
    if (!check_export_symbol_output(false)) return false;
    return emit_object_file(output_file, false);
}

bool compiler::emit_object_file(const std::string& output_file, bool position_independent) {
    if (_has_compilation_error || !verify_gen_code()) return false;

    // Link-time -fPIC cannot change relocations already emitted into an object.
    // Keep the caller's target intact for executable, standalone object and JIT use.
    std::unique_ptr<llvm::TargetMachine> pic_target;
    auto* emission_target = _target;
    if (position_independent && _target->getRelocationModel() != llvm::Reloc::PIC_) {
        pic_target.reset(_target->getTarget().createTargetMachine(
            k::llvm_target_triple_arg(_target->getTargetTriple()),
            _target->getTargetCPU(), _target->getTargetFeatureString(),
            _target->Options, llvm::Reloc::PIC_,
            _target->getCodeModel(), _target->getOptLevel()));
        if (!pic_target) {
            llvm::errs() << "Could not create a position-independent target machine";
            return false;
        }
        emission_target = pic_target.get();
    }

    // Each linked K unit contributes its Unit descriptor to an ELF section.
    // The accessor is emitted into this object (rather than into JIT modules)
    // so the final image can discover all contributions retained by the linker.
    auto& module = _context->module();
    const std::string unit_rtti_name =
        k::model::mangler::mangle_rtti_unit(_model_unit->get_unit_name());
    if (!module.getFunction("__k_rtti_manifest_v1")) {
        if (auto* unit_descriptor = module.getNamedGlobal(unit_rtti_name)) {
            llvm::LLVMContext& llvm_context = **_context;
            auto* i32 = llvm::Type::getInt32Ty(llvm_context);
            auto* ptr = llvm::PointerType::get(llvm_context, 0);
            auto* entry_type = llvm::StructType::get(llvm_context, {i32, i32, ptr});
            constexpr uint32_t abi_version = 2;
            const uint32_t entry_size = static_cast<uint32_t>(
                module.getDataLayout().getTypeAllocSize(entry_type).getFixedValue());
            auto* entry_value = llvm::ConstantStruct::get(entry_type, {
                llvm::ConstantInt::get(i32, abi_version),
                llvm::ConstantInt::get(i32, entry_size),
                unit_descriptor
            });
            auto* entry = new llvm::GlobalVariable(
                module, entry_type, true, llvm::GlobalValue::PrivateLinkage,
                entry_value, unit_rtti_name + "_manifest_entry_v2");
            entry->setSection("k_rtti_units");
            entry->setAlignment(module.getDataLayout().getABITypeAlign(entry_type));
            llvm::appendToUsed(module, {entry});

            auto* accessor_type = llvm::FunctionType::get(i32, {ptr, ptr}, false);
            auto* accessor = llvm::Function::Create(
                accessor_type, llvm::GlobalValue::WeakAnyLinkage,
                "__k_rtti_manifest_v1", module);
            accessor->setVisibility(llvm::GlobalValue::ProtectedVisibility);
            accessor->setDSOLocal(true);
            auto* start = new llvm::GlobalVariable(
                module, ptr, false, llvm::GlobalValue::ExternalLinkage,
                nullptr, "__start_k_rtti_units");
            auto* stop = new llvm::GlobalVariable(
                module, ptr, false, llvm::GlobalValue::ExternalLinkage,
                nullptr, "__stop_k_rtti_units");
            start->setVisibility(llvm::GlobalValue::HiddenVisibility);
            stop->setVisibility(llvm::GlobalValue::HiddenVisibility);
            start->setDSOLocal(true);
            stop->setDSOLocal(true);

            auto* block = llvm::BasicBlock::Create(llvm_context, "entry", accessor);
            llvm::IRBuilder<> builder(block);
            auto* intptr = module.getDataLayout().getIntPtrType(llvm_context);
            auto* start_address = builder.CreatePtrToInt(start, intptr);
            auto* stop_address = builder.CreatePtrToInt(stop, intptr);
            auto* byte_size = builder.CreateSub(stop_address, start_address);
            auto* count = builder.CreateUDiv(
                byte_size, llvm::ConstantInt::get(intptr, entry_size));
            builder.CreateStore(start, accessor->getArg(0));
            builder.CreateStore(builder.CreateIntCast(count, i32, false), accessor->getArg(1));
            builder.CreateRet(llvm::ConstantInt::get(i32, 0));
        }
    }

    resolve_ir_filenames(output_file);
    std::error_code EC;
    llvm::raw_fd_ostream dest(output_file, EC, llvm::sys::fs::OF_None);
    if (EC) {
        llvm::errs() << "Could not open file: " << EC.message();
        return false;
    }

    llvm::legacy::PassManager pass;
    auto FileType = llvm::CodeGenFileType::ObjectFile;

    if (emission_target->addPassesToEmitFile(pass, dest, nullptr, FileType)) {
        llvm::errs() << "TargetMachine can't emit a file of this type";
        return false;
    }

    pass.run(_context->module());
    dest.flush();
    return true;

}


} // k
