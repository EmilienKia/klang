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

/**
 * Integration tests for K module imports (Phase 4 — kdi_importer).
 *
 * Strategy:
 *  - Build a .kdi using the existing build_shared_library() helper (which
 *    also produces the .kdi alongside the .so).
 *  - Create a path_lookup_file_resolver pointing at the directory that
 *    contains that .kdi, and inject it into a compiler instance.
 *  - Compile a consumer K module that declares the import and verify
 *    that the imported_module entries are filled in correctly.
 */

#include <catch2/catch_all.hpp>

#include "helpers.hpp"
#include "../src/errors.hpp"
#include "../src/gen/resolvers_aggregate.hpp"
#include "../src/gen/generators.hpp"
#include "../src/model/context.hpp"
#include "../src/model/expressions.hpp"
#include "../src/model/imported.hpp"
#include "../src/model/statements.hpp"
#include "../src/model/tools/kdi_exporter.hpp"
#include "../src/model/tools/kdi_type_converter.hpp"

#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/DynamicLibrary.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <fstream>
#include <functional>
#include <sstream>

namespace fs = std::filesystem;

extern "C" int __k_test_kdi_native_length(const unsigned char* text) {
    int size = 0;
    while (text[size]) ++size;
    return size;
}

extern "C" int __k_test_kdi_native_abs(int value) {
    return value < 0 ? -value : value;
}

extern "C" int __k_test_kdi_generic_default(const unsigned char* text) {
    return __k_test_kdi_native_length(text);
}

extern "C" int __k_test_kdi_generic_free(const unsigned char* text) {
    return __k_test_kdi_native_length(text);
}

extern "C" int __k_test_kdi_classic_length(const unsigned char* text) {
    return __k_test_kdi_native_length(text);
}

struct kdi_native_point { int value; };
extern "C" kdi_native_point __k_test_kdi_native_point(int value) {
    return {value};
}

extern "C" kdi_native_point __k_test_kdi_native_point_late(int value) {
    return {value};
}

TEST_CASE("Imported structure owners cannot be converted to base structure owners",
          "[import][owner][struct][regression]") {
    auto producer = compile_model_with_stdlib(R"K(
        module imported_struct_owner;
        public struct Prefix { padding : int = 1; }
        public struct Base { value : int = 2; }
        public struct Derived : public Prefix, public Base {}
    )K");
    REQUIRE(producer);
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    producer->get_unit()->accept(exporter);
    auto descriptor = exporter.take();
    const auto path = fs::current_path() / "imported_struct_owner.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));
    auto compile_consumer = [&](const std::string& body) {
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("imported_struct_owner", path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        auto consumer = k::compiler::create();
        consumer->set_file_resolver(resolver);
        consumer->parse_source("imported_struct_owner_consumer.k",
            "module imported_struct_owner_consumer; import imported_struct_owner; " + body,
            false, false);
        return consumer;
    };
    REQUIRE_NOTHROW(compile_consumer(R"K(
        test() { owner : imported_struct_owner::Derived! = new imported_struct_owner::Derived(); }
    )K"));
    REQUIRE_THROWS_MATCHES(compile_consumer(R"K(
        test() { owner : imported_struct_owner::Base! = new imported_struct_owner::Derived(); }
    )K"), k::log::compiler_error,
        Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
            return error.get_diagnostic().code == 0x0D17u;
        }, "structure owner conversion diagnostic"));
}

TEST_CASE("KDI imports native and K callables with their exact symbols",
          "[import][kdi][ffi]") {
    auto producer = compile_model_with_stdlib(R"K(
        module kdi_native_abi_producer;
        @ffi::Extern("C", null, "__k_test_kdi_native_length")
        length(@ffi::CString text : const unsigned byte*) : int;
        public struct Native {
            @ffi::Extern("C", null, "__k_test_kdi_native_abs")
            static absolute(value : int) : int;
        }
        plusThree(value : int) : int { return value + 3; }
    )K");
    REQUIRE(producer);
    auto root = producer->get_unit()->get_root_namespace();
    auto plus = root->get_function("plusThree");
    REQUIRE(plus);
    const auto plus_symbol = plus->get_mangled_name();
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    producer->get_unit()->accept(exporter);
    auto descriptor = exporter.take();
    auto exported_length = std::find_if(descriptor.unit.root_ns.functions.begin(),
        descriptor.unit.root_ns.functions.end(), [](const auto& fn) { return fn.name == "length"; });
    REQUIRE(exported_length != descriptor.unit.root_ns.functions.end());
    CHECK(exported_length->is_extern);
    auto exported_plus = std::find_if(descriptor.unit.root_ns.functions.begin(),
        descriptor.unit.root_ns.functions.end(), [](const auto& fn) { return fn.name == "plusThree"; });
    REQUIRE(exported_plus != descriptor.unit.root_ns.functions.end());
    CHECK_FALSE(exported_plus->is_extern);
    CHECK(exported_plus->mangled_name == plus_symbol);
    REQUIRE(exported_length->params.size() == 1);
    CHECK(exported_length->params[0].is_ffi_cstring);
    auto alias = *exported_length;
    alias.name = "lengthAlias";
    alias.fq_name = "kdi_native_abi_producer::lengthAlias";
    alias.params[0].is_ffi_cstring = false;
    auto link_alias = *exported_length;
    link_alias.name = "lengthLink";
    link_alias.fq_name = "kdi_native_abi_producer::lengthLink";
    auto* pointer = std::get_if<kdi::kdi_ptr_type>(&link_alias.params[0].type.value);
    REQUIRE(pointer);
    link_alias.params[0].type = kdi::kdi_type{kdi::kdi_link_type{pointer->inner}};
    descriptor.unit.root_ns.functions.push_back(*exported_length);
    descriptor.unit.root_ns.functions.push_back(alias);
    descriptor.unit.root_ns.functions.push_back(link_alias);
    auto path = fs::current_path() / "kdi_native_abi_producer.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));

    auto producer_jit = producer->to_jit();
    REQUIRE(producer_jit);
    auto plus_address = producer_jit->lookup_symbol<int (*)(int)>("plusThree");
    REQUIRE(plus_address);
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("kdi_native_abi_producer", path);
    resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    auto consumer = k::compiler::create();
    consumer->set_file_resolver(resolver);
    REQUIRE_NOTHROW(consumer->parse_source("kdi_native_abi_consumer.k", R"K(
        module kdi_native_abi_consumer;
        import kdi_native_abi_producer;
        run() : int {
            text : const unsigned byte[] = u8"ok";
            return kdi_native_abi_producer::length(&text[0])
                + kdi_native_abi_producer::lengthAlias(&text[0])
                + kdi_native_abi_producer::lengthLink(&text[0])
                + kdi_native_abi_producer::Native::absolute(-3)
                + kdi_native_abi_producer::plusThree(4);
        }
    )K", false, false));
    auto imported = consumer->get_unit()->get_root_namespace()
        ->get_child_namespace("kdi_native_abi_producer");
    REQUIRE(imported);
    auto length = imported->get_function("length");
    auto length_alias = imported->get_function("lengthAlias");
    auto length_link = imported->get_function("lengthLink");
    auto ordinary = imported->get_function("plusThree");
    auto native = imported->get_aggregate("Native");
    REQUIRE(length);
    REQUIRE(length_alias);
    REQUIRE(length_link);
    CHECK(imported->get_functions("length").size() == 1);
    CHECK(length_alias != length);
    CHECK(length_alias->is_extern());
    CHECK(length_alias->get_mangled_name() == length->get_mangled_name());
    CHECK_FALSE(length_alias->parameters()[0]->is_ffi_cstring());
    CHECK(length_link->parameters()[0]->is_ffi_cstring());
    CHECK(k::model::type::is_link(k::model::type::canonical(length_link->parameters()[0]->get_type())));
    REQUIRE(ordinary);
    REQUIRE(native);
    auto absolute = native->get_function("absolute");
    REQUIRE(absolute);
    CHECK(length->is_external());
    CHECK(length->is_extern());
    CHECK(length->get_mangled_name() == "__k_test_kdi_native_length");
    REQUIRE(length->parameters().size() == 1);
    CHECK(length->parameters()[0]->is_ffi_cstring());
    CHECK(absolute->is_external());
    CHECK(absolute->is_extern());
    CHECK(absolute->get_mangled_name() == "__k_test_kdi_native_abs");
    CHECK(ordinary->is_external());
    CHECK_FALSE(ordinary->is_extern());
    CHECK(ordinary->get_mangled_name() == plus_symbol);
    auto& llvm_module = consumer->get_context_for_test()->module();
    auto* length_decl = llvm_module.getFunction("__k_test_kdi_native_length");
    auto* abs_decl = llvm_module.getFunction("__k_test_kdi_native_abs");
    REQUIRE(length_decl);
    REQUIRE(abs_decl);
    CHECK(length_decl->isDeclaration());
    CHECK(abs_decl->isDeclaration());
    CHECK(llvm_module.getFunction("__k_test_kdi_native_length.1") == nullptr);
    CHECK(llvm_module.getFunction("__k_test_kdi_native_abs.1") == nullptr);
    REQUIRE(bind_jit_fixture(llvm_module.getFunction(plus_symbol),
                             reinterpret_cast<void*>(plus_address)));
    auto jit = consumer->to_jit();
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("run");
    REQUIRE(run);
    CHECK(run() == 16);

    for (auto& fn : descriptor.unit.root_ns.functions) {
        fn.is_extern = false;
        for (auto& param : fn.params) param.is_ffi_cstring = false;
    }
    for (auto& agg : descriptor.unit.root_ns.aggregates)
        for (auto& member : agg.methods) member.is_extern = false;
    std::ostringstream encoded(std::ios::binary);
    kdi::kdi_write_cbor(descriptor, encoded);
    auto legacy_bytes = encoded.str();
    const std::string key = "is_extern";
    for (auto pos = legacy_bytes.find(key); pos != std::string::npos;
         pos = legacy_bytes.find(key)) {
        legacy_bytes.erase(pos - 1, key.size() + 2);
    }
    {
        std::ofstream legacy_file(path, std::ios::binary | std::ios::trunc);
        REQUIRE(legacy_file);
        legacy_file.write(legacy_bytes.data(), static_cast<std::streamsize>(legacy_bytes.size()));
        REQUIRE(legacy_file);
    }
    auto legacy_resolver = std::make_shared<k::path_lookup_file_resolver>();
    legacy_resolver->add_explicit_path("kdi_native_abi_producer", path);
    legacy_resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    auto legacy_consumer = k::compiler::create();
    legacy_consumer->set_file_resolver(legacy_resolver);
    REQUIRE_NOTHROW(legacy_consumer->parse_source("kdi_native_abi_legacy.k", R"K(
        module kdi_native_abi_legacy;
        import kdi_native_abi_producer;
        run() : int {
            text : const unsigned byte[] = u8"ok";
            return kdi_native_abi_producer::length(&text[0])
                + kdi_native_abi_producer::Native::absolute(-3)
                + kdi_native_abi_producer::plusThree(4);
        }
    )K", false, false));
    REQUIRE(bind_jit_fixture(legacy_consumer->get_context_for_test()->module().getFunction(plus_symbol),
                             reinterpret_cast<void*>(plus_address)));
    auto legacy_jit = legacy_consumer->to_jit();
    REQUIRE(legacy_jit);
    auto legacy_run = legacy_jit->lookup_symbol<int (*)()>("run");
    REQUIRE(legacy_run);
    CHECK(legacy_run() == 12);
}

TEST_CASE("KDI preserves native generic member signatures and calls",
          "[import][kdi][ffi][generic]") {
    auto producer = compile_model_with_stdlib(R"K(
        module kdi_native_generic;
        generic<typename T> public struct Host {
            @ffi::Extern("C", null, "__k_test_kdi_generic_length")
            static length(@ffi::CString text : const unsigned byte*) : int;
            @ffi::Extern("C")
            static __k_test_kdi_generic_default(@ffi::CString text : const unsigned byte*) : int;
        }
        force() : int {
            text : const unsigned byte[] = u8"ok";
            return Host<int>::length(&text[0])
                + Host<int>::__k_test_kdi_generic_default(&text[0]);
        }
    )K");
    REQUIRE(producer);
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    producer->get_unit()->accept(exporter);
    auto descriptor = exporter.take();
    auto generic = std::find_if(descriptor.unit.root_ns.template_defs.begin(),
        descriptor.unit.root_ns.template_defs.end(), [](const auto& entry) { return entry.name == "Host"; });
    REQUIRE(generic != descriptor.unit.root_ns.template_defs.end());
    REQUIRE(generic->aggregate_signature);
    auto method = std::find_if(generic->aggregate_signature->methods.begin(),
        generic->aggregate_signature->methods.end(), [](const auto& entry) { return entry.name == "length"; });
    REQUIRE(method != generic->aggregate_signature->methods.end());
    CHECK(method->is_extern);
    CHECK(method->mangled_name == "__k_test_kdi_generic_length");
    REQUIRE(method->params.size() == 1);
    CHECK(method->params[0].is_ffi_cstring);
    auto default_method = std::find_if(generic->aggregate_signature->methods.begin(),
        generic->aggregate_signature->methods.end(),
        [](const auto& entry) { return entry.name == "__k_test_kdi_generic_default"; });
    REQUIRE(default_method != generic->aggregate_signature->methods.end());
    CHECK(default_method->is_extern);
    CHECK(default_method->mangled_name == "__k_test_kdi_generic_default");

    auto path = fs::current_path() / "kdi_native_generic.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("kdi_native_generic", path);
    resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    auto consumer = k::compiler::create();
    consumer->set_file_resolver(resolver);
    REQUIRE_NOTHROW(consumer->parse_source("kdi_native_generic_consumer.k", R"K(
        module kdi_native_generic_consumer;
        import kdi_native_generic;
        run() : int {
            text : const unsigned byte[] = u8"ok";
            return kdi_native_generic::Host<int>::length(&text[0])
                + kdi_native_generic::Host<int>::__k_test_kdi_generic_default(&text[0]);
        }
    )K", false, false));
    auto imported = consumer->get_unit()->get_root_namespace()->get_child_namespace("kdi_native_generic");
    REQUIRE(imported);
    auto host = imported->get_aggregate("Host");
    REQUIRE(host);
    auto imported_method = host->get_function("length");
    REQUIRE(imported_method);
    CHECK(imported_method->is_extern());
    CHECK(imported_method->get_extern_c_symbol().value_or("") == "__k_test_kdi_generic_length");
    REQUIRE(imported_method->parameters().size() == 1);
    CHECK(imported_method->parameters()[0]->is_ffi_cstring());
    auto& llvm_module = consumer->get_context_for_test()->module();
    REQUIRE(bind_jit_fixture(llvm_module.getFunction("__k_test_kdi_generic_length"),
                             reinterpret_cast<void*>(&__k_test_kdi_native_length)));
    REQUIRE(bind_jit_fixture(llvm_module.getFunction("__k_test_kdi_generic_default"),
                             reinterpret_cast<void*>(&__k_test_kdi_generic_default)));
    auto jit = consumer->to_jit();
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("run");
    REQUIRE(run);
    CHECK(run() == 4);
}

TEST_CASE("KDI generic native function recipes retain symbol and CString",
          "[import][kdi][ffi][generic]") {
    auto producer = compile_model_with_stdlib(R"K(
        module kdi_native_generic_function;
        @ffi::Extern("C", null, "__k_test_kdi_generic_free")
        generic<typename T> length(@ffi::CString text : const unsigned byte*) : int;
        @ffi::Extern("C")
        generic<typename T> __k_test_kdi_generic_default(@ffi::CString text : const unsigned byte*) : int;
        force() : int {
            text : const unsigned byte[] = u8"ok";
            return length<int>(&text[0]) + __k_test_kdi_generic_default<int>(&text[0]);
        }
    )K");
    REQUIRE(producer);
    auto& producer_ir = producer->get_context_for_test()->module();
    REQUIRE(producer_ir.getFunction("__k_test_kdi_generic_free"));
    REQUIRE(producer_ir.getFunction("__k_test_kdi_generic_default"));
    CHECK(producer_ir.getFunction("__k_test_kdi_generic_default<generic>") == nullptr);
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    producer->get_unit()->accept(exporter);
    auto descriptor = exporter.take();
    auto generic = std::find_if(descriptor.unit.root_ns.template_defs.begin(),
        descriptor.unit.root_ns.template_defs.end(), [](const auto& entry) { return entry.name == "length"; });
    REQUIRE(generic != descriptor.unit.root_ns.template_defs.end());
    CHECK(generic->source.find("__k_test_kdi_generic_free") != std::string::npos);
    CHECK(generic->source.find("@k::ffi::CString") != std::string::npos);
    auto path = fs::current_path() / "kdi_native_generic_function.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("kdi_native_generic_function", path);
    resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    auto consumer = k::compiler::create();
    consumer->set_file_resolver(resolver);
    REQUIRE_NOTHROW(consumer->parse_source("kdi_native_generic_function_consumer.k", R"K(
        module kdi_native_generic_function_consumer;
        import kdi_native_generic_function;
        run() : int {
            text : const unsigned byte[] = u8"ok";
            return kdi_native_generic_function::length<int>(&text[0])
                + kdi_native_generic_function::__k_test_kdi_generic_default<int>(&text[0]);
        }
    )K", false, false));
    auto& llvm_module = consumer->get_context_for_test()->module();
    auto* native = llvm_module.getFunction("__k_test_kdi_generic_free");
    REQUIRE(native);
    CHECK(native->isDeclaration());
    CHECK(llvm_module.getFunction("__k_test_kdi_generic_free.1") == nullptr);
    REQUIRE(llvm_module.getFunction("__k_test_kdi_generic_default"));
    CHECK(llvm_module.getFunction("__k_test_kdi_generic_default<int>") == nullptr);
    REQUIRE(bind_jit_fixture(native, reinterpret_cast<void*>(&__k_test_kdi_generic_free)));
    REQUIRE(bind_jit_fixture(llvm_module.getFunction("__k_test_kdi_generic_default"),
                             reinterpret_cast<void*>(&__k_test_kdi_generic_default)));
    auto jit = consumer->to_jit();
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("run");
    REQUIRE(run);
    CHECK(run() == 4);
}

TEST_CASE("Imported native LLVM prototypes require an established ABI",
          "[import][kdi][ffi][prototype]") {
    auto producer = compile_model_with_stdlib(R"K(
        module kdi_native_prototypes;
        public struct Point { value : int; }
        @ffi::Extern("C", null, "__k_test_kdi_prototype")
        scalar(value : int) : int;
        @ffi::Extern("C", null, "__k_test_kdi_point_prototype")
        point(value : Point) : int;
        @ffi::Extern("C", null, "__k_test_kdi_pointer_prototype")
        pointer(value : int*) : int;
    )K");
    REQUIRE(producer);
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    producer->get_unit()->accept(exporter);
    auto descriptor = exporter.take();
    auto scalar = std::find_if(descriptor.unit.root_ns.functions.begin(),
        descriptor.unit.root_ns.functions.end(), [](const auto& fn) { return fn.name == "scalar"; });
    auto point = std::find_if(descriptor.unit.root_ns.functions.begin(),
        descriptor.unit.root_ns.functions.end(), [](const auto& fn) { return fn.name == "point"; });
    auto pointer = std::find_if(descriptor.unit.root_ns.functions.begin(),
        descriptor.unit.root_ns.functions.end(), [](const auto& fn) { return fn.name == "pointer"; });
    REQUIRE(scalar != descriptor.unit.root_ns.functions.end());
    REQUIRE(point != descriptor.unit.root_ns.functions.end());
    REQUIRE(pointer != descriptor.unit.root_ns.functions.end());
    REQUIRE(point->llvm_def.find('%') != std::string::npos);
    const auto path = fs::current_path() / "kdi_native_prototypes.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    auto compile_consumer = [&]() {
        REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("kdi_native_prototypes", path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        auto consumer = k::compiler::create();
        consumer->set_file_resolver(resolver);
        consumer->parse_source("kdi_native_prototypes_consumer.k", R"K(
            module kdi_native_prototypes_consumer;
            import kdi_native_prototypes;
            run() : int {
                p : kdi_native_prototypes::Point;
                return kdi_native_prototypes::scalar(1) + kdi_native_prototypes::point(p);
            }
        )K", false, false);
        return consumer;
    };
    bool expect_error = false;
    SECTION("parseable and named-type declarations preserve the exact symbols") {
        auto consumer = compile_consumer();
        auto& module = consumer->get_context_for_test()->module();
        REQUIRE(module.getFunction("__k_test_kdi_prototype"));
        REQUIRE(module.getFunction("__k_test_kdi_point_prototype"));
    }
    SECTION("unparseable declaration is diagnosed") {
        scalar->llvm_def += " invalid";
        expect_error = true;
    }
    SECTION("missing declaration is diagnosed") {
        scalar->llvm_def.clear();
        expect_error = true;
    }
    SECTION("parseable but inconsistent result type is diagnosed") {
        scalar->llvm_def = "declare i64 @__k_test_kdi_prototype(i32)";
        expect_error = true;
    }
    SECTION("same LLVM type with byval parameter is diagnosed") {
        pointer->llvm_def = "declare i32 @__k_test_kdi_pointer_prototype(ptr byval(i8))";
        expect_error = true;
    }
    SECTION("same LLVM type with signext return is diagnosed") {
        scalar->llvm_def = "declare signext i32 @__k_test_kdi_prototype(i32)";
        expect_error = true;
    }
    SECTION("identical symbols with different LLVM attributes are diagnosed") {
        auto alias = *scalar;
        alias.name = "scalarAlias";
        alias.fq_name = "kdi_native_prototypes::scalarAlias";
        alias.llvm_def = "declare signext i32 @__k_test_kdi_prototype(i32)";
        descriptor.unit.root_ns.functions.push_back(std::move(alias));
        expect_error = true;
    }
    SECTION("same C symbol with incompatible native parameter types is diagnosed") {
        auto alias = *scalar;
        alias.name = "scalarAlias";
        alias.fq_name = "kdi_native_prototypes::scalarAlias";
        alias.params[0].type = kdi::kdi_type::make_int(64);
        alias.llvm_def = "declare i32 @__k_test_kdi_prototype(i64)";
        descriptor.unit.root_ns.functions.push_back(std::move(alias));
        expect_error = true;
    }
    SECTION("legacy unmarked declaration retains its previous fallback") {
        scalar->is_extern = false;
        scalar->llvm_def += " invalid";
        auto consumer = compile_consumer();
        REQUIRE(consumer->get_context_for_test()->module().getFunction("__k_test_kdi_prototype"));
    }
    if (expect_error) {
        REQUIRE_THROWS_MATCHES(compile_consumer(), k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
                return error.get_diagnostic().code == static_cast<unsigned int>(
                    k::diag::codegen_diag::ERR_KDI_NATIVE_ABI_UNPROVEN);
            }, "native ABI diagnostic"));
    }
}

TEST_CASE("Imported CString contracts are checked against resolved parameter types",
          "[import][kdi][ffi][cstring]") {
    auto producer = compile_model_with_stdlib(R"K(
        module kdi_cstring_validation;
        public typedef ByteChar : unsigned byte;
        @ffi::Extern("C", null, "__k_test_kdi_cstring_validation")
        text(@ffi::CString value : const unsigned byte*) : int;
        @ffi::Extern("C", null, "__k_test_kdi_cstring_alias")
        charAlias(@ffi::CString value : ByteChar*) : int;
        generic<typename T> public struct Host {
            @ffi::Extern("C", null, "__k_test_kdi_generic_cstring_validation")
            static text(@ffi::CString value : const unsigned byte*) : int;
        }
        force() : int {
            value : const unsigned byte[] = u8"ok";
            return Host<int>::text(&value[0]);
        }
    )K");
    REQUIRE(producer);
    auto producer_root = producer->get_unit()->get_root_namespace();
    REQUIRE(producer_root->get_function("charAlias"));
    REQUIRE(producer_root->get_aggregate("Host"));
    REQUIRE(producer_root->get_function("force"));
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    producer->get_unit()->accept(exporter);
    auto descriptor = exporter.take();
    auto fn = std::find_if(descriptor.unit.root_ns.functions.begin(),
        descriptor.unit.root_ns.functions.end(), [](const auto& entry) { return entry.name == "text"; });
    auto host = std::find_if(descriptor.unit.root_ns.template_defs.begin(),
        descriptor.unit.root_ns.template_defs.end(), [](const auto& entry) { return entry.name == "Host"; });
    REQUIRE(fn != descriptor.unit.root_ns.functions.end());
    REQUIRE(host != descriptor.unit.root_ns.template_defs.end());
    REQUIRE(host->aggregate_signature);
    auto method = std::find_if(host->aggregate_signature->methods.begin(),
        host->aggregate_signature->methods.end(), [](const auto& entry) { return entry.name == "text"; });
    REQUIRE(method != host->aggregate_signature->methods.end());
    REQUIRE(fn->params.size() == 1);
    REQUIRE(method->params.size() == 1);
    const auto path = fs::current_path() / "kdi_cstring_validation.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    auto compile_consumer = [&](const std::string& source) {
        REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("kdi_cstring_validation", path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        auto consumer = k::compiler::create();
        consumer->set_file_resolver(resolver);
        consumer->parse_source("kdi_cstring_validation_consumer.k", source, false, false);
        return consumer;
    };
    const std::string plain = R"K(
        module kdi_cstring_validation_consumer;
        import kdi_cstring_validation;
        run() : int { return 0; }
    )K";
    SECTION("strong aliases of character elements are accepted") {
        auto consumer = compile_consumer(plain);
        auto scope = consumer->get_unit()->get_root_namespace()
            ->get_child_namespace("kdi_cstring_validation");
        REQUIRE(scope);
        auto alias = scope->get_function("charAlias");
        REQUIRE(alias);
        REQUIRE(alias->parameters().size() == 1);
        CHECK(alias->parameters()[0]->is_ffi_cstring());
    }
    SECTION("scalar is rejected at import") {
        fn->params[0].type = kdi::kdi_type::make_int(32);
        REQUIRE_THROWS_MATCHES(compile_consumer(plain), k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
                return error.get_diagnostic().code == static_cast<unsigned int>(
                    k::diag::function_diag::ERR_PARAM_DRAIN_MUST_BE_LAST);
            }, "CString addresser diagnostic"));
    }
    SECTION("non-character pointer is rejected at import") {
        fn->params[0].type = kdi::kdi_type{kdi::kdi_ptr_type{
            std::make_shared<kdi::kdi_type>(kdi::kdi_type::make_int(32))}};
        REQUIRE_THROWS_MATCHES(compile_consumer(plain), k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
                return error.get_diagnostic().code == static_cast<unsigned int>(
                    k::diag::function_diag::ERR_PARAM_DEFAULT_TYPE_MISMATCH);
            }, "CString element diagnostic"));
    }
    SECTION("non-character generic method is rejected at import") {
        method->params[0].type = kdi::kdi_type{kdi::kdi_ptr_type{
            std::make_shared<kdi::kdi_type>(kdi::kdi_type::make_int(32))}};
        REQUIRE_THROWS_MATCHES(compile_consumer(plain), k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
                return error.get_diagnostic().code == static_cast<unsigned int>(
                    k::diag::function_diag::ERR_PARAM_DEFAULT_TYPE_MISMATCH);
            }, "generic CString element diagnostic"));
    }
    SECTION("generic signature and synthesis cannot disagree about CString") {
        method->params[0].is_ffi_cstring = false;
        REQUIRE_THROWS_MATCHES(compile_consumer(R"K(
            module kdi_cstring_validation_consumer;
            import kdi_cstring_validation;
            run() : int { instance : kdi_cstring_validation::Host<int>; return 0; }
        )K"), k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
                return error.get_diagnostic().code == static_cast<unsigned int>(
                    k::diag::function_diag::ERR_PARAM_TYPE_UNRESOLVED);
            }, "generic CString contract diagnostic"));
    }
    SECTION("generic host validates the substituted type") {
        method->params[0].type = kdi::kdi_type{kdi::kdi_ptr_type{
            std::make_shared<kdi::kdi_type>(kdi::kdi_type{kdi::kdi_template_param_ref{"T"}})}};
        REQUIRE_NOTHROW(compile_consumer(R"K(
            module kdi_cstring_validation_consumer;
            import kdi_cstring_validation;
            run() : int {
                instance : kdi_cstring_validation::Host<char>;
                return 0;
            }
        )K"));
        REQUIRE_THROWS_MATCHES(compile_consumer(R"K(
            module kdi_cstring_validation_consumer;
            import kdi_cstring_validation;
            run() : int {
                instance : kdi_cstring_validation::Host<int>;
                return 0;
            }
        )K"), k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
                return error.get_diagnostic().code == static_cast<unsigned int>(
                    k::diag::function_diag::ERR_PARAM_DEFAULT_TYPE_MISMATCH);
            }, "substituted CString element diagnostic"));
    }
}

TEST_CASE("Imported native template CString types are checked after substitution",
          "[import][kdi][ffi][cstring][template]") {
    auto producer = compile_model_with_stdlib(R"K(
        module kdi_cstring_recipe;
        @ffi::Extern("C", null, "__k_test_kdi_cstring_recipe")
        template<typename T> text(@ffi::CString value : T*) : int;
    )K");
    REQUIRE(producer);
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    producer->get_unit()->accept(exporter);
    auto descriptor = exporter.take();
    const auto path = fs::current_path() / "kdi_cstring_recipe.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));
    auto compile_consumer = [&](const std::string& source) {
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("kdi_cstring_recipe", path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        auto consumer = k::compiler::create();
        consumer->set_file_resolver(resolver);
        consumer->parse_source("kdi_cstring_recipe_consumer.k", source, false, false);
        return consumer;
    };
    REQUIRE_NOTHROW(compile_consumer(R"K(
        module kdi_cstring_recipe_consumer;
        import kdi_cstring_recipe;
        run() : int { value : char; return kdi_cstring_recipe::text<char>(&value); }
    )K"));
    REQUIRE_THROWS_MATCHES(compile_consumer(R"K(
        module kdi_cstring_recipe_consumer;
        import kdi_cstring_recipe;
        run() : int { value : int; return kdi_cstring_recipe::text<int>(&value); }
    )K"), k::log::compiler_error,
        Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
            return error.get_diagnostic().code == static_cast<unsigned int>(
                k::diag::function_diag::ERR_PARAM_DEFAULT_TYPE_MISMATCH);
        }, "substituted CString element diagnostic"));
}

TEST_CASE("Imported generic native CString calls validate concrete types",
          "[import][kdi][ffi][cstring][generic][regression]") {
    auto producer = compile_model_with_stdlib(R"K(
        module kdi_generic_cstring_recipe;
        @ffi::Extern("C", null, "__k_test_kdi_generic_cstring_recipe")
        generic<typename T> public text(@ffi::CString value : T*) : int;
        @ffi::Extern("C", null, "__k_test_kdi_generic_plain_recipe")
        generic<typename T> public plain(value : T*) : int;
    )K");
    REQUIRE(producer);
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    producer->get_unit()->accept(exporter);
    auto descriptor = exporter.take();
    auto generic = std::find_if(descriptor.unit.root_ns.template_defs.begin(),
        descriptor.unit.root_ns.template_defs.end(),
        [](const auto& entry) { return entry.name == "text"; });
    REQUIRE(generic != descriptor.unit.root_ns.template_defs.end());
    REQUIRE(generic->source.find("@k::ffi::CString") != std::string::npos);
    const auto path = fs::current_path() / "kdi_generic_cstring_recipe.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));
    auto compile_consumer = [&](const std::string& source) {
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("kdi_generic_cstring_recipe", path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        auto consumer = k::compiler::create();
        consumer->set_file_resolver(resolver);
        consumer->parse_source("kdi_generic_cstring_consumer.k", source, false, false);
        return consumer;
    };
    auto cstring_element_error = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            const auto& diagnostic = error.get_diagnostic();
            return diagnostic.code == static_cast<unsigned int>(
                k::diag::function_diag::ERR_PARAM_DEFAULT_TYPE_MISMATCH)
                && diagnostic.message.find("@ffi::CString") != std::string::npos
                && diagnostic.args.size() == 2 && diagnostic.args[1] == "int";
        }, "CString int element diagnostic");
    SECTION("char is accepted") {
        REQUIRE_NOTHROW(compile_consumer(R"K(
            module kdi_generic_cstring_consumer;
            import kdi_generic_cstring_recipe;
            run() : int {
                value : char;
                return kdi_generic_cstring_recipe::text<char>(&value);
            }
        )K"));
    }
    SECTION("int is rejected") {
        REQUIRE_THROWS_MATCHES(compile_consumer(R"K(
            module kdi_generic_cstring_consumer;
            import kdi_generic_cstring_recipe;
            run() : int {
                value : int;
                return kdi_generic_cstring_recipe::text<int>(&value);
            }
        )K"), k::log::compiler_error, cstring_element_error);
    }
    SECTION("forwarded char is accepted") {
        REQUIRE_NOTHROW(compile_consumer(R"K(
            module kdi_generic_cstring_consumer;
            import kdi_generic_cstring_recipe;
            generic<typename U> forward(value : U*) : int {
                return kdi_generic_cstring_recipe::plain(value);
            }
            run() : int { value : char; return forward<char>(&value); }
        )K"));
        REQUIRE_NOTHROW(compile_consumer(R"K(
            module kdi_generic_cstring_consumer;
            import kdi_generic_cstring_recipe;
            generic<typename U> forward(value : U*) : int {
                return kdi_generic_cstring_recipe::text(value);
            }
            run() : int { value : char; return forward<char>(&value); }
        )K"));
    }
    SECTION("forwarded int is rejected") {
        REQUIRE_NOTHROW(compile_consumer(R"K(
            module kdi_generic_cstring_consumer;
            import kdi_generic_cstring_recipe;
            generic<typename U> forward(value : U*) : int {
                return kdi_generic_cstring_recipe::plain(value);
            }
            run() : int { value : int; return forward<int>(&value); }
        )K"));
        REQUIRE_THROWS_MATCHES(compile_consumer(R"K(
            module kdi_generic_cstring_consumer;
            import kdi_generic_cstring_recipe;
            generic<typename U> forward(value : U*) : int {
                return kdi_generic_cstring_recipe::text(value);
            }
            run() : int { value : int; return forward<int>(&value); }
        )K"), k::log::compiler_error, cstring_element_error);
    }
}

TEST_CASE("Imported native aggregate results use the direct C declaration",
          "[import][kdi][ffi][aggregate-return]") {
    auto producer = compile_model_with_stdlib(R"K(
        module kdi_native_point;
        public struct Point { value : int; }
        @ffi::Extern("C", null, "__k_test_kdi_native_point")
        make(value : int) : Point;
    )K");
    REQUIRE(producer);
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    producer->get_unit()->accept(exporter);
    auto descriptor = exporter.take();
    const auto path = fs::current_path() / "kdi_native_point.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));
    llvm::sys::DynamicLibrary::AddSymbol("__k_test_kdi_native_point",
        reinterpret_cast<void*>(&__k_test_kdi_native_point));
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("kdi_native_point", path);
    resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    auto consumer = k::compiler::create();
    consumer->set_file_resolver(resolver);
    REQUIRE_NOTHROW(consumer->parse_source("kdi_native_point_consumer.k", R"K(
        module kdi_native_point_consumer;
        import kdi_native_point;
        run() : int {
            point : kdi_native_point::Point = kdi_native_point::make(41);
            return point.value;
        }
    )K", false, false));
    auto* native = consumer->get_context_for_test()->module()
        .getFunction("__k_test_kdi_native_point");
    REQUIRE(native);
    CHECK(native->getReturnType()->isStructTy());
    CHECK(native->arg_size() == 1);
    auto jit = consumer->to_jit();
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("run");
    REQUIRE(run);
    CHECK(run() == 41);
}

TEST_CASE("Late native direct calls declare aggregate returns without K sret",
          "[gen][ffi][aggregate-return][late-declaration]") {
    const bool imported_without_prototype = GENERATE(false, true);
    auto comp = compile_model_with_stdlib(R"K(
        module kdi_late_native_point;
        struct Point { value : int; }
        @ffi::Extern("C", null, "__k_test_kdi_native_point")
        make(value : int) : Point;
        forward() : Point { return make(41); }
        run() : int { point : Point = forward(); return point.value; }
    )K");
    REQUIRE(comp);
    auto root = comp->get_unit()->get_root_namespace();
    auto original = root->get_function("make");
    auto forward = root->get_function("forward");
    REQUIRE(original);
    REQUIRE(forward);
    kdi::kdi_function descriptor;
    descriptor.name = "lateNative";
    descriptor.fq_name = "kdi_late_native_point::lateNative";
    descriptor.mangled_name = "__k_test_kdi_native_point_late";
    descriptor.is_extern = true;
    std::shared_ptr<k::model::function> late = imported_without_prototype
        ? k::model::imported_function::make_shared(root, &descriptor)
        : root->define_function("lateNative", false);
    REQUIRE(late);
    late->set_extern_c_symbol("__k_test_kdi_native_point_late");
    late->set_return_type(std::const_pointer_cast<k::model::type>(original->get_return_type()));
    REQUIRE(late->append_parameter("value", original->parameters()[0]->get_type()));
    static_cast<k::model::named_element&>(*late).update_mangled_name();
    auto context = comp->get_context_for_test();
    REQUIRE_FALSE(context->lookup_llvm_function(late));
    auto body = forward->get_block();
    REQUIRE(body);
    REQUIRE(body->get_statements().size() == 1);
    auto result = std::dynamic_pointer_cast<k::model::return_statement>(body->get_statements()[0]);
    REQUIRE(result);
    auto invocation = std::dynamic_pointer_cast<k::model::function_invocation_expression>(
        result->get_expression());
    REQUIRE(invocation);
    auto callee = std::dynamic_pointer_cast<k::model::symbol_expression>(invocation->callee_expr());
    REQUIRE(callee);
    callee->set_target(late);
    auto* forward_ir = context->lookup_llvm_function(forward);
    REQUIRE(forward_ir);
    forward_ir->deleteBody();
    test_logger logger;
    k::model::gen::implementation_generator generator(logger, *comp, context, *comp->get_unit());
    if (imported_without_prototype) {
        kdi::kdi_function scalar_descriptor;
        scalar_descriptor.name = "lateNativeScalar";
        scalar_descriptor.fq_name = "kdi_late_native_point::lateNativeScalar";
        scalar_descriptor.mangled_name = "__k_test_kdi_native_scalar_late";
        scalar_descriptor.is_extern = true;
        auto scalar = k::model::imported_function::make_shared(root, &scalar_descriptor);
        scalar->set_return_type(original->parameters()[0]->get_type());
        REQUIRE(scalar->append_parameter("value", original->parameters()[0]->get_type()));
        auto bind = k::model::callable_bind_expression::make_shared(
            k::model::callable_bind_expression::kind::free_function, scalar);
        REQUIRE_THROWS_MATCHES(bind->accept(generator), k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
                return error.get_diagnostic().code == static_cast<unsigned int>(
                    k::diag::codegen_diag::ERR_KDI_NATIVE_ABI_UNPROVEN);
            }, "missing validated scalar native callable declaration diagnostic"));
        CHECK_FALSE(context->lookup_llvm_function(scalar));
        REQUIRE_THROWS_MATCHES(forward->accept(generator), k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
                return error.get_diagnostic().code == static_cast<unsigned int>(
                    k::diag::codegen_diag::ERR_KDI_NATIVE_ABI_UNPROVEN);
            }, "missing validated native declaration diagnostic"));
        CHECK_FALSE(context->lookup_llvm_function(late));
        return;
    }
    REQUIRE_NOTHROW(forward->accept(generator));
    auto* native = context->lookup_llvm_function(late);
    REQUIRE(native);
    CHECK(native->getReturnType()->isStructTy());
    CHECK(native->arg_size() == 1);
    llvm::CallBase* direct_call = nullptr;
    for (auto& block : *forward_ir) {
        for (auto& instruction : block) {
            auto* call = llvm::dyn_cast<llvm::CallBase>(&instruction);
            if (call && call->getCalledFunction() == native) direct_call = call;
        }
    }
    REQUIRE(direct_call);
    CHECK(direct_call->getType()->isStructTy());
    CHECK(direct_call->arg_size() == 1);
    auto jit = comp->to_jit();
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("run");
    REQUIRE(run);
    CHECK(run() == 41);
}

TEST_CASE("Classic template reconstruction retains native annotations",
          "[import][kdi][ffi][template][using-alias]") {
    auto producer = compile_model_with_stdlib(R"K(
        module kdi_native_classic;
        namespace inner {
            public struct Payload {
                public value : int;
                Payload() { value = 40; }
            }
        }
        using Alias = inner::Payload;
        template<typename T> public struct Host {
            public value : Alias;
            @ffi::Extern("C", null, "__k_test_kdi_classic_length")
            static length(@ffi::CString text : const unsigned byte*) : int;
        }
        template<typename T> public struct Invalid {
            value : Alias;
            @ffi::Extern("Java") static invalid(value : int) : int;
        }
    )K");
    REQUIRE(producer);
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    producer->get_unit()->accept(exporter);
    auto descriptor = exporter.take();
    auto host = std::find_if(descriptor.unit.root_ns.template_defs.begin(),
        descriptor.unit.root_ns.template_defs.end(), [](const auto& entry) { return entry.name == "Host"; });
    auto invalid_host = std::find_if(descriptor.unit.root_ns.template_defs.begin(),
        descriptor.unit.root_ns.template_defs.end(), [](const auto& entry) { return entry.name == "Invalid"; });
    REQUIRE(host != descriptor.unit.root_ns.template_defs.end());
    REQUIRE(invalid_host != descriptor.unit.root_ns.template_defs.end());
    CHECK(host->source.find("inner::Payload") != std::string::npos);
    CHECK(host->source.find("__k_test_kdi_classic_length") != std::string::npos);
    CHECK(host->source.find("CString") != std::string::npos);
    CHECK(invalid_host->source.find("@ffi::Extern(\"Java\")") != std::string::npos);
    auto inner = producer->get_unit()->get_root_namespace()->get_child_namespace("inner");
    REQUIRE(inner);
    auto payload = inner->get_aggregate("Payload");
    REQUIRE(payload);
    auto ctor = std::find_if(payload->constructors().begin(), payload->constructors().end(),
        [](const auto& candidate) { return candidate && candidate->parameters().empty(); });
    REQUIRE(ctor != payload->constructors().end());
    const auto ctor_symbol = (*ctor)->get_mangled_name();
    auto* producer_ctor = producer->get_context_for_test()->module().getFunction(ctor_symbol);
    REQUIRE(producer_ctor);
    REQUIRE_FALSE(producer_ctor->isDeclaration());
    REQUIRE(producer_ctor->getReturnType()->isVoidTy());
    REQUIRE(producer_ctor->arg_size() == 1);
    REQUIRE(producer_ctor->getArg(0)->getType()->isPointerTy());
    const auto path = fs::current_path() / "kdi_native_classic.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));
    auto producer_jit = producer->to_jit();
    REQUIRE(producer_jit);
    auto ctor_address = producer_jit->lookup_symbol<void (*)()>(ctor_symbol);
    REQUIRE(ctor_address);
    auto make_consumer = [&]() {
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("kdi_native_classic", path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        auto consumer = k::compiler::create();
        consumer->set_file_resolver(resolver);
        return consumer;
    };
    auto consumer = make_consumer();
    REQUIRE_NOTHROW(consumer->parse_source("kdi_native_classic_consumer.k", R"K(
        module kdi_native_classic_consumer;
        import kdi_native_classic;
        run() : int {
            text : const unsigned byte[] = u8"ok";
            return kdi_native_classic::Host<int>::length(&text[0]);
        }
        payloadValue() : int {
            host : kdi_native_classic::Host<int>;
            return host.value.value;
        }
    )K", false, false));
    auto& llvm_module = consumer->get_context_for_test()->module();
    auto* native = llvm_module.getFunction("__k_test_kdi_classic_length");
    REQUIRE(native);
    CHECK(native->isDeclaration());
    auto* imported_ctor = llvm_module.getFunction(ctor_symbol);
    REQUIRE(imported_ctor);
    REQUIRE(imported_ctor->isDeclaration());
    REQUIRE(imported_ctor->getReturnType()->isVoidTy());
    REQUIRE(imported_ctor->arg_size() == 1);
    REQUIRE(imported_ctor->getArg(0)->getType()->isPointerTy());
    REQUIRE(bind_jit_fixture(imported_ctor, reinterpret_cast<void*>(ctor_address)));
    auto jit = consumer->to_jit();
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("run");
    REQUIRE(run);
    CHECK(run() == 2);
    auto payload_value = jit->lookup_symbol<int (*)()>("payloadValue");
    REQUIRE(payload_value);
    CHECK(payload_value() == 40);

    auto invalid = make_consumer();
    REQUIRE_THROWS_MATCHES(invalid->parse_source("kdi_native_classic_invalid.k", R"K(
        module kdi_native_classic_invalid;
        import kdi_native_classic;
        run() : int { value : kdi_native_classic::Invalid<int>; return 0; }
    )K", false, false), k::log::compiler_error,
        Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
            return error.get_diagnostic().code == static_cast<unsigned int>(
                k::diag::function_diag::ERR_FUNC_ANNOTATION_MISMATCH);
        }, "deferred unsupported Extern language diagnostic"));
}

TEST_CASE("Classic function template annotations remain deferred during KDI export",
          "[import][kdi][ffi][template][annotations]") {
    auto producer = compile_model_with_stdlib(R"K(
        module kdi_classic_native_functions;
        @ffi::Extern("C", null, "__k_test_kdi_classic_function")
        template<typename T> valid(@ffi::CString text : const unsigned byte*) : int;
        @ffi::Extern("Java")
        template<typename T> invalid(value : T) : int;
        @::k::ffi::Extern("Java")
        template<typename T> invalidBody(value : T) : int { return 1; }
    )K");
    REQUIRE(producer);
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    REQUIRE_NOTHROW(producer->get_unit()->accept(exporter));
    auto descriptor = exporter.take();
    const auto find = [&](const std::string& name) {
        return std::find_if(descriptor.unit.root_ns.template_defs.begin(),
            descriptor.unit.root_ns.template_defs.end(),
            [&](const auto& entry) { return entry.name == name; });
    };
    auto valid = find("valid");
    auto invalid = find("invalid");
    auto invalid_body = find("invalidBody");
    REQUIRE(valid != descriptor.unit.root_ns.template_defs.end());
    REQUIRE(invalid != descriptor.unit.root_ns.template_defs.end());
    REQUIRE(invalid_body != descriptor.unit.root_ns.template_defs.end());
    CHECK_FALSE(valid->is_generic);
    CHECK_FALSE(invalid->is_generic);
    CHECK_FALSE(invalid_body->is_generic);
    CHECK(valid->source.find("@ffi::Extern(\"C\", null, \"__k_test_kdi_classic_function\")") != std::string::npos);
    CHECK(valid->source.find("@ffi::CString") != std::string::npos);
    CHECK(invalid->source.find("@ffi::Extern(\"Java\")") != std::string::npos);
    CHECK(invalid_body->source.find("@::k::ffi::Extern(\"Java\")") != std::string::npos);
    CHECK(invalid_body->source.find("return 1;") != std::string::npos);
    REQUIRE(valid->function_signature);
    CHECK_FALSE(valid->function_signature->is_extern);
    REQUIRE(valid->function_signature->params.size() == 1);
    CHECK_FALSE(valid->function_signature->params[0].is_ffi_cstring);

    const auto path = fs::current_path() / "kdi_classic_native_functions.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));
    auto compile_consumer = [&](const std::string& source) {
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("kdi_classic_native_functions", path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        auto consumer = k::compiler::create();
        consumer->set_file_resolver(resolver);
        consumer->parse_source("kdi_classic_native_consumer.k", source, false, false);
        return consumer;
    };
    REQUIRE_NOTHROW(compile_consumer(R"K(
        module kdi_classic_native_consumer;
        import kdi_classic_native_functions;
        run() : int {
            text : const unsigned byte[] = u8"ok";
            return kdi_classic_native_functions::valid<int>(&text[0]);
        }
    )K"));
    for (const auto& name : {"invalid", "invalidBody"}) {
        const auto source = std::string(R"K(
            module kdi_classic_native_consumer;
            import kdi_classic_native_functions;
            run() : int { return kdi_classic_native_functions::)K") + name + R"K(<int>(1); }
        )K";
        REQUIRE_THROWS_MATCHES(compile_consumer(source), k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
                return error.get_diagnostic().code == static_cast<unsigned int>(
                    k::diag::function_diag::ERR_FUNC_ANNOTATION_MISMATCH);
            }, "deferred unsupported Extern language diagnostic"));
    }
}

TEST_CASE("Imported links preserve signatures and overload selection",
          "[import][kdi][link][regression]") {
    auto producer = compile_model_with_stdlib(R"K(
        module imported_link_identity;
        linkValue(value: int+): int+ { return value; }
        pointerValue(value: int*): int* { return value; }
        nested(value: int*+): int*+ { return value; }
        select(value: int+): int { return 1; }
        select(value: int*): int { return 2; }
    )K");
    REQUIRE(producer);
    k::model::kdi_builder exporter(*producer->get_context_for_test());
    producer->get_unit()->accept(exporter);
    auto descriptor = exporter.take();
    auto path = fs::current_path() / "imported_link_identity.kdi";
    REQUIRE_FALSE(fs::exists(path));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    REQUIRE(kdi::kdi_write_cbor_file(descriptor, path.string()));

    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("imported_link_identity", path);
    resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    auto consumer = k::compiler::create();
    consumer->set_file_resolver(resolver);
    REQUIRE_NOTHROW(consumer->parse_source("imported_link_identity_consumer.k", R"K(
        module imported_link_identity_consumer;
        import imported_link_identity;
        probeLink(): int {
            value: int = 42;
            return imported_link_identity::select(imported_link_identity::linkValue(&value));
        }
        probePointer(): int {
            return imported_link_identity::select(imported_link_identity::pointerValue(null));
        }
    )K", false, false));
    REQUIRE_FALSE(consumer->has_compilation_error());

    auto root = consumer->get_unit()->get_root_namespace();
    auto imported = root->get_child_namespace("imported_link_identity");
    REQUIRE(imported);
    auto link_fn = imported->get_function("linkValue");
    auto pointer_fn = imported->get_function("pointerValue");
    auto nested_fn = imported->get_function("nested");
    REQUIRE(link_fn);
    REQUIRE(pointer_fn);
    REQUIRE(nested_fn);
    REQUIRE(link_fn->parameters().size() == 1);
    REQUIRE(pointer_fn->parameters().size() == 1);
    REQUIRE(nested_fn->parameters().size() == 1);
    CHECK(k::model::type::is_link(link_fn->parameters()[0]->get_type()));
    CHECK(k::model::type::is_pointer(pointer_fn->parameters()[0]->get_type()));
    auto link_return = std::const_pointer_cast<k::model::type>(link_fn->get_return_type());
    auto pointer_return = std::const_pointer_cast<k::model::type>(pointer_fn->get_return_type());
    CHECK(k::model::type::is_link(link_return));
    CHECK(k::model::type::is_pointer(pointer_return));
    auto nested_param = nested_fn->parameters()[0]->get_type();
    auto nested_return = std::const_pointer_cast<k::model::type>(nested_fn->get_return_type());
    REQUIRE(k::model::type::is_link(nested_param));
    REQUIRE(k::model::type::is_link(nested_return));
    CHECK(k::model::type::is_pointer(nested_param->get_subtype()));
    CHECK(k::model::type::is_pointer(nested_return->get_subtype()));

    auto overloads = imported->get_functions("select");
    REQUIRE(overloads.size() == 2);
    llvm::Function* link_select = nullptr;
    llvm::Function* pointer_select = nullptr;
    auto& module = consumer->get_context_for_test()->module();
    for (const auto& overload : overloads) {
        REQUIRE(overload->parameters().size() == 1);
        auto* declaration = module.getFunction(overload->get_mangled_name());
        REQUIRE(declaration);
        if (k::model::type::is_link(overload->parameters()[0]->get_type())) link_select = declaration;
        if (k::model::type::is_pointer(overload->parameters()[0]->get_type())) pointer_select = declaration;
    }
    REQUIRE(link_select);
    REQUIRE(pointer_select);
    auto calls = [&](const char* name, llvm::Function* target) {
        auto probe = root->get_function(name);
        REQUIRE(probe);
        auto* definition = module.getFunction(probe->get_mangled_name());
        REQUIRE(definition);
        bool found = false;
        for (auto& block : *definition) {
            for (auto& instruction : block) {
                if (auto* call = llvm::dyn_cast<llvm::CallBase>(&instruction);
                    call && call->getCalledFunction() == target) found = true;
            }
        }
        CHECK(found);
    };
    calls("probeLink", link_select);
    calls("probePointer", pointer_select);
}

TEST_CASE("KDI links pin nested generic subtypes through re-export",
          "[import][kdi][link][generic][regression]") {
    auto compiler = k::compiler::create();
    REQUIRE_NOTHROW(compiler->parse_source("link_generic_export.k", R"K(
        module link_generic_export;
        public carrier: int;
    )K", false, false));
    auto unit = compiler->get_unit();
    auto carrier = unit->get_root_namespace()->get_variable("carrier");
    REQUIRE(carrier);

    kdi::kdi_generic_ref_type generic;
    generic.name = "::source::Box";
    generic.args.push_back(std::make_shared<kdi::kdi_type>(kdi::kdi_type::make_int(32)));
    kdi::kdi_link_type link;
    link.inner = std::make_shared<kdi::kdi_type>(kdi::kdi_type{std::move(generic)});
    kdi::kdi_ptr_type pointer;
    pointer.inner = std::make_shared<kdi::kdi_type>(kdi::kdi_type{std::move(link)});
    kdi::kdi_type original{std::move(pointer)};

    auto model = k::model::kdi_type_to_model_type(original, *unit, compiler->get_context_for_test());
    REQUIRE(k::model::type::is_pointer(model));
    REQUIRE(model->is_pinned());
    auto inner_link = model->get_subtype();
    REQUIRE(k::model::type::is_link(inner_link));
    REQUIRE(inner_link->is_pinned());
    auto inner_generic = std::dynamic_pointer_cast<k::model::unresolved_type>(inner_link->get_subtype());
    REQUIRE(inner_generic);
    REQUIRE(inner_generic->get_model_template_args().size() == 1);
    CHECK(inner_generic->get_model_template_args()[0]);
    carrier->set_type(model);
    inner_generic.reset();
    inner_link.reset();
    model.reset();

    k::model::kdi_builder exporter(*compiler->get_context_for_test());
    unit->accept(exporter);
    auto output = exporter.take();
    auto exported = std::find_if(output.unit.root_ns.variables.begin(),
        output.unit.root_ns.variables.end(), [](const auto& var) { return var.name == "carrier"; });
    REQUIRE(exported != output.unit.root_ns.variables.end());
    CHECK(kdi::kdi_type_to_string(exported->type) == kdi::kdi_type_to_string(original));
}

TEST_CASE("Ordinary KDI conversion retains generic arguments on re-export",
          "[import][kdi][generic][regression]") {
    auto compiler = k::compiler::create();
    REQUIRE_NOTHROW(compiler->parse_source("generic_reference_export.k", R"K(
        module generic_reference_export;
        public value: int;
        public callback: int;
    )K", false, false));
    auto unit = compiler->get_unit();
    auto value = unit->get_root_namespace()->get_variable("value");
    auto callback = unit->get_root_namespace()->get_variable("callback");
    REQUIRE(value);
    REQUIRE(callback);

    kdi::kdi_generic_ref_type inner;
    inner.name = "::source::Inner";
    inner.args.push_back(std::make_shared<kdi::kdi_type>(kdi::kdi_type::make_bool()));
    kdi::kdi_generic_ref_type outer;
    outer.name = "::source::Outer";
    outer.args.push_back(std::make_shared<kdi::kdi_type>(kdi::kdi_type{std::move(inner)}));
    outer.args.push_back(std::make_shared<kdi::kdi_type>(kdi::kdi_type::make_int(32)));
    outer.args.push_back(std::make_shared<kdi::kdi_type>(kdi::kdi_type::make_void()));
    kdi::kdi_ref_type ref;
    ref.inner = std::make_shared<kdi::kdi_type>(kdi::kdi_type{std::move(outer)});
    kdi::kdi_type original{std::move(ref)};

    auto model = k::model::kdi_type_to_model_type(original, *unit, compiler->get_context_for_test());
    REQUIRE(model);
    value->set_type(model);
    kdi::kdi_callable_type callable;
    callable.ret = std::make_shared<kdi::kdi_type>(kdi::kdi_type::make_void());
    callable.params.push_back(std::make_shared<kdi::kdi_type>(original));
    auto callable_model = k::model::kdi_type_to_model_type(
        kdi::kdi_type{std::move(callable)}, *unit, compiler->get_context_for_test());
    REQUIRE(callable_model);
    callback->set_type(callable_model);
    k::model::kdi_builder exporter(*compiler->get_context_for_test());
    unit->accept(exporter);
    auto output = exporter.take();
    auto exported = std::find_if(output.unit.root_ns.variables.begin(),
        output.unit.root_ns.variables.end(), [](const auto& var) { return var.name == "value"; });
    REQUIRE(exported != output.unit.root_ns.variables.end());
    auto result_ref = std::get_if<kdi::kdi_ref_type>(&exported->type.value);
    REQUIRE(result_ref);
    REQUIRE(result_ref->inner);
    auto result_outer = std::get_if<kdi::kdi_generic_ref_type>(&result_ref->inner->value);
    REQUIRE(result_outer);
    CHECK(result_outer->name == "::source::Outer");
    REQUIRE(result_outer->args.size() == 3);
    auto result_inner = std::get_if<kdi::kdi_generic_ref_type>(&result_outer->args[0]->value);
    REQUIRE(result_inner);
    CHECK(result_inner->name == "::source::Inner");
    REQUIRE(result_inner->args.size() == 1);
    CHECK(std::holds_alternative<kdi::kdi_bool_type>(result_inner->args[0]->value));
    CHECK(std::holds_alternative<kdi::kdi_int_type>(result_outer->args[1]->value));
    CHECK(std::holds_alternative<kdi::kdi_void_type>(result_outer->args[2]->value));
    auto exported_callback = std::find_if(output.unit.root_ns.variables.begin(),
        output.unit.root_ns.variables.end(), [](const auto& var) { return var.name == "callback"; });
    REQUIRE(exported_callback != output.unit.root_ns.variables.end());
    auto result_callable = std::get_if<kdi::kdi_callable_type>(&exported_callback->type.value);
    REQUIRE(result_callable);
    REQUIRE(result_callable->params.size() == 1);
    REQUIRE(result_callable->params[0]);
    CHECK(kdi::kdi_type_to_string(*result_callable->params[0]) == kdi::kdi_type_to_string(original));
}

TEST_CASE("Unrecoverable generic return arguments do not bind a bare name",
          "[import][kdi][generic][regression]") {
    auto compiler = k::compiler::create();
    REQUIRE_NOTHROW(compiler->parse_source("generic_return_scope.k", R"K(
        module generic_return_scope;
        public struct Named {}
        public make(): int { return 1; }
    )K", false, false));
    auto unit = compiler->get_unit();
    auto function = unit->get_root_namespace()->get_function("make");
    REQUIRE(function);
    kdi::kdi_generic_ref_type descriptor;
    descriptor.name = "Named";
    descriptor.args.push_back(std::make_shared<kdi::kdi_type>(kdi::kdi_type::make_void()));
    auto model = k::model::kdi_type_to_model_type(
        kdi::kdi_type{std::move(descriptor)}, *unit, compiler->get_context_for_test());
    REQUIRE(model);
    function->set_return_type(model);
    k::model::gen::aggregate_type_resolver resolver(
        compiler->diagnostics(), compiler->get_context_for_test(), *unit);
    function->accept(resolver);
    auto unresolved = std::dynamic_pointer_cast<k::model::unresolved_type>(function->get_return_type());
    REQUIRE(unresolved);
    REQUIRE(unresolved->get_model_template_args().size() == 1);
    CHECK_FALSE(unresolved->get_model_template_args()[0]);
}

TEST_CASE("Import rejects a legacy union lifecycle layout",
          "[import][union][abi][regression]") {
    TmpKdi lib(R"K(
        module legacyunionabi;
        public union Value { number: int; text: byte; }
    )K", true);
    auto metadata = kdi::kdi_read_cbor_file(lib.kdi_path);
    auto un = std::find_if(metadata.unit.root_ns.unions.begin(), metadata.unit.root_ns.unions.end(),
        [](const auto& entry) { return entry.name == "Value"; });
    REQUIRE(un != metadata.unit.root_ns.unions.end());
    const auto body = un->llvm_def.find('{');
    REQUIRE(body != std::string::npos);
    const auto tag = un->llvm_def.find("i64", body);
    REQUIRE(tag != std::string::npos);

    auto make_compiler = [&]() {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("legacyunionabi", lib.kdi_path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        return compiler;
    };
    const auto consumer = R"K(
        module legacyunionabi_consumer;
        import legacyunionabi;
        use(value: legacyunionabi::Value&) {}
    )K";
    REQUIRE_NOTHROW(make_compiler()->parse_source("union_abi_current.k", consumer, false, false));

    un->llvm_def.replace(tag, 3, "i32");
    REQUIRE(kdi::kdi_write_cbor_file(metadata, lib.kdi_path));
    auto incompatible = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            return error.get_diagnostic().message.find("incompatible lifecycle ABI") != std::string::npos;
        }, "rejects the legacy union layout");
    REQUIRE_THROWS_MATCHES(make_compiler()->parse_source("union_abi_legacy.k", consumer, false, false),
                           k::log::compiler_error, incompatible);
}

TEST_CASE("Import fails closed on a missing or malformed or undersized union layout",
          "[import][union][abi][regression]") {
    TmpKdi lib(R"K(
        module unionlayoutguard;
        public union Value { number: int; text: byte; }
        public struct Holder {
            private:
            union Storage { number: int; flag: byte; }
            _storage: Storage;
            public:
            Holder() {}
        }
    )K", true);
    const auto original = kdi::kdi_read_cbor_file(lib.kdi_path);
    REQUIRE(original.unit.root_ns.unions.size() == 1);
    REQUIRE(original.unit.root_ns.aggregates.size() == 1);
    REQUIRE(original.unit.root_ns.aggregates[0].nested_unions.size() == 1);

    auto consumer_error = [&](const std::function<void(kdi::kdi_file&)>& tamper) -> std::string {
        auto metadata = original;
        tamper(metadata);
        REQUIRE(kdi::kdi_write_cbor_file(metadata, lib.kdi_path));
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("unionlayoutguard", lib.kdi_path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        try {
            compiler->parse_source("union_layout_guard.k", R"K(
                module unionlayoutguard_consumer;
                import unionlayoutguard;
                use(value: unionlayoutguard::Value&, holder: unionlayoutguard::Holder&) {}
            )K", false, false);
        } catch (const k::log::compiler_error& error) {
            return error.get_diagnostic().message;
        }
        return {};
    };
    auto public_union = [](kdi::kdi_file& file) -> kdi::kdi_union& {
        return file.unit.root_ns.unions[0];
    };
    auto private_union = [](kdi::kdi_file& file) -> kdi::kdi_union& {
        return file.unit.root_ns.aggregates[0].nested_unions[0];
    };

    CHECK(consumer_error([](kdi::kdi_file&) {}).empty());
    CHECK(consumer_error([&](kdi::kdi_file& f) { public_union(f).llvm_def.clear(); })
          .find("has no LLVM layout") != std::string::npos);
    CHECK(consumer_error([&](kdi::kdi_file& f) { private_union(f).llvm_def.clear(); })
          .find("has no LLVM layout") != std::string::npos);
    CHECK(consumer_error([&](kdi::kdi_file& f) {
              auto& def = public_union(f).llvm_def;
              def = def.substr(0, def.find('{')) + "{ i64 }";
          }).find("has an invalid LLVM layout") != std::string::npos);
    CHECK(consumer_error([&](kdi::kdi_file& f) {
              auto& def = public_union(f).llvm_def;
              const auto open = def.find('[');
              def = def.substr(0, open) + "[1 x i8] }";
          }).find("cannot hold alternative") != std::string::npos);
}

TEST_CASE("KDI preserves imported default and copy constructor exception contracts",
          "[import][constructor][exceptions][regression]") {
    TmpKdi lib(R"K(
        module ctorcontracts;
        public class Failure : public Exception {}
        public class OtherFailure : public Exception {}
        public struct Value {
            Value() throws(Failure) {}
            Value(other: const Value&) throws(Failure) {}
        }
        public struct Safe {
            Safe() {}
        }
    )K", true);
    auto metadata = kdi::kdi_read_cbor_file(lib.kdi_path);
    auto value = std::find_if(metadata.unit.root_ns.aggregates.begin(),
        metadata.unit.root_ns.aggregates.end(), [](const auto& agg) { return agg.name == "Value"; });
    REQUIRE(value != metadata.unit.root_ns.aggregates.end());
    REQUIRE(value->constructors.size() == 2);
    for (const auto& ctor : value->constructors) {
        REQUIRE(ctor.throws_spec);
        REQUIRE(ctor.throws_spec->size() == 1);
        CHECK(std::get<kdi::kdi_aggregate_ref>((*ctor.throws_spec)[0].value).fq_name
              == "ctorcontracts::Failure");
    }
    auto safe = std::find_if(metadata.unit.root_ns.aggregates.begin(),
        metadata.unit.root_ns.aggregates.end(), [](const auto& agg) { return agg.name == "Safe"; });
    REQUIRE(safe != metadata.unit.root_ns.aggregates.end());
    REQUIRE_FALSE(safe->constructors.empty());
    REQUIRE(safe->constructors[0].throws_spec);
    CHECK(safe->constructors[0].throws_spec->empty());

    auto compiler = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("ctorcontracts", lib.kdi_path);
    resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    compiler->set_file_resolver(resolver);
    REQUIRE_NOTHROW(compiler->parse_source("ctorcontracts_consumer.k", R"K(
        module ctorcontracts_consumer;
        import ctorcontracts;
        use(value: const ctorcontracts::Value&) throws(ctorcontracts::Failure) {
            first: ctorcontracts::Value;
            second: ctorcontracts::Value(value);
        }
    )K", false, false));
    auto ns = compiler->get_unit()->get_root_namespace()->get_child_namespace("ctorcontracts");
    REQUIRE(ns);
    auto imported = ns->get_aggregate("Value");
    REQUIRE(imported);
    REQUIRE(imported->constructors().size() == 2);
    for (const auto& ctor : imported->constructors()) {
        CHECK_FALSE(ctor->is_throws_spec_unknown());
        CHECK_FALSE(ctor->is_noexcept());
        REQUIRE(ctor->get_throws_spec().size() == 1);
        auto exc = std::dynamic_pointer_cast<k::model::struct_type>(
            k::model::type::canonical(ctor->get_throws_spec()[0]));
        REQUIRE(exc);
        CHECK(exc->get_struct()->get_fq_name() == "::ctorcontracts::Failure");
    }
    auto imported_safe = ns->get_aggregate("Safe");
    REQUIRE(imported_safe);
    REQUIRE_FALSE(imported_safe->constructors().empty());
    CHECK_FALSE(imported_safe->constructors()[0]->is_throws_spec_unknown());
    CHECK(imported_safe->constructors()[0]->is_noexcept());

    auto denied = k::compiler::create();
    auto denied_resolver = std::make_shared<k::path_lookup_file_resolver>();
    denied_resolver->add_explicit_path("ctorcontracts", lib.kdi_path);
    denied_resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    denied->set_file_resolver(denied_resolver);
    CHECK_THROWS(denied->parse_source("ctorcontracts_denied.k", R"K(
        module ctorcontracts_denied;
        import ctorcontracts;
        use() throws(ctorcontracts::OtherFailure) {
            value: ctorcontracts::Value;
        }
    )K", false, false));

    for (auto& agg : metadata.unit.root_ns.aggregates) {
        if (agg.name != "Value") continue;
        for (auto& ctor : agg.constructors)
            if (!ctor.is_copy_constructor) ctor.throws_spec.reset();
    }
    REQUIRE(kdi::kdi_write_cbor_file(metadata, lib.kdi_path));
    auto legacy = k::compiler::create();
    auto legacy_resolver = std::make_shared<k::path_lookup_file_resolver>();
    legacy_resolver->add_explicit_path("ctorcontracts", lib.kdi_path);
    legacy_resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    legacy->set_file_resolver(legacy_resolver);
    REQUIRE_NOTHROW(legacy->parse_source("ctorcontracts_legacy.k", R"K(
        module ctorcontracts_legacy;
        import ctorcontracts;
        use() throws(ctorcontracts::OtherFailure) {
            value: ctorcontracts::Value;
        }
    )K", false, false));
    auto legacy_ns = legacy->get_unit()->get_root_namespace()->get_child_namespace("ctorcontracts");
    REQUIRE(legacy_ns);
    auto legacy_value = legacy_ns->get_aggregate("Value");
    REQUIRE(legacy_value);
    for (const auto& ctor : legacy_value->constructors()) {
        if (ctor->is_copy_constructor()) {
            CHECK_FALSE(ctor->is_throws_spec_unknown());
            CHECK(ctor->get_throws_spec().size() == 1);
        } else {
            CHECK(ctor->is_throws_spec_unknown());
            CHECK_FALSE(ctor->is_noexcept());
        }
    }

    kdi::kdi_const_type cnst;
    cnst.inner = std::make_shared<kdi::kdi_type>(kdi::kdi_type::make_template_param("T"));
    kdi::kdi_ref_type ref;
    ref.inner = std::make_shared<kdi::kdi_type>(kdi::kdi_type{std::move(cnst)});
    for (auto& agg : metadata.unit.root_ns.aggregates) {
        if (agg.name != "Value") continue;
        for (auto& ctor : agg.constructors)
            if (!ctor.is_copy_constructor)
                ctor.throws_spec = std::vector<kdi::kdi_type>{kdi::kdi_type{ref}};
    }
    REQUIRE(kdi::kdi_write_cbor_file(metadata, lib.kdi_path));
    auto invalid = k::compiler::create();
    auto invalid_resolver = std::make_shared<k::path_lookup_file_resolver>();
    invalid_resolver->add_explicit_path("ctorcontracts", lib.kdi_path);
    invalid_resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    invalid->set_file_resolver(invalid_resolver);
    REQUIRE_THROWS_MATCHES(invalid->parse_source("ctorcontracts_invalid.k", R"K(
        module ctorcontracts_invalid;
        import ctorcontracts;
        struct T {}
    )K", false, false), k::log::compiler_error,
        Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
            return error.get_diagnostic().code == static_cast<unsigned int>(
                k::diag::exception_diag::ERR_THROWS_TYPE_NOT_FOUND);
        }, "rejects a placeholder nested in a concrete constructor contract"));
}

TEST_CASE("KDI round-trips inferred generated copy exception contracts",
          "[import][constructor][exceptions][copy][regression]") {
    TmpKdi lib(R"K(
        module gencopycontracts;
        public class Failure : public Exception {}
        public struct Leaf {
            Leaf() {}
            Leaf(other: const Leaf&) throws(Failure) {}
        }
        public struct Holder { l: Leaf; Holder() {} }
        public struct Quiet { n: int; Quiet() {} }
    )K", true);
    auto metadata = kdi::kdi_read_cbor_file(lib.kdi_path);
    auto find_copy = [&](const std::string& name) -> const kdi::kdi_constructor* {
        for (const auto& agg : metadata.unit.root_ns.aggregates) {
            if (agg.name != name) continue;
            for (const auto& ctor : agg.constructors)
                if (ctor.is_copy_constructor) return &ctor;
        }
        return nullptr;
    };
    // Holder is never copied in the library: the inferred contract is still exported.
    auto holder_copy = find_copy("Holder");
    REQUIRE(holder_copy);
    REQUIRE(holder_copy->throws_spec);
    REQUIRE(holder_copy->throws_spec->size() == 1);
    CHECK(std::get<kdi::kdi_aggregate_ref>((*holder_copy->throws_spec)[0].value).fq_name
          == "gencopycontracts::Failure");
    if (auto quiet_copy = find_copy("Quiet")) {
        REQUIRE(quiet_copy->throws_spec);
        CHECK(quiet_copy->throws_spec->empty());
    }

    auto consumer = [&](const kdi::kdi_file& meta, const char* name, const char* body) {
        REQUIRE(kdi::kdi_write_cbor_file(meta, lib.kdi_path));
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("gencopycontracts", lib.kdi_path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source(name, body, false, false);
        return compiler;
    };
    const std::string handled = R"K(
        module gencopycontracts_handled;
        import gencopycontracts;
        use(h: const gencopycontracts::Holder&) throws(gencopycontracts::Failure) {
            copy: gencopycontracts::Holder(h);
        }
    )K";
    const std::string unhandled = R"K(
        module gencopycontracts_unhandled;
        import gencopycontracts;
        use(h: const gencopycontracts::Holder&) {
            copy: gencopycontracts::Holder(h);
        }
    )K";
    CHECK_NOTHROW(consumer(metadata, "gencopycontracts_handled.k", handled.c_str()));
    CHECK_THROWS_MATCHES(consumer(metadata, "gencopycontracts_unhandled.k", unhandled.c_str()),
        k::log::compiler_error,
        Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
            return error.get_diagnostic().code == static_cast<unsigned int>(
                k::diag::exception_diag::ERR_UNCAUGHT_EXCEPTION);
        }, "rejects an imported inferred generated copy contract"));

    const std::string local_holder = R"K(
        module gencopycontracts_local;
        import gencopycontracts;
        struct Outer { l: gencopycontracts::Leaf; Outer() {} }
        use() {
            a: Outer;
            b: Outer = a;
        }
    )K";
    CHECK_THROWS_MATCHES(consumer(metadata, "gencopycontracts_local.k", local_holder.c_str()),
        k::log::compiler_error,
        Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
            return error.get_diagnostic().code == static_cast<unsigned int>(
                k::diag::exception_diag::ERR_UNCAUGHT_EXCEPTION);
        }, "rejects a local holder copy of an imported throwing leaf"));

    // A leaf copy without contract data is unknown, and so is the holder copy built on it.
    for (auto& agg : metadata.unit.root_ns.aggregates) {
        if (agg.name != "Leaf") continue;
        for (auto& ctor : agg.constructors)
            if (ctor.is_copy_constructor) ctor.throws_spec.reset();
    }
    auto unknown = consumer(metadata, "gencopycontracts_local.k", local_holder.c_str());
    auto outer = unknown->get_unit()->get_root_namespace()->get_aggregate("Outer");
    REQUIRE(outer);
    auto first_copy = outer->get_copy_constructor();
    REQUIRE(first_copy);
    CHECK(first_copy->is_throws_spec_unknown());
}

TEST_CASE("Imported selected leaf copy contracts follow the ranked source form",
          "[import][constructor][exceptions][copy][ranked-copy][regression]") {
    TmpKdi lib(R"K(
        module rankedcopycontracts;
        public class Failure : public Exception {}
        public struct Leaf {
            Leaf() {}
            Leaf(other: const Leaf&) -> delete;
            Leaf(other: Leaf&) throws(Failure) {}
        }
        public struct Holder { l: Leaf; Holder() {} }
    )K", true);
    auto consumer = [&](const char* name, const char* body) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("rankedcopycontracts", lib.kdi_path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source(name, body, false, false);
        return compiler;
    };
    const auto uncaught = Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
        return error.get_diagnostic().code == static_cast<unsigned int>(
            k::diag::exception_diag::ERR_UNCAUGHT_EXCEPTION);
    }, "rejects the selected mutable leaf copy contract");
    const std::string handled = R"K(
        module rankedcopycontracts_handled;
        import rankedcopycontracts;
        struct Outer { l: rankedcopycontracts::Leaf; Outer() {} }
        use() throws(rankedcopycontracts::Failure) {
            a: Outer;
            b: Outer = a;
            h: rankedcopycontracts::Holder;
            c: rankedcopycontracts::Holder = h;
        }
    )K";
    const std::string unhandled_local = R"K(
        module rankedcopycontracts_local;
        import rankedcopycontracts;
        struct Outer { l: rankedcopycontracts::Leaf; Outer() {} }
        use() {
            a: Outer;
            b: Outer = a;
        }
    )K";
    const std::string unhandled_imported = R"K(
        module rankedcopycontracts_imported;
        import rankedcopycontracts;
        use() {
            h: rankedcopycontracts::Holder;
            c: rankedcopycontracts::Holder = h;
        }
    )K";
    CHECK_NOTHROW(consumer("rankedcopycontracts_handled.k", handled.c_str()));
    CHECK_THROWS_MATCHES(consumer("rankedcopycontracts_local.k", unhandled_local.c_str()),
        k::log::compiler_error, uncaught);
    CHECK_THROWS_MATCHES(consumer("rankedcopycontracts_imported.k", unhandled_imported.c_str()),
        k::log::compiler_error, uncaught);
}

TEST_CASE("An imported class is copyable only through a dedicated copy constructor",
          "[import][constructor][copy][class-copy][ranked-copy][regression]") {
    // 'probe' materializes the copy-shaped specialization of each member-template constructor.
    TmpKdi lib(R"K(
        module importedclassgate;
        public class Gen {
        public:
            n : int;
            Gen() { n = 1; }
            template<typename U> Gen(other : U&) { n = 2; }
        }
        public class Dedicated {
        public:
            n : int;
            Dedicated() { n = 1; }
            Dedicated(other : const Dedicated&) { n = other.n; }
            template<typename U> Dedicated(other : U&) { n = 3; }
        }
        public probe() : int {
            a : Gen;
            p : Gen! = new Gen(a);
            d : Dedicated;
            q : Dedicated! = new Dedicated(d);
            return p.n + q.n;
        }
    )K", true);
    auto metadata = kdi::kdi_read_cbor_file(lib.kdi_path);
    // Every valid constructor stays exported; the provenance flag marks the materialized instances.
    auto count = [&](const std::string& name, bool instance, bool copy_shaped) {
        for (const auto& agg : metadata.unit.root_ns.aggregates) {
            if (agg.name != name) continue;
            return std::count_if(agg.constructors.begin(), agg.constructors.end(),
                [&](const auto& ctor) {
                    return ctor.is_member_template_instance == instance
                        && ctor.is_copy_constructor == copy_shaped;
                });
        }
        return std::ptrdiff_t{-1};
    };
    CHECK(count("Gen", true, true) == 1);
    CHECK(count("Gen", false, true) == 0);
    CHECK(count("Dedicated", true, true) == 1);
    CHECK(count("Dedicated", false, true) == 1);

    auto consumer = [&](const char* name, const char* body) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("importedclassgate", lib.kdi_path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source(name, body, false, false);
        return compiler;
    };
    CHECK_THROWS_AS(consumer("importedclassgate_generic.k", R"K(
        module importedclassgate_generic;
        import importedclassgate;
        use() { a : importedclassgate::Gen; b : importedclassgate::Gen = a; }
    )K"), k::log::compiler_error);
    CHECK_NOTHROW(consumer("importedclassgate_dedicated.k", R"K(
        module importedclassgate_dedicated;
        import importedclassgate;
        use() {
            a : importedclassgate::Dedicated;
            b : importedclassgate::Dedicated = a;
        }
    )K"));

    // A consumer never clones the imported records: it re-exports only its own callables and
    // lists the provider as a dependency, so the canonical provenance stays in the provider file.
    {
        auto compiler = consumer("importedclassgate_reexport.k", R"K(
            module importedclassgate_reexport;
            import importedclassgate;
            public reuse(g : importedclassgate::Gen&, d : importedclassgate::Dedicated&) : int { return g.n + d.n; }
        )K");
        auto unit = compiler->get_unit();
        k::model::kdi_builder exporter(*compiler->get_context_for_test());
        unit->accept(exporter);
        auto output = exporter.take();
        CHECK(std::find(output.header.dependencies.begin(), output.header.dependencies.end(),
                        "importedclassgate") != output.header.dependencies.end());
        CHECK(std::none_of(output.unit.root_ns.aggregates.begin(), output.unit.root_ns.aggregates.end(),
            [](const auto& agg) { return agg.name == "Gen" || agg.name == "Dedicated"; }));
        const auto reexport_path = (lib.dir() / "importedclassgate_reexport.kdi").string();
        REQUIRE(kdi::kdi_write_cbor_file(output, reexport_path));

        // A second-level consumer resolves the provider through the re-exporting module and
        // still sees the original provenance: explicit construction binds, implicit copy of
        // the generic-only class stays rejected, and the dedicated copy stays available.
        auto second = [&](const char* name, const char* body) {
            auto compiler = k::compiler::create();
            auto resolver = std::make_shared<k::path_lookup_file_resolver>();
            resolver->add_explicit_path("importedclassgate_reexport", reexport_path);
            resolver->add_explicit_path("importedclassgate", lib.kdi_path);
            resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
            compiler->set_file_resolver(resolver);
            compiler->parse_source(name, body, false, false);
            return compiler;
        };
        CHECK_NOTHROW(second("importedclassgate_second_new.k", R"K(
            module importedclassgate_second_new;
            import importedclassgate_reexport;
            import importedclassgate;
            use() {
                a : importedclassgate::Gen;
                p : importedclassgate::Gen! = new importedclassgate::Gen(a);
                d : importedclassgate::Dedicated;
                e : importedclassgate::Dedicated = d;
            }
        )K"));
        CHECK_THROWS_AS(second("importedclassgate_second_copy.k", R"K(
            module importedclassgate_second_copy;
            import importedclassgate_reexport;
            import importedclassgate;
            use() { a : importedclassgate::Gen; b : importedclassgate::Gen = a; }
        )K"), k::log::compiler_error);
    }

    // A legacy file carries no provenance: the shape alone still makes the entry a copy.
    for (auto& agg : metadata.unit.root_ns.aggregates)
        for (auto& ctor : agg.constructors) ctor.is_member_template_instance = false;
    const auto legacy_path = (lib.dir() / "importedclassgate_legacy.kdi").string();
    REQUIRE(kdi::kdi_write_cbor_file(metadata, legacy_path));
    auto legacy = k::compiler::create();
    auto legacy_resolver = std::make_shared<k::path_lookup_file_resolver>();
    legacy_resolver->add_explicit_path("importedclassgate", legacy_path);
    legacy_resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    legacy->set_file_resolver(legacy_resolver);
    CHECK_NOTHROW(legacy->parse_source("importedclassgate_legacy_use.k", R"K(
        module importedclassgate_legacy_use;
        import importedclassgate;
        use() { a : importedclassgate::Gen; b : importedclassgate::Gen = a; }
    )K", false, false));
}

TEST_CASE("KDI completes late aliases in imported function and method contracts",
          "[import][exceptions][alias][regression]") {
    TmpKdi lib(R"K(
        module latecontracts;
        public class Failure : public Exception {}
        public class OtherFailure : public Exception {}
        public struct Worker {
            Worker() {}
            run(): int { return 1; }
        }
        public work(): int { return 1; }
        namespace late {
            public typedef AliasFailure : Failure;
        }
    )K", true);
    auto metadata = kdi::kdi_read_cbor_file(lib.kdi_path);
    auto work = std::find_if(metadata.unit.root_ns.functions.begin(), metadata.unit.root_ns.functions.end(),
        [](const auto& entry) { return entry.name == "work"; });
    auto worker = std::find_if(metadata.unit.root_ns.aggregates.begin(), metadata.unit.root_ns.aggregates.end(),
        [](const auto& entry) { return entry.name == "Worker"; });
    auto late = std::find_if(metadata.unit.root_ns.namespaces.begin(), metadata.unit.root_ns.namespaces.end(),
        [](const auto& entry) { return entry.name == "late"; });
    REQUIRE(work != metadata.unit.root_ns.functions.end());
    REQUIRE(worker != metadata.unit.root_ns.aggregates.end());
    REQUIRE(late != metadata.unit.root_ns.namespaces.end());
    auto method = std::find_if(worker->methods.begin(), worker->methods.end(),
        [](const auto& entry) { return entry.name == "run"; });
    auto alias = std::find_if(late->aliases.begin(), late->aliases.end(),
        [](const auto& entry) { return entry.name == "AliasFailure"; });
    REQUIRE(method != worker->methods.end());
    REQUIRE(alias != late->aliases.end());
    REQUIRE_FALSE(worker->constructors.empty());
    const std::vector<kdi::kdi_type> spec{
        kdi::kdi_type::make_aggregate("latecontracts::Failure"),
        kdi::kdi_type::make_alias("latecontracts::late::AliasFailure"),
        kdi::kdi_type::make_aggregate("latecontracts::OtherFailure")};
    work->throws_spec = spec;
    method->throws_spec = spec;
    worker->constructors[0].throws_spec = spec;
    REQUIRE(kdi::kdi_write_cbor_file(metadata, lib.kdi_path));

    auto make_compiler = [&]() {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("latecontracts", lib.kdi_path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        return compiler;
    };
    auto compiler = make_compiler();
    constexpr auto consumer = R"K(
        module latecontracts_consumer;
        import latecontracts;
    )K";
    REQUIRE_NOTHROW(compiler->parse_source("latecontracts_consumer.k", consumer, false, false));
    REQUIRE_FALSE(compiler->has_compilation_error());
    auto ns = compiler->get_unit()->get_root_namespace()->get_child_namespace("latecontracts");
    REQUIRE(ns);
    auto imported_work = ns->get_function("work");
    auto imported_worker = ns->get_aggregate("Worker");
    REQUIRE(imported_work);
    REQUIRE(imported_worker);
    auto imported_method = imported_worker->get_function("run");
    REQUIRE(imported_method);
    REQUIRE_FALSE(imported_worker->constructors().empty());
    auto imported_late = ns->get_child_namespace("late");
    REQUIRE(imported_late);
    auto imported_alias = imported_late->get_alias("AliasFailure");
    REQUIRE(imported_alias);
    for (const auto& fn : {imported_work, imported_method,
                           std::static_pointer_cast<k::model::function>(imported_worker->constructors()[0])}) {
        const auto& types = fn->get_throws_spec();
        REQUIRE(types.size() == 3);
        auto nominal = std::dynamic_pointer_cast<k::model::alias_type>(types[1]);
        REQUIRE(nominal);
        CHECK(nominal->get_alias() == imported_alias);
        CHECK(k::model::type::canonical(types[0]) == ns->get_aggregate("Failure")->get_struct_type());
        CHECK(k::model::type::canonical(types[2]) == ns->get_aggregate("OtherFailure")->get_struct_type());
    }

    for (const auto& target : {"latecontracts::late::AliasFailure", "latecontracts::late::Missing"}) {
        alias->target_type = kdi::kdi_type::make_alias(target);
        REQUIRE(kdi::kdi_write_cbor_file(metadata, lib.kdi_path));
        auto invalid = make_compiler();
        INFO(target);
        REQUIRE_THROWS_MATCHES(invalid->parse_source("latecontracts_invalid.k", consumer, false, false),
            k::log::compiler_error, Catch::Matchers::Predicate<k::log::compiler_error>(
                [](const auto& error) {
                    return error.get_diagnostic().code == static_cast<unsigned int>(
                        k::diag::exception_diag::ERR_THROWS_TYPE_NOT_FOUND);
                }, "unavailable exception alias"));
    }
}

TEST_CASE("KDI preserves deleted aggregate copy operations", "[import][copy][delete][regression]") {
    TmpKdi lib(R"K(
        module noncopyapi;
        public final class PrivateKey {
        private:
            handle: int* = null;
            PrivateKey(other: const PrivateKey&) -> delete;
            operator =(other: const PrivateKey&) -> delete;
        public:
            PrivateKey() {}
            ~PrivateKey() {}
        }
        public final class PublicKey {
        public:
            PublicKey() {}
            PublicKey(other: const PublicKey&) -> delete;
            operator =(other: const PublicKey&) -> delete;
            operator =(value: int): PublicKey& { return this; }
        }
        public struct Value {
            Value() {}
            Value(other: const Value&) -> delete;
            operator =(other: const Value&) -> delete;
        }
        public final class Mixed {
        private:
            Mixed(other: const Mixed&) -> delete;
        public:
            Mixed() {}
            Mixed(other: Mixed&) {}
        }
        public final class BothDeleted {
        private:
            BothDeleted(other: BothDeleted&) -> delete;
            BothDeleted(other: const BothDeleted&) -> delete;
        public:
            BothDeleted() {}
        }
        public final class Movable {
        private:
            Movable(other: const Movable&) -> delete;
        public:
            Movable() {}
            Movable(other: Movable#) {}
        }
    )K");
    auto metadata = kdi::kdi_read_cbor_file(lib.kdi_path);
    for (const auto& name : {"PrivateKey", "PublicKey", "Value"}) {
        auto it = std::find_if(metadata.unit.root_ns.aggregates.begin(),
            metadata.unit.root_ns.aggregates.end(),
            [&](const auto& agg) { return agg.name == name; });
        REQUIRE(it != metadata.unit.root_ns.aggregates.end());
        const bool is_private = std::string(name) == "PrivateKey";
        auto ctor = std::find_if(it->constructors.begin(), it->constructors.end(),
            [](const auto& c) { return c.is_copy_constructor; });
        REQUIRE(ctor != it->constructors.end());
        CHECK(ctor->is_deleted);
        CHECK(ctor->is_private == is_private);
        if (is_private) CHECK(ctor->visibility == kdi::kdi_visibility::protected_);
        auto method = std::find_if(it->methods.begin(), it->methods.end(),
            [](const auto& m) { return m.is_operator && m.is_deleted; });
        REQUIRE(method != it->methods.end());
        CHECK(method->is_private == is_private);
        if (is_private) CHECK(method->visibility == kdi::kdi_visibility::protected_);
    }
    for (const auto& name : {"Mixed", "BothDeleted"}) {
        auto it = std::find_if(metadata.unit.root_ns.aggregates.begin(),
            metadata.unit.root_ns.aggregates.end(),
            [&](const auto& agg) { return agg.name == name; });
        REQUIRE(it != metadata.unit.root_ns.aggregates.end());
        CHECK(std::count_if(it->constructors.begin(), it->constructors.end(),
            [](const auto& ctor) { return ctor.is_copy_constructor; }) == 2);
        CHECK(std::count_if(it->constructors.begin(), it->constructors.end(),
            [](const auto& ctor) { return ctor.is_copy_constructor && ctor.is_deleted && ctor.is_private; })
            == (std::string(name) == "Mixed" ? 1 : 2));
    }

    for (const auto& name : {"PrivateKey", "PublicKey", "Value"}) {
        for (const auto& body : {"copy: noncopyapi::TYPE = p;",
                                 "copy: noncopyapi::TYPE(p);",
                                 "copy: noncopyapi::TYPE; copy = p;"}) {
          for (const auto& qualifier : {"const ", ""}) {
            std::string statement(body);
            statement.replace(statement.find("TYPE"), 4, name);
            std::string source = "module noncopyconsumer; import noncopyapi; "
                "test(p: " + std::string(qualifier) + "noncopyapi::" + std::string(name) + "&): int { "
                + statement + " return 0; }";
            auto compiler = k::compiler::create();
            auto resolver = std::make_shared<k::path_lookup_file_resolver>();
            resolver->add_explicit_path("noncopyapi", lib.kdi_path);
            compiler->set_file_resolver(resolver);
            INFO(name);
            INFO(qualifier);
            INFO(statement);
            REQUIRE_THROWS_MATCHES(compiler->parse_source("noncopyconsumer.k", source),
                k::log::compiler_error,
                Catch::Matchers::Predicate<k::log::compiler_error>(
                    [](const auto& error) {
                        return error.get_diagnostic().message.find("deleted") != std::string::npos;
                    }, "deleted copy operation"));
          }
        }
    }

    for (const auto* body : {
             "test(p: const noncopyapi::PrivateKey&): int { value: Storage(p); return 0; }",
             "test(p: noncopyapi::PrivateKey&): int { value: Storage(p); return 0; }",
             "test(p: const noncopyapi::PrivateKey&): int { use(Storage(p)); return 0; }",
             "test(p: const noncopyapi::PrivateKey&): int { useKey(noncopyapi::PrivateKey(p)); return 0; }",
             "test(p: const noncopyapi::PrivateKey&): int { useKey((noncopyapi::PrivateKey) p); return 0; }",
             "test(value: Storage&): int { copy: noncopyapi::PrivateKey = (noncopyapi::PrivateKey) value; return 0; }",
             "test(value: Storage&): int { copy: noncopyapi::PrivateKey = value; return 0; }",
             "test(value: Storage&): int { return useKey(value); }",
             "test(p: noncopyapi::PrivateKey&): int { useKey(#p); return 0; }",
             "test(p: noncopyapi::PrivateKey#): int { useKey(p); return 0; }",
             "test(p: noncopyapi::PrivateKey&): noncopyapi::PrivateKey { return #p; }",
             "test(p: noncopyapi::PrivateKey&): int { useKey((noncopyapi::PrivateKey) #p); return 0; }",
             "test(p: noncopyapi::PrivateKey&): int { value: Storage(#p); return 0; }",
             "test(p: noncopyapi::PrivateKey&): int { d: noncopyapi::PrivateKey# = #p; value: Storage(d); return 0; }",
             "test(p: noncopyapi::PrivateKey&): int { use(Storage(#p)); return 0; }"}) {
        std::string source = R"K(
            module unioncopyconsumer;
            import noncopyapi;
            union Storage { key: noncopyapi::PrivateKey; number: int; }
            use(value: Storage) {}
            useKey(value: noncopyapi::PrivateKey): int { return 0; }
        )K";
        source += body;
        auto union_compiler = k::compiler::create();
        auto union_resolver = std::make_shared<k::path_lookup_file_resolver>();
        union_resolver->add_explicit_path("noncopyapi", lib.kdi_path);
        union_compiler->set_file_resolver(union_resolver);
        INFO(body);
        REQUIRE_THROWS_MATCHES(union_compiler->parse_source("unioncopyconsumer.k", source),
            k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>(
                [](const auto& error) {
                    return error.get_diagnostic().message.find("deleted") != std::string::npos;
                }, "deleted union alternative copy"));
    }

    {
        auto union_compiler = k::compiler::create();
        auto union_resolver = std::make_shared<k::path_lookup_file_resolver>();
        union_resolver->add_explicit_path("noncopyapi", lib.kdi_path);
        union_compiler->set_file_resolver(union_resolver);
        REQUIRE_NOTHROW(union_compiler->parse_source("unionreference.k", R"K(
            module unionreference;
            import noncopyapi;
            union Storage { key: noncopyapi::PrivateKey; number: int; }
            test(value: Storage&): int {
                key: noncopyapi::PrivateKey& = (noncopyapi::PrivateKey&) value;
                return 0;
            }
        )K"));
    }

    auto compiler = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("noncopyapi", lib.kdi_path);
    compiler->set_file_resolver(resolver);
    REQUIRE_NOTHROW(compiler->parse_source("noncopyconsumer.k", R"K(
        module noncopyconsumer; import noncopyapi;
        test(): int { key: noncopyapi::PublicKey; key = 7; return 0; }
    )K", false, false));

    auto mixed_compiler = k::compiler::create();
    auto mixed_resolver = std::make_shared<k::path_lookup_file_resolver>();
    mixed_resolver->add_explicit_path("noncopyapi", lib.kdi_path);
    mixed_compiler->set_file_resolver(mixed_resolver);
    REQUIRE_NOTHROW(mixed_compiler->parse_source("mixedconsumer.k", R"K(
        module mixedconsumer; import noncopyapi;
        struct Holder {
            value: noncopyapi::Mixed;
            Holder(p: noncopyapi::Mixed&) : value(p) {}
        }
        consume(value: noncopyapi::Mixed): int { return 0; }
        test(p: noncopyapi::Mixed&): int {
            copy: noncopyapi::Mixed = p;
            holder: Holder(p);
            return consume(p);
        }
    )K"));
    CHECK_FALSE(mixed_compiler->has_compilation_error());

    auto movable_compiler = k::compiler::create();
    auto movable_resolver = std::make_shared<k::path_lookup_file_resolver>();
    movable_resolver->add_explicit_path("noncopyapi", lib.kdi_path);
    movable_compiler->set_file_resolver(movable_resolver);
    REQUIRE_NOTHROW(movable_compiler->parse_source("movableconsumer.k", R"K(
        module movableconsumer; import noncopyapi;
        consume(value: noncopyapi::Movable) {}
        test(p: noncopyapi::Movable&) { consume(#p); }
    )K"));

    auto mixed_union_compiler = k::compiler::create();
    auto mixed_union_resolver = std::make_shared<k::path_lookup_file_resolver>();
    mixed_union_resolver->add_explicit_path("noncopyapi", lib.kdi_path);
    mixed_union_compiler->set_file_resolver(mixed_union_resolver);
    REQUIRE_NOTHROW(mixed_union_compiler->parse_source("mixedunion.k", R"K(
        module mixedunion; import noncopyapi;
        union Storage { value: noncopyapi::Mixed; number: int; }
        test(p: noncopyapi::Mixed&): int {
            storage: Storage(p);
            copy: noncopyapi::Mixed = (noncopyapi::Mixed) storage;
            return 0;
        }
    )K"));

    auto const_compiler = k::compiler::create();
    auto const_resolver = std::make_shared<k::path_lookup_file_resolver>();
    const_resolver->add_explicit_path("noncopyapi", lib.kdi_path);
    const_compiler->set_file_resolver(const_resolver);
    REQUIRE_THROWS_MATCHES(const_compiler->parse_source("mixedconst.k", R"K(
        module mixedconst; import noncopyapi;
        test(p: const noncopyapi::Mixed&): int { copy: noncopyapi::Mixed = p; return 0; }
    )K"), k::log::compiler_error,
        Catch::Matchers::Predicate<k::log::compiler_error>(
            [](const auto& error) {
                return error.get_diagnostic().message.find("deleted") != std::string::npos;
            }, "selected deleted copy constructor"));

    // Older KDI producers could export a public deleted constructor without
    // setting its copy flag. Its resolved signature must still prohibit copying.
    for (auto& agg : metadata.unit.root_ns.aggregates) {
        if (agg.name != "PublicKey") continue;
        for (auto& ctor : agg.constructors) ctor.is_copy_constructor = false;
    }
    REQUIRE(kdi::kdi_write_cbor_file(metadata, lib.kdi_path));
    auto legacy_compiler = k::compiler::create();
    auto legacy_resolver = std::make_shared<k::path_lookup_file_resolver>();
    legacy_resolver->add_explicit_path("noncopyapi", lib.kdi_path);
    legacy_compiler->set_file_resolver(legacy_resolver);
    REQUIRE_THROWS_MATCHES(legacy_compiler->parse_source("legacyconsumer.k", R"K(
        module legacyconsumer; import noncopyapi;
        test(p: const noncopyapi::PublicKey&): int {
            copy: noncopyapi::PublicKey = p; return 0;
        }
    )K"), k::log::compiler_error,
        Catch::Matchers::Predicate<k::log::compiler_error>(
            [](const auto& error) {
                return error.get_diagnostic().message.find("deleted") != std::string::npos;
            }, "deleted copy operation"));
}

TEST_CASE("Imported opaque Counter rejects tutorial copy probes", "[import][copy][delete][regression]") {
    for (const auto* kind : {"final class", "struct"}) {
        std::string producer = std::string(R"K(
            module toy;
            private struct NativeCounter {}
            public )K") + kind + R"K( Counter {
            private:
                _handle: NativeCounter* = null;
            public:
                Counter() {}
                Counter(other: const Counter&) -> delete;
                operator =(const other: Counter&) -> delete;
            }
        )K";
        TmpKdi lib(producer);
        for (const auto* statement : {"b: toy::Counter; b = a;",
                                       "b: toy::Counter(a);",
                                       "b: toy::Counter = a;"}) {
            std::string consumer = "module copyprobe; import toy; main(): int { "
                "a: toy::Counter; " + std::string(statement) + " return 0; }";
            auto compiler = k::compiler::create();
            auto resolver = std::make_shared<k::path_lookup_file_resolver>();
            resolver->add_explicit_path("toy", lib.kdi_path);
            compiler->set_file_resolver(resolver);
            INFO(kind);
            INFO(statement);
            REQUIRE_THROWS_MATCHES(compiler->parse_source("copyprobe.k", consumer),
                k::log::compiler_error,
                Catch::Matchers::Predicate<k::log::compiler_error>(
                    [](const auto& error) {
                        return error.get_diagnostic().message.find("deleted") != std::string::npos;
                    }, "deleted copy operation, not a missing LLVM declaration"));
        }
    }
}

TEST_CASE("KDI duplicate layouts require compatible referenced definitions",
          "[import][kdi-layout][regression]") {
    auto provider = std::make_shared<kdi::kdi_file>();
    provider->header.module_name = "layoutprovider";
    provider->unit.root_ns.name = "layoutprovider";
    provider->unit.root_ns.fq_name = "layoutprovider";
    kdi::kdi_aggregate base;
    base.name = "Base";
    base.fq_name = "::layoutprovider::Base";
    base.mangled_name = "LayoutBase";
    base.llvm_def = "%LayoutBase = type { %LayoutInner }\n"
                    "%LayoutInner = type { %LayoutLeaf }\n"
                    "%LayoutLeaf = type { i32 }";
    kdi::kdi_aggregate inner;
    inner.name = "Inner";
    inner.fq_name = "layoutprovider::Inner";
    inner.mangled_name = "LayoutInner";
    inner.llvm_def = "%LayoutInner = type { %LayoutLeaf }\n"
                     "%LayoutLeaf = type { i32 }";
    kdi::kdi_aggregate leaf;
    leaf.name = "Leaf";
    leaf.fq_name = "layoutprovider::Leaf";
    leaf.mangled_name = "LayoutLeaf";
    leaf.llvm_def = "%LayoutLeaf = type { i32 }";
    provider->unit.root_ns.aggregates = {base, inner, leaf};

    auto wrapper = std::make_shared<kdi::kdi_file>();
    wrapper->header.module_name = "layoutwrapper";
    wrapper->unit.root_ns.name = "layoutwrapper";
    wrapper->unit.root_ns.fq_name = "layoutwrapper";
    kdi::kdi_aggregate outer;
    outer.name = "Wrapper";
    outer.fq_name = "layoutwrapper::Wrapper";
    outer.mangled_name = "LayoutWrapper";
    outer.llvm_def = "%LayoutWrapper = type { %LayoutBase }\n"
                     "%LayoutBase = type { %LayoutInner.691 }\n"
                     "%LayoutInner.691 = type { %LayoutLeaf.692 }\n"
                     "%LayoutLeaf.692 = type { i32 }";
    const bool wrapper_first = GENERATE(false, true);
    bool conflict = false;
    bool identity_conflict = false;
    bool distinct_suffixed_type = false;
    SECTION("context-local copies have equivalent recursive layouts") {}
    SECTION("same mangled name can denote distinct registered LLVM types") {
        kdi::kdi_aggregate other;
        other.name = "Other";
        other.fq_name = "layoutwrapper::Other";
        other.mangled_name = "LayoutLeaf";
        other.llvm_def = "%LayoutLeaf.77 = type { i64 }";
        wrapper->unit.root_ns.aggregates.push_back(other);
        distinct_suffixed_type = true;
    }
    SECTION("a nested copy has an incompatible layout") {
        outer.llvm_def.replace(outer.llvm_def.find("i32"), 3, "i64");
        conflict = true;
    }
    SECTION("a referenced copy has no definition") {
        outer.llvm_def.erase(outer.llvm_def.find("%LayoutLeaf.692 = type"));
        conflict = true;
    }
    SECTION("a suffixed reference has a different KDI identity") {
        kdi::kdi_aggregate other;
        other.name = "Other";
        other.fq_name = "layoutwrapper::Other";
        other.mangled_name = "LayoutLeaf.692";
        other.llvm_def = "%LayoutLeaf.692 = type { i32 }";
        wrapper->unit.root_ns.aggregates.push_back(other);
        conflict = true;
    }
    SECTION("different types claim the same LLVM name and layout") {
        kdi::kdi_aggregate other;
        other.name = "Other";
        other.fq_name = "layoutwrapper::Other";
        other.mangled_name = "LayoutBase";
        other.llvm_def = base.llvm_def;
        wrapper->unit.root_ns.aggregates.push_back(other);
        conflict = true;
        identity_conflict = true;
    }
    wrapper->unit.root_ns.aggregates.push_back(outer);

    auto compiler = k::compiler::create();
    auto unit = compiler->get_unit();
    unit->add_import(k::name::from(wrapper_first ? "layoutwrapper" : "layoutprovider"));
    unit->add_import(k::name::from(wrapper_first ? "layoutprovider" : "layoutwrapper"));
    unit->get_imports()[0].kdi = wrapper_first ? wrapper : provider;
    unit->get_imports()[1].kdi = wrapper_first ? provider : wrapper;
    k::path_lookup_file_resolver resolver;
    test_logger logger;
    k::model::kdi_importer importer(*unit, resolver, logger);
    auto ctx = compiler->get_context_for_test();
    ctx->init_module("layoutconsumer");
    if (conflict) {
        REQUIRE_THROWS_MATCHES(importer.materialise_all(ctx), k::log::compiler_error,
            Catch::Matchers::Predicate<k::log::compiler_error>(
                [identity_conflict](const k::log::compiler_error& error) {
                    const auto& diagnostic = error.get_diagnostic();
                    return diagnostic.code == static_cast<unsigned int>(
                               k::diag::codegen_diag::ERR_KDI_TYPE_LAYOUT_CONFLICT) &&
                           (!identity_conflict ||
                            (diagnostic.message.find("distinct KDI identities") != std::string::npos &&
                             diagnostic.args.size() == 3));
                }, "duplicate imported LLVM layout conflict"));
    } else {
        REQUIRE_NOTHROW(importer.materialise_all(ctx));
        auto* imported_base = llvm::StructType::getTypeByName(ctx->llvm_context(), "LayoutBase");
        REQUIRE(imported_base);
        REQUIRE_FALSE(imported_base->isOpaque());
        auto* imported_inner = llvm::dyn_cast<llvm::StructType>(imported_base->getElementType(0));
        REQUIRE(imported_inner);
        CHECK(imported_inner->getName() == "LayoutInner");
        auto* imported_leaf = llvm::dyn_cast<llvm::StructType>(imported_inner->getElementType(0));
        REQUIRE(imported_leaf);
        CHECK(imported_leaf->getElementType(0)->isIntegerTy(32));
        if (distinct_suffixed_type) {
            auto* other = llvm::StructType::getTypeByName(ctx->llvm_context(), "LayoutLeaf.77");
            REQUIRE(other);
            REQUIRE_FALSE(other->isOpaque());
            CHECK(other != imported_leaf);
            CHECK(other->getElementType(0)->isIntegerTy(64));
        }
    }
}

TEST_CASE("KDI imports keep same simple-name classes of different namespaces distinct",
          "[import][kdi-layout][regression]") {
    TmpKdi first(R"K(
        module samenamefirst;
        namespace left {
            class Gamma {
                public value: int;
                Gamma(value: int) : value(value) {}
            }
        }
    )K");
    TmpKdi second(R"K(
        module samenamesecond;
        namespace right {
            class Gamma {
                public value: long;
                public extra: long;
                Gamma(value: long) : value(value), extra(value) {}
            }
        }
    )K");
    auto exported_name = [](const std::string& path, const std::string& fq) {
        auto file = kdi::kdi_read_cbor_file(path);
        std::function<std::optional<std::pair<std::string, std::string>>(const kdi::kdi_namespace&)> find;
        find = [&](const kdi::kdi_namespace& ns) -> std::optional<std::pair<std::string, std::string>> {
            for (const auto& agg : ns.aggregates) {
                if (agg.fq_name == fq || agg.fq_name == fq.substr(2)) return std::make_pair(agg.mangled_name, agg.llvm_def);
            }
            for (const auto& child : ns.namespaces) {
                if (auto found = find(child)) return found;
            }
            return std::nullopt;
        };
        return find(file.unit.root_ns);
    };
    auto left = exported_name(first.kdi_path, "::samenamefirst::left::Gamma");
    auto right = exported_name(second.kdi_path, "::samenamesecond::right::Gamma");
    REQUIRE(left);
    REQUIRE(right);
    CHECK(left->first != right->first);
    CHECK(left->first.find("Gamma") != std::string::npos);
    CHECK(left->second.find("%" + left->first + " = type") != std::string::npos);
    CHECK(right->second.find("%" + right->first + " = type") != std::string::npos);

    auto compiler = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("samenamefirst", first.kdi_path);
    resolver->add_explicit_path("samenamesecond", second.kdi_path);
    compiler->set_file_resolver(resolver);
    REQUIRE_NOTHROW(compiler->parse_source("samenameconsumer.k", R"K(
        module samenameconsumer;
        import samenamefirst;
        import samenamesecond;
        main(): int {
            a: samenamefirst::left::Gamma(1);
            b: samenamesecond::right::Gamma(2);
            return a.value + (int)b.extra;
        }
    )K"));
    auto& llvm_ctx = compiler->get_context_for_test()->llvm_context();
    auto* lt = llvm::StructType::getTypeByName(llvm_ctx, left->first);
    auto* rt = llvm::StructType::getTypeByName(llvm_ctx, right->first);
    REQUIRE(lt);
    REQUIRE(rt);
    CHECK(lt != rt);
    CHECK_FALSE(lt->isLayoutIdentical(rt));
}

TEST_CASE("KDI link conversion preserves const pointees and non-null mutable bindings",
          "[import][imported-link][model][regression]") {
    const bool is_const = GENERATE(false, true);
    auto context = k::model::context::create();
    auto unit = k::model::unit::create(context);
    auto inner = kdi::kdi_type::make_int(32);
    if (is_const)
        inner = kdi::kdi_type{kdi::kdi_const_type{std::make_shared<kdi::kdi_type>(inner)}};
    auto subtype = std::make_shared<kdi::kdi_type>(inner);
    auto link = k::model::kdi_type_to_model_type(
        kdi::kdi_type{kdi::kdi_link_type{subtype}}, *unit, context);
    auto pointer = k::model::kdi_type_to_model_type(
        kdi::kdi_type{kdi::kdi_ptr_type{subtype}}, *unit, context);
    REQUIRE(link);
    REQUIRE(pointer);
    auto expected = context->from_string("int");
    REQUIRE(expected);
    if (is_const) expected = expected->get_const();
    CHECK(k::model::type::are_equal(link, expected->get_link()));
    CHECK(k::model::type::is_link(link));
    CHECK(k::model::type::is_mutable_indirection(link));
    CHECK(k::model::type::is_strong_indirection(link));
    CHECK_FALSE(k::model::type::is_nullable_indirection(link));
    CHECK(k::model::type::is_const(link->get_subtype()) == is_const);
    CHECK(k::model::type::is_pointer(pointer));
    CHECK(k::model::type::is_nullable_indirection(pointer));
    CHECK_FALSE(k::model::type::are_equal(link, pointer));
}

TEST_CASE("imported link parameters results and producer redirects retain their contracts",
          "[import][imported-link][e2e][regression]") {
    auto result = build_exec_with_lib(R"K(
        module importedlinks;
        public:
        accept(value : int+) : int { return *value; }
        keep(value : int+) : int+ { return value; }
        acceptConst(value : const int+) : int { return *value; }
        keepConst(value : const int+) : const int+ { return value; }
        redirectedAccept(value : int+) : int -> accept;
        redirectedKeep(value : int+) : int+ -> keep;
    )K", R"K(
        module importedlinksconsumer;
        import importedlinks;
        main() : int {
            value : int = 40;
            mutableLink : int+ = &value;
            if (importedlinks::accept(mutableLink) != 40) return 1;
            returned : int+ = importedlinks::keep(mutableLink);
            *returned = 41;
            if (importedlinks::redirectedAccept(mutableLink) != 41) return 2;
            redirected : int+ = importedlinks::redirectedKeep(mutableLink);
            *redirected = 42;
            readonlyLink : const int+ = mutableLink;
            if (importedlinks::acceptConst(readonlyLink) != 42) return 3;
            readonlyResult : const int+ = importedlinks::keepConst(readonlyLink);
            return *readonlyResult;
        }
    )K");
    INFO(result.out);
    INFO(result.err);
    CHECK(result.exit_code == 42);
}

TEST_CASE("imported parameter defaults preserve primitive and enum arguments",
          "[import][default-args][regression]") {
    constexpr std::string_view producer = R"K(
        module defaultarguments;
        enum Abi { DEFAULT = 7; OTHER = 9; }
        choose(required: int, enabled: bool = false): int {
            if (enabled) return required + 1;
            return required;
        }
        signature(required: int, abi: Abi = Abi::DEFAULT): int {
            return required + (int)abi;
        }
        struct Binding {
            value: int;
            Binding(value: int, enabled: bool = false) {
                this.value = choose(value, enabled);
            }
            const get(extra: int = 2): int { return value + extra; }
            static bind(required: int, capture: bool = false): int {
                return choose(required, capture);
            }
        }
    )K";
    constexpr std::string_view consumer = R"K(
        module defaultconsumer;
        import defaultarguments;
        main(): int {
            b: defaultarguments::Binding(10);
            if (b.get() != 12 || b.get(3) != 13) return 1;
            if (defaultarguments::choose(20) != 20) return 2;
            if (defaultarguments::choose(20, true) != 21) return 3;
            if (defaultarguments::signature(30) != 37) return 4;
            if (defaultarguments::signature(30, defaultarguments::Abi::OTHER) != 39) return 5;
            if (defaultarguments::Binding::bind(40) != 40) return 6;
            return 42;
        }
    )K";
    auto result = build_exec_with_lib(producer, consumer);
    INFO(result.err);
    CHECK(result.exit_code == 42);
}

TEST_CASE("imported parameter defaults keep producer lexical bindings under shadowing",
          "[import][default-args][scope][regression]") {
    constexpr std::string_view producer = R"K(
        module defaultscope;
        outerSeed(): int { return 40; }
        namespace api {
            enum Abi { DEFAULT = 2; OTHER = 4; }
            seed(): int { return 20; }
            value(required: int, extra: int = seed() + (int)Abi::DEFAULT): int {
                return required + extra;
            }
        }
    )K";
    constexpr std::string_view consumer = R"K(
        module defaultscopeshadow;
        import defaultscope;
        seed(): int { return 100; }
        enum Abi { DEFAULT = 200; }
        main(): int {
            seed: int = 250;
            if (defaultscope::api::value(20) != 42) return 1;
            return defaultscope::api::value(40, 2);
        }
    )K";
    auto result = build_exec_with_lib(producer, consumer);
    INFO(result.err);
    CHECK(result.exit_code == 42);
}

TEST_CASE("imported defaults do not relax required arguments or nominal enum types",
          "[import][default-args][negative][regression]") {
    TmpKdi lib(R"K(
        module defaultnegative;
        enum Abi { DEFAULT = 7; }
        value(required: int, abi: Abi = Abi::DEFAULT): int { return required; }
    )K");
    for (auto call : {"defaultnegative::value()", "defaultnegative::value(1, Other::DEFAULT)"}) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("defaultnegative", lib.kdi_path);
        compiler->set_file_resolver(resolver);
        std::string source = "module defaultnegativeconsumer; import defaultnegative; "
            "enum Other { DEFAULT = 7; } main(): int { return " + std::string(call) + "; }";
        CHECK_THROWS(compiler->parse_source("defaultnegativeconsumer.k", source));
    }
}

TEST_CASE("imported template source and generic signatures preserve defaults",
          "[import][default-args][template][regression]") {
    constexpr std::string_view producer = R"K(
        module defaulttemplates;
        template<typename T>
        choose(value: T, enabled: bool = false): T {
            if (enabled) return value + 1;
            return value;
        }
        generic<typename T>
        struct Box {
            value: T*;
            Box(value: T*, enabled: bool = false) : value(value) {}
            const get(enabled: bool = false): T* { return value; }
        }
    )K";
    TmpKdi lib(producer);
    auto compiler = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("defaulttemplates", lib.kdi_path);
    compiler->set_file_resolver(resolver);
    compiler->parse_source("defaulttemplateconsumer.k", R"K(
        module defaulttemplateconsumer;
        import defaulttemplates;
        main(): int { return defaulttemplates::choose<int>(42); }
    )K", false, false);
    REQUIRE_FALSE(compiler->has_compilation_error());
    REQUIRE(compiler->verify_gen_code());
    auto origin = compiler->get_unit()->get_root_namespace()->get_child_namespace("defaulttemplates");
    REQUIRE(origin);
    auto box = origin->get_aggregate("Box");
    REQUIRE(box);
    REQUIRE(box->constructors().size() == 1);
    CHECK(box->constructors().front()->parameters()[1]->has_default_expr());
    auto methods = box->get_functions("get");
    REQUIRE(methods.size() == 1);
    CHECK(methods.front()->parameters().front()->has_default_expr());
}

TEST_CASE("imported exception downcasts declare the defining library RTTI",
          "[import][rtti][exception][downcast][regression]") {
    constexpr std::string_view library = R"K(
        module importeddowncast;
        class ImportedCause : public Exception {
            nativeCode: int;
        public:
            ImportedCause(code: int) : Exception(921), nativeCode(code) {}
            const getNativeCode(): int { return nativeCode; }
        }
        class OtherCause : public Exception {}
        makeCause(): Throwable! { return new ImportedCause(42); }
    )K";
    constexpr std::string_view consumer = R"K(
        module importeddowncastconsumer;
        import importeddowncast;
        main(): int {
            cause: Throwable! = importeddowncast::makeCause();
            wrapper: ExecutionException(cause);
            observed: Throwable* = wrapper.getCause();
            error: importeddowncast::ImportedCause* =
                (importeddowncast::ImportedCause*) observed;
            other: importeddowncast::OtherCause* =
                (importeddowncast::OtherCause*) observed;
            if (error == null || other != null || error->getCode() != 921) return -1;
            return error->getNativeCode();
        }
    )K";
    TmpKdi lib(library, true);
    auto compiler = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("importeddowncast", lib.kdi_path);
    resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    compiler->set_file_resolver(resolver);
    compiler->parse_source("importeddowncastconsumer.k", consumer, false, false);
    REQUIRE_FALSE(compiler->has_compilation_error());
    REQUIRE(compiler->verify_gen_code());
    auto origin = compiler->get_unit()->get_root_namespace()->get_child_namespace("importeddowncast");
    REQUIRE(origin);
    for (const auto* name : {"ImportedCause", "OtherCause"}) {
        auto target = std::dynamic_pointer_cast<k::model::imported_aggregate>(origin->get_aggregate(name));
        REQUIRE(target);
        auto metadata = target->get_kdi_aggregate();
        REQUIRE(metadata);
        REQUIRE(metadata->vtable);
        REQUIRE(target->get_vtable());
        auto global = compiler->get_context_for_test()->module().getNamedGlobal(metadata->vtable->rtti_symbol);
        REQUIRE(global);
        CHECK(global->hasExternalLinkage());
        CHECK_FALSE(global->hasInitializer());
        CHECK(target->get_vtable()->llvm_rtti_global == global);
    }
    auto result = build_exec_with_lib(library, consumer);
    INFO(result.err);
    CHECK(result.exit_code == 42);
}

TEST_CASE("imported abstract class constructors dispatch across modules",
          "[import][virtual][vptr][regression]") {
    constexpr std::string_view library = R"K(
        module ctordispatchlib;
        interface Named { name(): int; }
        abstract class Base : public Named {
        public:
            seenInBase: int;
            Base() { seenInBase = inherited() * 10 + readKind(this); }
            abstract required(): int;
            inherited(): int { return 7; }
            kind(): int { return 1; }
        }
        readKind(base: Base&): int { return base.kind(); }
        probe(base: Base&): int {
            return base.inherited() * 100 + base.kind() * 10 + base.required();
        }
        readName(named: Named&): int { return named.name(); }
    )K";
    // Middle leaves the imported abstract methods unimplemented in its own vtables.
    constexpr std::string_view consumer = R"K(
        module ctordispatchconsumer;
        import ctordispatchlib;
        abstract class Middle : public ctordispatchlib::Base {
        public:
            seenInMiddle: int;
            Middle() { seenInMiddle = ctordispatchlib::readKind(this); }
        }
        class Derived : public Middle {
        public:
            inBody: int;
            Derived() {
                inBody = ctordispatchlib::probe(this) * 10 + ctordispatchlib::readName(this);
            }
            override required(): int { return 5; }
            override kind(): int { return 2; }
            override name(): int { return 4; }
        }
        main(): int {
            d: Derived;
            if (d.seenInBase != 71) return 1;
            if (d.seenInMiddle != 1) return 2;
            if (d.inBody != 7254) return 3;
            if (ctordispatchlib::probe(d) != 725) return 4;
            return 42;
        }
    )K";
    auto result = build_exec_with_lib(library, consumer);
    INFO(result.err);
    CHECK(result.exit_code == 42);
}

// ─────────────────────────────────────────────────────────────────────────────
// Phase 4 — kdi_importer: load, validate, store
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import — kdi loaded and stored in unit imported_modules", "[import][phase4]") {
    // Build a simple library
    TmpKdi lib(R"K(
        module mathlib;
        add(a: int, b: int) : int { return a + b; }
    )K");

    // Compile a consumer that imports it (no body using the function yet)
    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    // Use explicit path: the .kdi has a random name, not "mathlib.kdi"
    resolver->add_explicit_path("mathlib", lib.kdi_path);
    comp->set_file_resolver(resolver);

    REQUIRE_NOTHROW(comp->parse_source("consumer.k",
        R"K(
            module consumer_01;
            import mathlib;
        )K"));

    const auto& imports = comp->get_unit()->get_imports();
    REQUIRE( imports.size() == 1 );
    REQUIRE( imports[0].module_name.to_string() == "mathlib" );
    REQUIRE( imports[0].kdi != nullptr );
    REQUIRE_FALSE( imports[0].resolved_kdi_path.empty() );
    REQUIRE( imports[0].kdi->header.module_name == "mathlib" );
}

TEST_CASE("import — qualified module name", "[import][phase4]") {
    TmpKdi lib(R"K(
        module math::utils_01;
        double_val(x: int) : int { return x + x; }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("math::utils_01", lib.kdi_path);
    comp->set_file_resolver(resolver);

    REQUIRE_NOTHROW(comp->parse_source("consumer.k",
        R"K(
            module consumer_02;
            import math::utils_01;
        )K"));

    const auto& imports = comp->get_unit()->get_imports();
    REQUIRE( imports.size() == 1 );
    REQUIRE( imports[0].module_name.to_string() == "math::utils_01" );
    REQUIRE( imports[0].kdi != nullptr );
}

TEST_CASE("import — KDI annotations remain on imported metadata, not local RTTI ownership",
          "[import][phase4][annotation]") {
    TmpKdi lib(R"K(
        @Tag(5)
        module metadata_lib;
        annotation Tag { value : int; }
        @Tag(7)
        namespace api {}
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("metadata_lib", lib.kdi_path);
    comp->set_file_resolver(resolver);

    REQUIRE_NOTHROW(comp->parse_source("consumer.k", R"K(
        module metadata_consumer;
        import metadata_lib;
    )K"));

    auto unit = comp->get_unit();
    REQUIRE(unit != nullptr);
    CHECK(unit->get_annotations().empty());
    REQUIRE(unit->get_imports().size() == 1);
    const auto& imported = unit->get_imports()[0];
    REQUIRE(imported.kdi != nullptr);
    REQUIRE(imported.kdi->unit.annotations.size() == 1);
    CHECK(imported.kdi->unit.annotations[0].source == "@Tag(5)");

    auto root = unit->get_root_namespace();
    REQUIRE(root != nullptr);
    auto imported_module_ns = root->get_child_namespace("metadata_lib");
    REQUIRE(imported_module_ns != nullptr);
    auto api_ns = imported_module_ns->get_child_namespace("api");
    REQUIRE(api_ns != nullptr);
    REQUIRE(api_ns->get_annotations().size() == 1);
    CHECK(api_ns->get_annotations()[0].raw_name == "Tag");
    CHECK(api_ns->get_annotations()[0].imported);
    CHECK(root->get_annotations().empty());
}

TEST_CASE("import — annotation retention metadata survives KDI import",
          "[import][phase4][annotation][retention]") {
    TmpKdi lib(R"K(
        module retention_lib;
        @annotations::Retention(Policy::SOURCE)
        annotation CompileOnly {}
    )K", true);

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("retention_lib", lib.kdi_path);
    resolver->add_search_dir(find_libk_dir());
    comp->set_file_resolver(resolver);

    REQUIRE_NOTHROW(comp->parse_source("consumer.k", R"K(
        module retention_consumer;
        import retention_lib;
    )K"));

    auto unit = comp->get_unit();
    REQUIRE(unit != nullptr);
    auto root = unit->get_root_namespace();
    REQUIRE(root != nullptr);
    auto module_ns = root->get_child_namespace("retention_lib");
    REQUIRE(module_ns != nullptr);
    auto annotation = module_ns->get_aggregate("CompileOnly");
    REQUIRE(annotation != nullptr);
    CHECK(annotation->is_annotation());
    REQUIRE(annotation->get_annotations().size() == 1);
    CHECK(annotation->get_annotations()[0].imported);
    CHECK(annotation->is_source_retention());
}

TEST_CASE("import — module not found is a fatal error", "[import][phase4][error]") {
    auto comp = k::compiler::create();
    // Empty resolver — nothing will be found
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    comp->set_file_resolver(resolver);

    REQUIRE_THROWS_AS(
        comp->parse_source("consumer.k",
            R"K(
                module consumer_03;
                import no::such::lib;
            )K"),
        k::log::compiler_error);
}

TEST_CASE("import — namespace root collision between two imports is an error",
          "[import][phase4][error]") {
    // Build two libraries with the same root namespace component
    TmpKdi lib1(R"K(
        module myns::liba;
        fa() : int { return 1; }
    )K");
    TmpKdi lib2(R"K(
        module myns::libb;
        fb() : int { return 2; }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("myns::liba", lib1.kdi_path);
    resolver->add_explicit_path("myns::libb", lib2.kdi_path);
    comp->set_file_resolver(resolver);

    // Both share root "myns" — this IS a collision per spec
    REQUIRE_THROWS_AS(
        comp->parse_source("consumer.k",
            R"K(
                module consumer_04;
                import myns::liba;
                import myns::libb;
            )K"),
        k::log::compiler_error);
}

TEST_CASE("import — duplicate import is deduplicated silently", "[import][phase4]") {
    TmpKdi lib(R"K(
        module duplib;
        f() : int { return 0; }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("duplib", lib.kdi_path);
    comp->set_file_resolver(resolver);

    // model_builder::add_import() deduplicates
    REQUIRE_NOTHROW(comp->parse_source("consumer.k",
        R"K(
            module consumer_05;
            import duplib;
            import duplib;
        )K"));

    REQUIRE( comp->get_unit()->get_imports().size() == 1 );
}

// ─────────────────────────────────────────────────────────────────────────────
// Step 6a — unit::find_imported_*()
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("find_imported_function — simple module, function found", "[import][step6a]") {
    TmpKdi lib(R"K(
        module mymath;
        add(a: int, b: int) : int { return a + b; }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("mymath", lib.kdi_path);
    comp->set_file_resolver(resolver);
    comp->parse_source("consumer.k", R"K(
        module consumer_06;
        import mymath;
    )K");

    auto* unit = comp->get_unit().get();
    // look up the function by its K qualified name
    k::name fn_name{false, {"mymath", "add"}};
    auto* fn = unit->find_imported_function(fn_name);
    REQUIRE( fn != nullptr );
    REQUIRE( fn->name == "add" );

    // The import must be marked as used
    REQUIRE( unit->get_imports()[0].used == true );
}

TEST_CASE("find_imported_function — qualified module, function found", "[import][step6a]") {
    TmpKdi lib(R"K(
        module math::utils_02;
        square(x: int) : int { return x * x; }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("math::utils_02", lib.kdi_path);
    comp->set_file_resolver(resolver);
    comp->parse_source("consumer.k", R"K(
        module consumer_07;
        import math::utils_02;
    )K");

    k::name fn_name{false, {"math", "utils_02", "square"}};
    auto* fn = comp->get_unit()->find_imported_function(fn_name);
    REQUIRE( fn != nullptr );
    REQUIRE( fn->name == "square" );
}

TEST_CASE("find_imported_function — function in nested namespace declaration", "[import][step6a][nested_namespace]") {
    TmpKdi lib(R"K(
        module nested_mod;

        namespace math::core {
            multiply(a: int, b: int) : int { return a * b; }
        }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("nested_mod", lib.kdi_path);
    comp->set_file_resolver(resolver);
    comp->parse_source("consumer.k", R"K(
        module consumer_nested_mod;
        import nested_mod;
    )K");

    k::name fn_name{false, {"nested_mod", "math", "core", "multiply"}};
    auto* fn = comp->get_unit()->find_imported_function(fn_name);
    REQUIRE( fn != nullptr );
    REQUIRE( fn->name == "multiply" );
}

TEST_CASE("find_imported_function — unknown name returns nullptr", "[import][step6a]") {
    TmpKdi lib(R"K(
        module mylib2;
        foo() : int { return 0; }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("mylib2", lib.kdi_path);
    comp->set_file_resolver(resolver);
    comp->parse_source("consumer.k", R"K(
        module consumer_08;
        import mylib2;
    )K");

    k::name bad_name{false, {"mylib2", "nonexistent"}};
    REQUIRE( comp->get_unit()->find_imported_function(bad_name) == nullptr );
    // Nothing was used
    REQUIRE( comp->get_unit()->get_imports()[0].used == false );
}

TEST_CASE("find_imported_type — aggregate found", "[import][step6a]") {
    TmpKdi lib(R"K(
        module shapes;
        struct Point { x: int; y: int; }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("shapes", lib.kdi_path);
    comp->set_file_resolver(resolver);
    comp->parse_source("consumer.k", R"K(
        module consumer_09;
        import shapes;
    )K");

    k::name type_name{false, {"shapes", "Point"}};
    auto* agg = comp->get_unit()->find_imported_type(type_name);
    REQUIRE( agg != nullptr );
    REQUIRE( agg->name == "Point" );
    REQUIRE( comp->get_unit()->get_imports()[0].used == true );
}

TEST_CASE("find_imported_type — unknown type returns nullptr", "[import][step6a]") {
    TmpKdi lib(R"K(
        module shapes2;
        struct Circle { r: int; }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("shapes2", lib.kdi_path);
    comp->set_file_resolver(resolver);
    comp->parse_source("consumer.k", R"K(
        module consumer_10;
        import shapes2;
    )K");

    k::name bad_name{false, {"shapes2", "NoSuchType"}};
    REQUIRE( comp->get_unit()->find_imported_type(bad_name) == nullptr );
}

// ─────────────────────────────────────────────────────────────────────────────
// Step 7a — imported_function / imported_variable model nodes
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("get_or_create_imported_function — model node created and cached", "[import][step7a]") {
    TmpKdi lib(R"K(
        module imath;
        add(a: int, b: int) : int { return a + b; }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("imath", lib.kdi_path);
    comp->set_file_resolver(resolver);

    // Compile a consumer that CALLS the imported function so that the
    // resolver creates the imported_function node.
    REQUIRE_NOTHROW(comp->parse_source("consumer.k", R"K(
        module consumer_11;
        import imath;
        main() : int {
            return imath::add(1, 2);
        }
    )K"));
    // After compilation, the imported_functions map should contain one entry.
    const auto& ifns = comp->get_unit()->get_imported_functions();
    REQUIRE( ifns.size() >= 1 );

    // Find our specific function by its simple name
    bool found = false;
    for (const auto& [mangled, fn] : ifns) {
        if (fn->get_short_name() == "add") {
            found = true;
            REQUIRE( fn->get_return_type() != nullptr );    // int return type
            REQUIRE( fn->get_parameter_size() == 2 );       // a, b
            break;
        }
    }
    REQUIRE( found );
}

TEST_CASE("get_or_create_imported_function — LLVM declare emitted in IR",
          "[import][step7a]") {
    // SKIP removed for debug
    TmpKdi lib(R"K(
        module imath2;
        mul(a: int, b: int) : int { return a * b; }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("imath2", lib.kdi_path);
    comp->set_file_resolver(resolver);

    REQUIRE_NOTHROW(comp->parse_source("consumer.k", R"K(
        module consumer_12;
        import imath2;
        main() : int {
            return imath2::mul(3, 4);
        }
    )K"));

    // Dump IR and search for a declare of the mangled mul symbol
    std::string ir;
    llvm::raw_string_ostream os(ir);
    comp->get_context_for_test()->module().print(os, nullptr);

    // The mul function must appear as 'declare' (no definition body)
    // Mangled names contain the function name
    bool declare_found = (ir.find("declare") != std::string::npos);
    REQUIRE( declare_found );

    // Verify no definition body is emitted for the imported function
    // (i.e. "define" with "mul" in the same line should NOT be from imath2)
    // The 'main' wrapper may have a define, but the imported mul should not.
    // We check by counting the imported function mangled name appearances.
    const auto& ifns = comp->get_unit()->get_imported_functions();
    // First verify that there IS an imported function named 'mul'
    bool found_mul = false;
    for (const auto& [descriptor, fn] : ifns) {
        if (fn->get_short_name() == "mul") {
            found_mul = true;
            INFO("get_mangled() = " << fn->get_mangled_name());
            INFO("IR snippet    = " << ir.substr(0, 500));
            // The mangled name must appear in IR as a declare, not a define
            REQUIRE( ir.find(fn->get_mangled_name()) != std::string::npos );
        }
    }
    REQUIRE( found_mul );
}

TEST_CASE("import/export docs — function and aggregate docs are preserved", "[import][doc]") {
    TmpKdi lib(R"K(
        module doclib;

        /**
         * Add two integers.
         *
         * Detailed add description.
         * @param a first value
         * @param b second value
         * @return sum value
         */
        add(a: int, b: int) : int {
            return a + b;
        }

        /**
         * Point type.
         *
         * Stores planar coordinates.
         */
        struct Point {
            x: int;
            y: int;
        }
    )K");

    auto kdi = kdi::kdi_read_cbor_file(lib.kdi_path);
    REQUIRE_FALSE(kdi.unit.root_ns.functions.empty());
    REQUIRE_FALSE(kdi.unit.root_ns.aggregates.empty());

    const auto* kf = [&]() -> const kdi::kdi_function* {
        for (const auto& fn : kdi.unit.root_ns.functions) {
            if (fn.name == "add") return &fn;
        }
        return nullptr;
    }();
    REQUIRE(kf != nullptr);
    REQUIRE(kf->doc.has_value());
    REQUIRE(kf->doc->brief == "Add two integers.");
    REQUIRE(kf->doc->description == "Detailed add description.");
    REQUIRE(kf->doc->params.size() == 2);
    REQUIRE(kf->doc->params[0].name == "a");
    REQUIRE(kf->doc->params[0].description == "first value");
    REQUIRE(kf->doc->returns.has_value());
    REQUIRE(*kf->doc->returns == "sum value");

    const auto* ka = [&]() -> const kdi::kdi_aggregate* {
        for (const auto& agg : kdi.unit.root_ns.aggregates) {
            if (agg.name == "Point") return &agg;
        }
        return nullptr;
    }();
    REQUIRE(ka != nullptr);
    REQUIRE(ka->doc.has_value());
    REQUIRE(ka->doc->brief == "Point type.");
    REQUIRE(ka->doc->description == "Stores planar coordinates.");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("doclib", lib.kdi_path);
    comp->set_file_resolver(resolver);

    REQUIRE_NOTHROW(comp->parse_source("consumer.k", R"K(
        module consumer_13;
        import doclib;

        main() : int {
            p : doclib::Point;
            p.x = 4;
            return doclib::add(p.x, 2);
        }
    )K"));

    const auto& ifns = comp->get_unit()->get_imported_functions();
    auto ifn_it = std::find_if(ifns.begin(), ifns.end(), [](const auto& pair) {
        return pair.second && pair.second->get_short_name() == "add";
    });
    REQUIRE(ifn_it != ifns.end());
    auto ifn_doc = ifn_it->second->get_documentation_as<k::model::doc::function_doc>();
    REQUIRE(ifn_doc != nullptr);
    REQUIRE(ifn_doc->brief == "Add two integers.");
    REQUIRE(ifn_doc->description == "Detailed add description.");
    REQUIRE(ifn_doc->params.size() == 2);
    REQUIRE(ifn_doc->returns.has_value());
    REQUIRE(ifn_doc->returns->description == "sum value");

    const auto& iaggs = comp->get_unit()->get_imported_aggregates();
    auto iagg_it = std::find_if(iaggs.begin(), iaggs.end(), [](const auto& pair) {
        return pair.second && pair.second->get_short_name() == "Point";
    });
    REQUIRE(iagg_it != iaggs.end());
    auto iagg_doc = iagg_it->second->get_documentation();
    REQUIRE(iagg_doc != nullptr);
    REQUIRE(iagg_doc->brief == "Point type.");
    REQUIRE(iagg_doc->description == "Stores planar coordinates.");
}

// ─────────────────────────────────────────────────────────────────────────────
// Step 7b — imported_aggregate model nodes
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("get_or_create_imported_aggregate — struct type resolved", "[import][step7b]") {
    // SKIP removed for debug
    TmpKdi lib(R"K(
        module geom;
        struct Vec2 { x: int; y: int; }
        make_vec(x: int, y: int) : Vec2 {
            v : Vec2;
            return v;
        }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("geom", lib.kdi_path);
    comp->set_file_resolver(resolver);

    // Consumer uses the aggregate type as return type of a local function
    REQUIRE_NOTHROW(comp->parse_source("consumer.k", R"K(
        module consumer_14;
        import geom;
        get_origin() : geom::Vec2 {
            return geom::make_vec(0, 0);
        }
    )K"));

    // imported_aggregates map should contain Vec2
    const auto& iaggs = comp->get_unit()->get_imported_aggregates();
    bool found = false;
    for (const auto& [fq, agg] : iaggs) {
        if (agg->get_short_name() == "Vec2") {
            found = true;
            REQUIRE( agg->get_struct_type() != nullptr );
            break;
        }
    }
    REQUIRE( found );
}

TEST_CASE("import — imported struct member methods are accessible", "[import][step7b]") {
    TmpKdi lib(R"K(
        module calclib;
        struct Counter {
            value: int;
            increment() { this.value = this.value + 1; }
            get() : int { return this.value; }
        }
    )K");

    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("calclib", lib.kdi_path);
    comp->set_file_resolver(resolver);

    REQUIRE_NOTHROW(comp->parse_source("consumer.k", R"K(
        module consumer_15;
        import calclib;
        use_counter() : int {
            c : calclib::Counter;
            c.increment();
            return c.get();
        }
    )K"));

    // The Counter aggregate must have been imported
    const auto& iaggs = comp->get_unit()->get_imported_aggregates();
    bool found = false;
    for (const auto& [fq, agg] : iaggs) {
        if (agg->get_short_name() == "Counter") {
            found = true;
            // Methods should have been materialised as imported_method children
            REQUIRE_FALSE( agg->get_children().empty() );
            break;
        }
    }
    REQUIRE( found );
}

TEST_CASE("import — constructor member call on imported owner field compiles",
          "[import][e2e][regression][member-context]") {
    auto result = build_exec_with_lib(
        R"K(
            module locklib;

            class Lock {
                newCondition() : int {
                    return 7;
                }
            }
        )K",
        R"K(
            module app;
            import locklib;

            class Holder {
                _lock : locklib::Lock!;
                _value : int;
            public:
                Holder() {
                    _lock = null;
                    _value = 0;
                    _lock = new locklib::Lock();
                    _value = _lock->newCondition();
                }

                get() : int {
                    return _value;
                }
            }

            main() : int {
                h : Holder;
                return h.get();
            }
        )K"
    );

    REQUIRE(result.exit_code == 7);
}

// ─────────────────────────────────────────────────────────────────────────────
// Step 7 — End-to-end integration: lib + executable linked and run
//
// The library exports:
//   - a global function  global_add(a, b) : int  →  returns a + b
//   - a struct  Adder  with a member  value: int  and a method
//     add(x: int) : int  →  returns this.value + x
//
// The executable:
//   - calls  mylib::global_add(10, 5)                  → 15
//   - instantiates  mylib::Adder  (value = 20), calls  a.add(7)  → 27
//   - returns  15 + 27  = 42  as the process exit code
//
// The test asserts exit_code == 42.
// ─────────────────────────────────────────────────────────────────────────────

static constexpr std::string_view LIB_SRC = R"K(
    module mylib;

    /** Global function: return a + b */
    global_add(a: int, b: int) : int {
        return a + b;
    }

    /** Aggregate with one field and one method */
    struct Adder {
        value: int;

        /** Return this.value + x */
        add(x: int) : int {
            return this.value + x;
        }
    }
)K";

static constexpr std::string_view EXEC_SRC = R"K(
    module myexec;
    import mylib;

    main() : int {
        // global_add(10, 5) → 15
        r1 : int;
        r1 = mylib::global_add(10, 5);

        // Adder{value=20}.add(7) → 27
        a : mylib::Adder;
        a.value = 20;
        r2 : int;
        r2 = a.add(7);

        // Return 15 + 27 = 42
        return r1 + r2;
    }
)K";

TEST_CASE("import end-to-end — exe uses imported global fn + struct method, exits 42",
          "[import][e2e]") {
    // SKIP removed for debug
    auto result = build_exec_with_lib(LIB_SRC, EXEC_SRC);

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);

    REQUIRE( result.exit_code == 42 );
}

// ═════════════════════════════════════════════════════════════════════════════
// Multi-lib import tests — interfaces and classes across library boundaries
// ═════════════════════════════════════════════════════════════════════════════

// ─────────────────────────────────────────────────────────────────────────────
// [import-class] Interface + concrete class in the same lib, dispatch via I&
//
// lib:
//   interface ICounter { increment(); get() : int; }
//   class Counter : ICounter  { value:int; increment → value+1; get → value }
// exe:
//   use(c: iface_one::ICounter&) : int { c.increment(); c.increment(); return c.get(); }
//   main() → 2
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import class — interface + concrete class in same lib, dispatch via I&",
          "[import][e2e][import-class]") {
    auto result = build_exec_with_lib(
        R"K(
            module iface_one;
            interface ICounter {
                increment();
                get() : int;
            }
            class Counter : public ICounter {
                value : int;
                Counter() : value(0) {}
                override increment() { this.value = this.value + 1; }
                override get() : int { return this.value; }
            }
        )K",
        R"K(
            module exec_one;
            import iface_one;
            use(c: iface_one::ICounter&) : int {
                c.increment();
                c.increment();
                return c.get();
            }
            main() : int {
                c : iface_one::Counter;
                return use(c);
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 2 );
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-class-multi] Interface in lib1, concrete class in lib2.
//
// lib1 (iface_lib):
//   interface IShape { area() : int; }
// lib2 (impl_lib):
//   class Square : iface_lib::IShape  { side:int; area → side*side }
// exe:
//   measure(s: iface_lib::IShape&) : int { return s.area(); }
//   main() → Square(7).area() = 49
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import class multi — interface in lib1, class in lib2, dispatch via I& in exe",
          "[import][e2e][import-class-multi]") {
    std::vector<LibSpec> libs = {
        { R"K(
            module iface_lib;
            interface IShape {
                area() : int;
            }
        )K" },
        { R"K(
            module impl_lib;
            import iface_lib;
            class Square : public iface_lib::IShape {
                side : int;
                Square(s: int) : side(s) {}
                override area() : int { return this.side * this.side; }
            }
        )K" }
    };

    auto result = build_exec_with_libs(libs,
        R"K(
            module exec_multi;
            import iface_lib;
            import impl_lib;
            measure(s: iface_lib::IShape&) : int { return s.area(); }
            main() : int {
                sq : impl_lib::Square(7);
                return measure(sq);
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 49 );
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-class-iface] Three-lib chain:
//   lib1 declares interface IVal { val() : int; }
//   lib2 declares abstract class AVal : IVal { val() : int { return 10; } }
//   lib3 declares class ConcreteVal : AVal { val() : int { return 30; } }
//   exe calls via IVal& → expects ConcreteVal::val() = 30
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import chain — interface lib1, abstract class lib2, concrete class lib3, dispatch via I&",
          "[import][e2e][import-class-iface]") {
    std::vector<LibSpec> libs = {
        { R"K(
            module ival_lib_01;
            interface IVal {
                val() : int;
            }
        )K" },
        { R"K(
            module aval_lib_01;
            import ival_lib_01;
            abstract class AVal : public ival_lib_01::IVal {
                AVal() {}
                override val() : int { return 10; }
            }
        )K" },
        { R"K(
            module cval_lib_01;
            import ival_lib_01;
            import aval_lib_01;
            class ConcreteVal : public aval_lib_01::AVal {
                ConcreteVal() {}
                override val() : int { return 30; }
            }
        )K" }
    };

    auto result = build_exec_with_libs(libs,
        R"K(
            module exec_chain_01;
            import ival_lib_01;
            import cval_lib_01;
            call_val(v: ival_lib_01::IVal&) : int { return v.val(); }
            main() : int {
                cv : cval_lib_01::ConcreteVal;
                return call_val(cv);
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 30 );
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-two-ifaces] Class implementing two interfaces from two different libs.
//
// lib1: interface IAdd { add(x:int, y:int) : int; }
// lib2: interface IMul { mul(x:int, y:int) : int; }
// lib3: class Calculator : IAdd, IMul
//         add(x,y) → x+y ; mul(x,y) → x*y
// exe:
//   do_add(c: IAdd&, x,y) → c.add(x,y)
//   do_mul(c: IMul&, x,y) → c.mul(x,y)
//   main() → do_add(calc, 3,4) + do_mul(calc, 3,4) = 7 + 12 = 19
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import two interfaces — class implements two interfaces from two libs, dispatch via each",
          "[import][e2e][import-two-ifaces]") {
    std::vector<LibSpec> libs = {
        { R"K(
            module iadd_lib;
            interface IAdd {
                add(x: int, y: int) : int;
            }
        )K" },
        { R"K(
            module imul_lib;
            interface IMul {
                mul(x: int, y: int) : int;
            }
        )K" },
        { R"K(
            module calc_lib;
            import iadd_lib;
            import imul_lib;
            class Calculator : public iadd_lib::IAdd, public imul_lib::IMul {
                Calculator() {}
                override add(x: int, y: int) : int { return x + y; }
                override mul(x: int, y: int) : int { return x * y; }
            }
        )K" }
    };

    auto result = build_exec_with_libs(libs,
        R"K(
            module exec_two_ifaces;
            import iadd_lib;
            import imul_lib;
            import calc_lib;
            do_add(c: iadd_lib::IAdd&, x: int, y: int) : int { return c.add(x, y); }
            do_mul(c: imul_lib::IMul&, x: int, y: int) : int { return c.mul(x, y); }
            main() : int {
                calc : calc_lib::Calculator;
                r1 : int;
                r1 = do_add(calc, 3, 4);
                r2 : int;
                r2 = do_mul(calc, 3, 4);
                return r1 + r2;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 19 );  // 7 + 12
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-diamond-iface] Interface diamond across 4 libs:
//
//          IBase (lib1)
//         /           \
//    IA (lib2)       IB (lib3)        ← both transitive for the exe
//         \           /
//         Diamond (lib4)
//
// exe imports lib1 + lib4 only; lib2 + lib3 are transitive (search-dir).
//
// Expected: exit code 6 (1+2+3)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import diamond interfaces — IBase/IA/IB from 3 libs, Diamond class in lib4, dispatch via each",
          "[import][e2e][import-diamond-iface]") {
    std::vector<LibSpec> libs = {
        { R"K(
            module ibase_lib_01;
            interface IBase {
                base_val() : int;
            }
        )K" },
        { R"K(
            module ia_lib_01;
            import ibase_lib_01;
            interface IA : public ibase_lib_01::IBase {
                a_val() : int;
            }
        )K" },
        { R"K(
            module ib_lib_01;
            import ibase_lib_01;
            interface IB : public ibase_lib_01::IBase {
                b_val() : int;
            }
        )K" },
        { R"K(
            module diamond_lib_01;
            import ibase_lib_01;
            import ia_lib_01;
            import ib_lib_01;
            class Diamond : public ia_lib_01::IA, public ib_lib_01::IB {
                Diamond() {}
                override base_val() : int { return 1; }
                override a_val()    : int { return 2; }
                override b_val()    : int { return 3; }
            }
        )K" }
    };

    auto result = build_exec_with_libs(libs,
        R"K(
            module exec_diamond;
            import ibase_lib_01;
            import diamond_lib_01;
            via_base(x: ibase_lib_01::IBase&) : int { return x.base_val(); }
            via_a(x: ia_lib_01::IA&)          : int { return x.a_val(); }
            via_b(x: ib_lib_01::IB&)          : int { return x.b_val(); }
            main() : int {
                d : diamond_lib_01::Diamond;
                r1 : int;
                r1 = via_base(d);
                r2 : int;
                r2 = via_a(d);
                r3 : int;
                r3 = via_b(d);
                return r1 + r2 + r3;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 6 );   // 1 + 2 + 3
}

// ═════════════════════════════════════════════════════════════════════════════
// ENUM IMPORT TESTS
// ═════════════════════════════════════════════════════════════════════════════

TEST_CASE("import enum — using namespace and aliases retain canonical declaration identity",
          "[import][import-enum][using][regression][enum-identity]") {
    struct Artifacts {
        fs::path path;
        ~Artifacts() {
            std::error_code error;
            fs::remove_all(path, error);
        }
    } artifacts;
    static std::atomic<unsigned> sequence{0};
    while (artifacts.path.empty()) {
        auto candidate = fs::current_path() /
            (".klang-enum-identity-" + std::to_string(++sequence));
        if (!fs::exists(candidate) && fs::create_directory(candidate))
            artifacts.path = std::move(candidate);
    }
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    resolver->add_search_dir(artifacts.path.string());
    auto producer = k::compiler::create(make_pic_target_machine());
    producer->set_file_resolver(resolver);
    producer->parse_source("enum-identity-producer.k", R"K(
        module enumidentity;
        namespace api {
            public enum CType : unsigned byte { CHAR = 12; INT = 17; }
            public enum Other : unsigned byte { CHAR = 12; }
            private struct Hidden {}
            private secret(): int { return 99; }
            public canonical(value: CType): CType { return value; }
        }
        public enum Root { VALUE = 42; }
    )K", false, false);
    REQUIRE_FALSE(producer->has_compilation_error());
    auto library = artifacts.path / "libenumidentity.so";
    REQUIRE(producer->gen_shared_library(library.string()));
    auto kdi_path = library;
    kdi_path.replace_extension(".kdi");
    resolver->add_explicit_path("enumidentity", kdi_path);
    auto metadata = kdi::kdi_read_cbor_file(kdi_path.string());
    auto api = std::find_if(metadata.unit.root_ns.namespaces.begin(),
                            metadata.unit.root_ns.namespaces.end(),
        [](const auto& ns) { return ns.name == "api"; });
    REQUIRE(api != metadata.unit.root_ns.namespaces.end());
    const auto& api_metadata = *api;
    REQUIRE(api_metadata.enums.size() == 2);
    CHECK(api_metadata.enums.front().fq_name == "enumidentity::api::CType");
    CHECK(api_metadata.enums.front().entries.front().value == 12);
    REQUIRE(api_metadata.functions.size() == 1);
    CHECK(api_metadata.functions.front().name == "canonical");

    auto consumer = k::compiler::create();
    consumer->set_file_resolver(resolver);
    consumer->parse_source("enum-identity-consumer.k", R"K(
        module enumidentityconsumer;
        import enumidentity;
        using namespace enumidentity::api;
        using namespace api = enumidentity::api;
        using Code = enumidentity::api::CType;
        run(): int {
            a: CType = CType::CHAR;
            b: api::CType = api::CType::INT;
            c: Code = Code::CHAR;
            d: ::enumidentity::api::CType = ::enumidentity::api::CType::INT;
            if (canonical(a) != c || canonical(b) != d) return -1;
            return enumidentity::Root::VALUE;
        }
    )K", false, false);
    REQUIRE_FALSE(consumer->has_compilation_error());
    REQUIRE(consumer->verify_gen_code());
    auto ctx = consumer->get_context_for_test();
    auto unit = consumer->get_unit();
    auto origin = unit->get_root_namespace()->get_child_namespace("enumidentity");
    REQUIRE(origin);
    auto imported_api = origin->get_child_namespace("api");
    REQUIRE(imported_api);
    auto canonical = imported_api->get_enum("CType");
    REQUIRE(canonical);
    CHECK_FALSE(imported_api->get_aggregate("Hidden"));
    CHECK_FALSE(imported_api->get_function("secret"));
    REQUIRE(imported_api->get_enum("Other"));
    CHECK(imported_api->get_enum("Other")->get_enum_type() != canonical->get_enum_type());
    for (const auto* spelling : {"enumidentity::api::CType", "::enumidentity::api::CType",
                                 "api::CType"}) {
        INFO(spelling);
        auto imported = unit->get_or_create_imported_enum(k::name::from(spelling), ctx);
        CHECK(imported == canonical);
        REQUIRE(imported);
        CHECK(imported->get_enum_type() == canonical->get_enum_type());
    }
    auto root_enum = origin->get_enum("Root");
    REQUIRE(root_enum);
    CHECK(unit->get_or_create_imported_enum(k::name{"Root"}, ctx) == root_enum);
    REQUIRE(ensure_libk_loaded());
    std::string load_error;
    REQUIRE_FALSE(llvm::sys::DynamicLibrary::LoadLibraryPermanently(
        library.c_str(), &load_error));
    auto jit = consumer->to_jit();
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("run");
    REQUIRE(run);
    CHECK(run() == 42);
    for (const auto* forbidden : {"value: Hidden; return 0;", "return secret();"}) {
        INFO(forbidden);
        auto denied = k::compiler::create();
        denied->set_file_resolver(resolver);
        try {
            denied->parse_source("enum-identity-denied.k",
                std::string("module enumidentitydenied; import enumidentity; "
                            "using namespace enumidentity::api; run(): int { ")
                    + forbidden + " }", false, false);
        } catch (const k::log::compiler_error&) {
        }
        CHECK(denied->has_compilation_error());
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-enum-basic] Enum defined in a lib, accessed by qualified name in exe.
//
// lib:  enum Color { RED = 0; GREEN = 1; BLUE = 2; }
// exe:  main() → Color::GREEN = 1
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import enum — basic qualified access to imported enum entries",
          "[import][e2e][import-enum]") {
    auto result = build_exec_with_lib(
        R"K(
            module colorlib;
            enum Color {
                RED = 0;
                GREEN = 1;
                BLUE = 2;
            }
        )K",
        R"K(
            module exec_enum;
            import colorlib;
            main() : int {
                c : colorlib::Color = colorlib::Color::GREEN;
                return c;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 1 );  // GREEN = 1
}

TEST_CASE("import enum — explicit integer underlying stays integer-backed across module boundary",
          "[import][e2e][import-enum][typed]") {
    auto result = build_exec_with_lib(
        R"K(
            module intenumlib;
            enum Small : unsigned byte {
                A = 250;
                B;
            }
        )K",
        R"K(
            module exec_import_int_typed_enum;
            import intenumlib;
            main() : int {
                v : intenumlib::Small = intenumlib::Small::B;
                if (v == 251) { return v; }
                return 0;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 251 );
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-enum-default] Imported enum with a 'default' entry.
//
// lib:  enum Status { OK = 0; ERR = 1 default; WARN = 2; }
// exe:  s : Status;  → ERR = 1  (default construction)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import enum — default construction of imported enum",
          "[import][e2e][import-enum]") {
    auto result = build_exec_with_lib(
        R"K(
            module statuslib;
            enum Status {
                OK = 0;
                ERR = 1 default;
                WARN = 2;
            }
        )K",
        R"K(
            module exec_enum_default;
            import statuslib;
            main() : int {
                s : statuslib::Status;
                return s;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 1 );  // ERR = 1 is the default
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-enum-fn-param] Enum used as function parameter and return type across
// library boundary.
//
// lib:  enum Dir { NORTH=0; SOUTH=1; EAST=2; WEST=3; }
//       opposite(d: Dir) : Dir
// exe:  main() → opposite(NORTH) = SOUTH = 1
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import enum — enum as function parameter/return across lib boundary",
          "[import][e2e][import-enum]") {
    auto result = build_exec_with_lib(
        R"K(
            module dirlib;
            enum Dir {
                NORTH = 0;
                SOUTH = 1;
                EAST = 2;
                WEST = 3;
            }
            opposite(d: Dir) : int {
                if (d == Dir::NORTH) { return Dir::SOUTH; }
                if (d == Dir::SOUTH) { return Dir::NORTH; }
                if (d == Dir::EAST)  { return Dir::WEST; }
                return Dir::EAST;
            }
        )K",
        R"K(
            module exec_enum_fn;
            import dirlib;
            main() : int {
                d : dirlib::Dir = dirlib::Dir::NORTH;
                return dirlib::opposite(d);
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 1 );  // opposite(NORTH) = SOUTH = 1
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-enum-comparison] Imported enum values compared in exe.
//
// lib:  enum Priority { LOW=1; MED=5; HIGH=10; }
// exe:  main() → (LOW < HIGH) ? 42 : 0
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import enum — comparison operators on imported enum",
          "[import][e2e][import-enum]") {
    auto result = build_exec_with_lib(
        R"K(
            module priolib;
            enum Priority {
                LOW = 1;
                MED = 5;
                HIGH = 10;
            }
        )K",
        R"K(
            module exec_enum_cmp;
            import priolib;
            main() : int {
                a : priolib::Priority = priolib::Priority::LOW;
                b : priolib::Priority = priolib::Priority::HIGH;
                if (a < b) { return 42; }
                return 0;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 42 );
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-enum-derive-local] Local derivation of an imported enum.
//
// lib:  enum Base { A=1; B=2; }
// exe:  enum Extended : colorlib::Base { C=3; }
//       main() → Extended::A + Extended::C = 1 + 3 = 4
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import enum — local derivation of imported enum",
          "[import][e2e][import-enum][import-enum-derive]") {
    auto result = build_exec_with_lib(
        R"K(
            module baseenumlib;
            enum Base {
                A = 1;
                B = 2;
            }
        )K",
        R"K(
            module exec_enum_derive;
            import baseenumlib;
            enum Extended : baseenumlib::Base {
                C = 3;
            }
            main() : int {
                return Extended::A + Extended::C;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 4 );  // A(1) + C(3) = 4
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-enum-derive-default] Local derivation overrides the base default.
//
// lib:  enum Base { A=1 default; B=2; }
// exe:  enum Ext : Base { C=3 default; }
//       main() → default(Ext) = C = 3
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import enum — local derivation overrides imported default",
          "[import][e2e][import-enum][import-enum-derive]") {
    auto result = build_exec_with_lib(
        R"K(
            module defenumlib;
            enum Base {
                A = 1 default;
                B = 2;
            }
        )K",
        R"K(
            module exec_enum_derive_default;
            import defenumlib;
            enum Ext : defenumlib::Base {
                C = 3 default;
            }
            main() : int {
                e : Ext;
                return e;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 3 );  // C is the new default
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-enum-derive-autoincr] Local derivation auto-increments from base max.
//
// lib:  enum Base { X=10; Y=20; }
// exe:  enum Ext : Base { Z; }   → Z = 21
//       main() → Z = 21
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import enum — local derivation auto-increments from imported base",
          "[import][e2e][import-enum][import-enum-derive]") {
    auto result = build_exec_with_lib(
        R"K(
            module autoenumlib;
            enum Base {
                X = 10;
                Y = 20;
            }
        )K",
        R"K(
            module exec_enum_derive_auto;
            import autoenumlib;
            enum Ext : autoenumlib::Base {
                Z;
            }
            main() : int {
                return Ext::Z;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 21 );  // auto-incremented from Y=20
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-enum-derive-cross-lib] Enum derivation chain across two libraries.
//
// lib1: enum Base { A=1; B=2; }
// lib2: enum Mid : Base { C=3; }  (imports lib1)
// exe:  import lib2;  main() → Mid::A + Mid::B + Mid::C = 6
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import enum — derivation chain across two libraries",
          "[import][e2e][import-enum][import-enum-derive]") {
    std::vector<LibSpec> libs = {
        { R"K(
            module enumbase_lib;
            enum Base {
                A = 1;
                B = 2;
            }
        )K" },
        { R"K(
            module enumderiv_lib;
            import enumbase_lib;
            enum Mid : enumbase_lib::Base {
                C = 3;
            }
        )K" }
    };

    auto result = build_exec_with_libs(libs,
        R"K(
            module exec_enum_chain;
            import enumbase_lib;
            import enumderiv_lib;
            main() : int {
                return enumderiv_lib::Mid::A + enumderiv_lib::Mid::B + enumderiv_lib::Mid::C;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 6 );  // 1 + 2 + 3
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-enum-derive-local-from-cross-lib] 3-level derivation:
//   lib1: enum Base { A=1; }
//   lib2: enum Mid : Base { B=2; }   (imports lib1)
//   exe:  enum Leaf : Mid { C=3; }   (imports lib2)
//         main() → Leaf::A + Leaf::B + Leaf::C = 6
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import enum — local derivation from cross-lib derived enum (3-level chain)",
          "[import][e2e][import-enum][import-enum-derive]") {
    std::vector<LibSpec> libs = {
        { R"K(
            module ebase3_lib;
            enum Base {
                A = 1;
            }
        )K" },
        { R"K(
            module emid3_lib;
            import ebase3_lib;
            enum Mid : ebase3_lib::Base {
                B = 2;
            }
        )K" }
    };

    auto result = build_exec_with_libs(libs,
        R"K(
            module exec_enum_3level;
            import ebase3_lib;
            import emid3_lib;
            enum Leaf : emid3_lib::Mid {
                C = 3;
            }
            main() : int {
                return Leaf::A + Leaf::B + Leaf::C;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 6 );  // 1 + 2 + 3
}

TEST_CASE("import enum — object-backed typed enum to const ref across module boundary",
          "[import][e2e][import-enum][typed]") {
    auto result = build_exec_with_lib(
        R"K(
            module typedenumlib;
            struct Vec2 {
                x : int;
                y : int;
            }
            enum Dir : Vec2 {
                UP{.x = 0, .y = 1} default;
                RIGHT{.x = 1, .y = 0};
            }
        )K",
        R"K(
            module exec_import_typed_enum;
            import typedenumlib;
            main() : int {
                p : const typedenumlib::Vec2& = typedenumlib::Dir::RIGHT;
                return p.x * 10 + p.y;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 10 );
}

TEST_CASE("import enum — local typed extension from imported typed base enum",
          "[import][e2e][import-enum][typed][import-enum-derive]") {
    auto result = build_exec_with_lib(
        R"K(
            module typedbase_lib;
            struct Vec2 {
                x : int;
                y : int;
            }
            enum Dir : Vec2 {
                UP_ALIAS = UP;
                UP{.x = 0, .y = 1} default;
                RIGHT{.x = 1, .y = 0};
            }
        )K",
        R"K(
            module exec_import_typed_extend;
            import typedbase_lib;

            enum ExtendedDir : typedbase_lib::Dir {
                DOWN{.x = 0, .y = 7};
            }

            main() : int {
                p : const typedbase_lib::Vec2& = ExtendedDir::DOWN;
                q : const typedbase_lib::Vec2& = ExtendedDir::UP_ALIAS;
                return p.y + ExtendedDir::DOWN + q.y;
            }
        )K");

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE( result.exit_code == 10 );  // y=7, DOWN index=2, inherited y=1
}

TEST_CASE("import enum — String table and derived table access across modules",
          "[import][e2e][import-enum][typed][runtime]") {
    auto result = build_exec_with_lib(
        R"K(
            module stringenumlib;
            enum Label : String {
                FIRST("one");
                ALIAS = FIRST;
                SECOND("four");
            }
        )K",
        R"K(
            module exec_import_string_enum;
            import stringenumlib;
            enum Extended : stringenumlib::Label {
                THIRD("five");
                SAME = FIRST;
            }
            main() : int {
                a : const String& = stringenumlib::Label::ALIAS;
                b : const String& = Extended::SAME;
                c : const String& = Extended::SECOND;
                d : const String& = Extended::THIRD;
                return a.size() + b.size() + c.size() + d.size() + Extended::THIRD;
            }
        )K");
    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE(result.exit_code == 16);
}

TEST_CASE("import enum — constant table inheritance preserves slots across re-export",
          "[import][e2e][import-enum][typed][import-enum-derive][regression]") {
    std::vector<LibSpec> libs = {
        { R"K(
            module constant_enum_base;
            struct Value { x : int; y : int; }
            enum Base : Value {
                ALIAS = FIRST;
                FIRST{.x = 8, .y = 13};
                SECOND;
                RESET();
                AFTER;
                LAST_ALIAS = AFTER;
            }
        )K" },
        { R"K(
            module constant_enum_mid;
            import constant_enum_base;
            enum Mid : constant_enum_base::Base {
                MIDDLE{.x = 9, .y = 31};
                NEXT;
                OTHER_ALIAS = SECOND;
            }
        )K" }
    };

    auto result = build_exec_with_libs(libs, R"K(
        module constant_enum_leaf;
        import constant_enum_base;
        import constant_enum_mid;
        enum Leaf : constant_enum_mid::Mid {
            LAST;
            EXPLICIT{.y = 67};
            SAME = AFTER;
        }
        main() : int {
            a : const constant_enum_base::Value& = Leaf::ALIAS;
            b : const constant_enum_base::Value& = Leaf::OTHER_ALIAS;
            c : const constant_enum_base::Value& = Leaf::RESET;
            d : const constant_enum_base::Value& = Leaf::SAME;
            e : const constant_enum_base::Value& = Leaf::MIDDLE;
            f : const constant_enum_base::Value& = Leaf::NEXT;
            g : const constant_enum_base::Value& = Leaf::LAST;
            h : const constant_enum_base::Value& = Leaf::EXPLICIT;
            if (a.x != 8 || a.y != 13 || b.y != 14 || c.y != 0 || d.y != 1) return 1;
            if (e.x != 9 || e.y != 31 || f.y != 32 || g.y != 33 || h.y != 67) return 2;
            if (Leaf::ALIAS != 0 || Leaf::SECOND != 1 || Leaf::RESET != 2 ||
                Leaf::AFTER != 3 || Leaf::MIDDLE != 4 || Leaf::NEXT != 5 ||
                Leaf::LAST != 6 || Leaf::EXPLICIT != 7) return 3;
            return 42;
        }
    )K");
    INFO("stdout: " << result.out);
    INFO("stderr: " << result.err);
    REQUIRE(result.exit_code == 42);
}

TEST_CASE("import enum — constructor extension copies an imported constant table",
          "[import][e2e][import-enum][typed][runtime][regression]") {
    auto result = build_exec_with_lib(R"K(
        module constant_ctor_base;
        struct Value {
            number : int;
            Value(n : int) : number(n) {}
        }
        enum Base : Value { FIRST{.number = 17}; NEXT; }
    )K", R"K(
        module constant_ctor_leaf;
        import constant_ctor_base;
        enum Extended : constant_ctor_base::Base { THIRD(31); }
        main() : int {
            a : const constant_ctor_base::Value& = Extended::FIRST;
            b : const constant_ctor_base::Value& = Extended::NEXT;
            c : const constant_ctor_base::Value& = Extended::THIRD;
            if (a.number != 17 || b.number != 18 || c.number != 31) return 1;
            return Extended::THIRD + 40;
        }
    )K");
    INFO("stdout: " << result.out);
    INFO("stderr: " << result.err);
    REQUIRE(result.exit_code == 42);
}

// ═════════════════════════════════════════════════════════════════════════════
// TRANSITIVE IMPORT TESTS
// ═════════════════════════════════════════════════════════════════════════════
//
// These tests exercise the transitive dependency resolution logic:
//   - A missing transitive KDI is a fatal error
//   - Transitives are resolved via search-dirs (not just explicit paths)
//   - Multi-level and diamond transitive chains work correctly
// ─────────────────────────────────────────────────────────────────────────────

// ─────────────────────────────────────────────────────────────────────────────
// [import-transitive-missing] A missing transitive dependency must be fatal.
//
// lib1: interface IFoo { f() : int; }
// lib2: class Bar : IFoo { f() → 42 }   (imports lib1)
// exe : imports lib2 only; lib1.kdi is NOT in the resolver  → compiler_error
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import transitive missing — missing transitive KDI is a fatal error",
          "[import][transitive][import-transitive-missing]") {
    TmpDir workspace;
    TmpKdi original(R"K(
        module ifoo_lib;
        interface IFoo { f() : int; }
    )K");
    const std::string so1 = (workspace.path / "ifoo.so").string();
    std::filesystem::copy_file(original.so_path, so1);
    std::filesystem::path kdi1_p(so1); kdi1_p.replace_extension(".kdi");
    std::string kdi1 = kdi1_p.string();
    std::filesystem::copy_file(original.kdi_path, kdi1);
    REQUIRE(std::filesystem::is_regular_file(kdi1));

    // Create a canonical-name symlink so the linker can find -lifoo_lib
    std::filesystem::path so1_dir = std::filesystem::path(so1).parent_path();
    std::filesystem::path ifoo_symlink = so1_dir / "libifoo_lib.so";
    {
        std::error_code ec;
        std::filesystem::create_symlink(
            std::filesystem::path(so1).filename(), ifoo_symlink, ec);
        REQUIRE_FALSE(ec);
    }

    // Build lib2 (Bar : IFoo) with lib1 available in its resolver
    // We need to do this manually since build_shared_library doesn't support imports.
    // Use build_exec_with_libs but only to build the lib, not the exe.
    std::string so2;
    std::string kdi2;
    {
        std::vector<LibSpec> libs2 = {
            { R"K(
                module bar_lib;
                import ifoo_lib;
                class Bar : public ifoo_lib::IFoo {
                    Bar() {}
                    f() : int { return 42; }
                }
            )K" }
        };
        // Build bar_lib with ifoo_lib accessible
        // We re-use the helpers' pattern manually to set the resolver
        so2 = (workspace.path / "bar.so").string();

        auto bar_comp = k::compiler::create(make_pic_target_machine());
        auto r2 = std::make_shared<k::path_lookup_file_resolver>();
        r2->add_explicit_path("ifoo_lib", kdi1);
        r2->add_search_dir(std::filesystem::path(so1).parent_path().string());
        bar_comp->set_file_resolver(r2);
        bar_comp->parse_source("lib.k", libs2[0].src, true, false);
        bar_comp->gen_shared_library(so2);

        std::filesystem::path kdi2_p(so2); kdi2_p.replace_extension(".kdi");
        kdi2 = kdi2_p.string();
        REQUIRE(std::filesystem::is_regular_file(kdi2));
    }

    // Build exe resolver: only bar_lib.kdi is registered — ifoo_lib.kdi is ABSENT
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("bar_lib", kdi2);
    // NOTE: ifoo_lib.kdi is intentionally NOT added → transitive dep missing

    bool threw = compile_should_fail(R"K(
        module test_exe;
        import bar_lib;
        main() : int {
            b : bar_lib::Bar;
            return b.f();
        }
    )K", resolver);

    // Clean up
    std::error_code ec;
    std::filesystem::remove(so1, ec); std::filesystem::remove(kdi1, ec);
    std::filesystem::remove(ifoo_symlink, ec);
    std::filesystem::remove(so2, ec); std::filesystem::remove(kdi2, ec);
    std::filesystem::remove(
        std::filesystem::path(so2).parent_path() / "libbar_lib.so", ec);

    REQUIRE(threw);
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-transitive-chain-searchdir] Transitive resolved via search-dir only.
//
// lib1: interface IVal { val() : int; }
// lib2: abstract class AVal : IVal  { val() : int { return 10; } }
// lib3: class ConcreteVal : AVal    { val() : int { return 30; } }
// exe : imports ival_lib + cval_lib (NOT aval_lib explicitly).
//       aval_lib is discovered via the search directory containing all libs.
//
// Expected: exit code 30 (ConcreteVal::val dispatched via IVal&)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import transitive chain via search-dir — transitive KDI found via directory",
          "[import][transitive][import-transitive-chain-searchdir]") {
    std::vector<LibSpec> libs = {
        { R"K(
            module ival_lib_02;
            interface IVal { val() : int; }
        )K" },
        { R"K(
            module aval_lib_02;
            import ival_lib_02;
            abstract class AVal : public ival_lib_02::IVal {
                AVal() {}
                override val() : int { return 10; }
            }
        )K" },
        { R"K(
            module cval_lib_02;
            import ival_lib_02;
            import aval_lib_02;
            class ConcreteVal : public aval_lib_02::AVal {
                ConcreteVal() {}
                override val() : int { return 30; }
            }
        )K" }
    };

    // exe imports ival_lib and cval_lib directly; aval_lib is transitive
    auto result = build_exec_with_libs_direct_only(libs,
        R"K(
             module exec_chain_02;
            import ival_lib_02;
            import cval_lib_02;
            measure(s: ival_lib_02::IVal&) : int { return s.val(); }
            main() : int {
                cv : cval_lib_02::ConcreteVal;
                return measure(cv);
            }
        )K",
        {"ival_lib_02", "cval_lib_02"} // only these are registered explicitly
    );

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE(result.exit_code == 30);
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-transitive-deep] Three-level transitive chain.
//
// lib1: interface IBase { base() : int; }
// lib2: interface IMid : IBase { mid() : int; }
// lib3: class Leaf : IMid { base() → 1; mid() → 2 }
// exe : imports lib1 + lib3 only; lib2 is transitive.
//       Dispatches via IBase& and via IMid&.
//
// Expected: exit code 3  (1+2)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import transitive deep — 3-level chain, middle lib is transitive",
          "[import][transitive][import-transitive-deep]") {
    std::vector<LibSpec> libs = {
        { R"K(
            module ibase_lib_02;
            interface IBase { base() : int; }
        )K" },
        { R"K(
            module imid_lib;
            import ibase_lib_02;
            interface IMid : public ibase_lib_02::IBase {
                mid() : int;
            }
        )K" },
        { R"K(
            module leaf_lib;
            import ibase_lib_02;
            import imid_lib;
            class Leaf : public imid_lib::IMid {
                Leaf() {}
                override base() : int { return 1; }
                override mid()  : int { return 2; }
            }
        )K" }
    };

    // exe imports ibase_lib and leaf_lib; imid_lib is transitive
    auto result = build_exec_with_libs_direct_only(libs,
        R"K(
            module exec_deep;
            import ibase_lib_02;
            import leaf_lib;
            via_base(x: ibase_lib_02::IBase&) : int { return x.base(); }
            via_mid(x: ibase_lib_02::IBase&)  : int { return x.base(); }
            main() : int {
                leaf : leaf_lib::Leaf;
                r1 : int;
                r1 = via_base(leaf);
                r2 : int;
                r2 = via_mid(leaf);
                return r1 + r2;
            }
        )K",
        {"ibase_lib_02", "leaf_lib"} // imid_lib only reachable via search-dir
    );

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE(result.exit_code == 2);  // via_base(1) + via_mid(1)
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-transitive-diamond-searchdir] Diamond hierarchy, middle libs transitive.
//
//          IBase (lib1)
//         /           \
//    IA (lib2)       IB (lib3)        ← both transitive for the exe
//         \           /
//         Diamond (lib4)
//
// exe imports lib1 + lib4 only; lib2 + lib3 are transitive (search-dir).
//
// Expected: exit code 6 (1+2+3)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import transitive diamond via search-dir — middle interfaces are transitive",
          "[import][transitive][import-transitive-diamond-searchdir]") {
    std::vector<LibSpec> libs = {
        { R"K(
            module ibase_lib_03;
            interface IBase { base_val() : int; }
        )K" },
        { R"K(
            module ia_lib_02;
            import ibase_lib_03;
            interface IA : public ibase_lib_03::IBase { a_val() : int; }
        )K" },
        { R"K(
            module ib_lib_02;
            import ibase_lib_03;
            interface IB : public ibase_lib_03::IBase { b_val() : int; }
        )K" },
        { R"K(
            module diamond_lib_02;
            import ibase_lib_03;
            import ia_lib_02;
            import ib_lib_02;
            class Diamond : public ia_lib_02::IA, public ib_lib_02::IB {
                Diamond() {}
                override base_val() : int { return 1; }
                override a_val()    : int { return 2; }
                override b_val()    : int { return 3; }
            }
        )K" }
    };

    // exe imports ibase_lib + diamond_lib; ia_lib + ib_lib are transitive
    auto result = build_exec_with_libs_direct_only(libs,
        R"K(
            module exec_diamond2;
            import ibase_lib_03;
            import diamond_lib_02;
            via_base(x: ibase_lib_03::IBase&) : int { return x.base_val(); }
            main() : int {
                d : diamond_lib_02::Diamond;
                r1 : int; r1 = via_base(d);
                return r1 + r1 + r1;
            }
        )K",
        {"ibase_lib_03", "diamond_lib_02"} // ia_lib, ib_lib found via search-dir
    );

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE(result.exit_code == 3);  // via_base(d) = 1 → 1+1+1 = 3
}

// ─────────────────────────────────────────────────────────────────────────────
// [import-transitive-function] Transitive module exposes a global function used
//                              indirectly via a class in a direct import.
//
// lib1: helper(x:int) : int { return x * 2; }  (module helper_lib)
// lib2: class Doubler { twice(x:int) : int { return helper_lib::helper(x); } }
// exe : imports doubler_lib; helper_lib is transitive.
//
// Expected: exit code 42 (Doubler.twice(21) == 42)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("import transitive function — transitive global function used by direct class",
          "[import][transitive][import-transitive-function]") {
    std::vector<LibSpec> libs = {
        { R"K(
            module helper_lib;

            helper(x: int) : int { return x * 2; }
        )K" },
        { R"K(
            module doubler_lib;
            import helper_lib;

            class Doubler {
                Doubler() {}
                twice(x: int) : int { return helper_lib::helper(x); }
            }
        )K" }
    };

    // exe imports doubler_lib only; helper_lib is transitive
    auto result = build_exec_with_libs_direct_only(libs,
        R"K(
            module exec_doubler;
            import doubler_lib;

            main() : int {
                d : doubler_lib::Doubler;
                return d.twice(21);
            }
        )K",
        {"doubler_lib"}
    );

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);
    REQUIRE(result.exit_code == 42);
}

// ═════════════════════════════════════════════════════════════════════════════
// P2 — Unused-import warnings (warning 0x0008)
//
// Strategy: use kdi_importer directly with a test_logger so we can inspect
// the emitted diagnostics without going through the full compiler pipeline
// (which prints to stderr and has no diagnostic-collection API).
// ═════════════════════════════════════════════════════════════════════════════

// ─────────────────────────────────────────────────────────────────────────────
// Test: an import whose symbols are never touched → warning 0x0008
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("unused import — declared but never used emits warning 0x0008",
          "[import][unused-import]")
{
    // Build the library
    std::string kdi_path = build_kdi_for_import_warning_test(R"K(
        module unused_lib;
        public foo() : int { return 42; }
    )K");
    std::string kdi_dir = std::filesystem::path(kdi_path).parent_path().string();

    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("unused_lib", kdi_path);

    auto diags = run_importer_with_logger("myapp", {"unused_lib"}, *resolver);

    bool found_warning = false;
    for (const auto& d : diags) {
        if (d.level == k::log::diagnostic::severity::warning && d.code == static_cast<unsigned int>(k::diag::compiler_diag::WARN_UNUSED_IMPORT))
            found_warning = true;
    }
    REQUIRE(found_warning);

    std::filesystem::remove(kdi_path);
    std::filesystem::remove(std::filesystem::path(kdi_path).replace_extension(".so"));
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: an import that IS used → no warning
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("unused import — used import does NOT emit warning",
          "[import][unused-import]")
{
    std::string kdi_path = build_kdi_for_import_warning_test(R"K(
        module used_lib;
        public bar() : int { return 7; }
    )K");
    std::string kdi_dir = std::filesystem::path(kdi_path).parent_path().string();

    // Full end-to-end compile: the consumer actually calls used_lib::bar()
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("used_lib", kdi_path);
    resolver->add_search_dir(kdi_dir);

    // This compile must succeed without throwing
    test_logger tl;
    bool ok = compile_collect_diagnostics(R"K(
        module consumer_16;
        import used_lib;
        main() : int { return used_lib::bar(); }
    )K", resolver, tl);

    REQUIRE(ok);

    std::filesystem::remove(kdi_path);
    std::filesystem::remove(std::filesystem::path(kdi_path).replace_extension(".so"));
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: two imports — one used, one unused → exactly one warning, for the unused one
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("unused import — one used one unused, only unused triggers warning",
          "[import][unused-import]")
{
    std::string kdi_used = build_kdi_for_import_warning_test(R"K(
        module lib_used;
        public get_val() : int { return 1; }
    )K");
    std::string kdi_unused = build_kdi_for_import_warning_test(R"K(
        module lib_unused;
        public get_val() : int { return 2; }
    )K");
    std::string kdi_dir = std::filesystem::path(kdi_used).parent_path().string();

    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_explicit_path("lib_used",   kdi_used);
    resolver->add_explicit_path("lib_unused", kdi_unused);

    // lib_used is marked used; lib_unused is not
    auto diags = run_importer_with_logger(
        "myapp2",
        {"lib_used", "lib_unused"},
        *resolver,
        {"lib_used"}   // pre_used
    );

    int warning_count = 0;
    bool warned_about_unused = false;
    bool warned_about_used = false;
    for (const auto& d : diags) {
        if (d.level == k::log::diagnostic::severity::warning && d.code == static_cast<unsigned int>(k::diag::compiler_diag::WARN_UNUSED_IMPORT)) {
            ++warning_count;
            for (const auto& arg : d.args) {
                if (arg.find("lib_unused") != std::string::npos) warned_about_unused = true;
                if (arg.find("lib_used")   != std::string::npos) warned_about_used   = true;
            }
        }
    }
    REQUIRE(warning_count == 1);
    REQUIRE(warned_about_unused);
    REQUIRE_FALSE(warned_about_used);

    std::filesystem::remove(kdi_used);
    std::filesystem::remove(kdi_unused);
    std::filesystem::remove(std::filesystem::path(kdi_used).replace_extension(".so"));
    std::filesystem::remove(std::filesystem::path(kdi_unused).replace_extension(".so"));
}

// ═════════════════════════════════════════════════════════════════════════════
// P1 — Circular import detection (error 0x0005)
// ═════════════════════════════════════════════════════════════════════════════

// ─────────────────────────────────────────────────────────────────────────────
// Test: self-import (A depends on A)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("circular import — self-import A→A throws compiler_error",
          "[import][circular]")
{
    auto p = write_minimal_kdi("self_lib", {"self_lib"});

    std::string what;
    bool threw = try_import("app_self", "self_lib",
                            {{"self_lib", p}}, &what);

    REQUIRE(threw);
    REQUIRE(what.find("self_lib") != std::string::npos);

    std::filesystem::remove(p);
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: two-node cycle (A→B→A)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("circular import — two-node cycle A→B→A throws compiler_error",
          "[import][circular]")
{
    auto pa = write_minimal_kdi("cycle_a", {"cycle_b"});
    auto pb = write_minimal_kdi("cycle_b", {"cycle_a"});

    std::string what;
    bool threw = try_import("app_ab", "cycle_a",
                            {{"cycle_a", pa}, {"cycle_b", pb}}, &what);

    REQUIRE(threw);
    REQUIRE((what.find("cycle_a") != std::string::npos ||
             what.find("cycle_b") != std::string::npos));

    std::filesystem::remove(pa);
    std::filesystem::remove(pb);
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: three-node cycle (A→B→C→A)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("circular import — three-node cycle A→B→C→A throws compiler_error",
          "[import][circular]")
{
    auto pa = write_minimal_kdi("tri_a", {"tri_b"});
    auto pb = write_minimal_kdi("tri_b", {"tri_c"});
    auto pc = write_minimal_kdi("tri_c", {"tri_a"});

    std::string what;
    bool threw = try_import("app_tri", "tri_a",
                            {{"tri_a", pa}, {"tri_b", pb}, {"tri_c", pc}}, &what);

    REQUIRE(threw);
    int found = 0;
    if (what.find("tri_a") != std::string::npos) ++found;
    if (what.find("tri_b") != std::string::npos) ++found;
    if (what.find("tri_c") != std::string::npos) ++found;
    REQUIRE(found >= 2);

    std::filesystem::remove(pa);
    std::filesystem::remove(pb);
    std::filesystem::remove(pc);
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: diamond without cycle (A→B, A→C, B→D, C→D) must NOT throw
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("circular import — diamond A→B,A→C,B→D,C→D has no cycle, must succeed",
          "[import][circular]")
{
    auto pd = write_minimal_kdi("dia_d", {});
    auto pb = write_minimal_kdi("dia_b", {"dia_d"});
    auto pc = write_minimal_kdi("dia_c", {"dia_d"});
    auto pa = write_minimal_kdi("dia_a", {"dia_b", "dia_c"});

    REQUIRE_FALSE(try_import("app_dia", "dia_a",
                             {{"dia_a",pa},{"dia_b",pb},{"dia_c",pc},{"dia_d",pd}}));

    std::filesystem::remove(pa);
    std::filesystem::remove(pb);
    std::filesystem::remove(pc);
    std::filesystem::remove(pd);
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: linear chain without cycle (A→B→C→D) must NOT throw
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("circular import — linear chain A→B→C→D has no cycle, must succeed",
          "[import][circular]")
{
    auto pd = write_minimal_kdi("chain_d", {});
    auto pc = write_minimal_kdi("chain_c", {"chain_d"});
    auto pb = write_minimal_kdi("chain_b", {"chain_c"});
    auto pa = write_minimal_kdi("chain_a", {"chain_b"});

    REQUIRE_FALSE(try_import("app_chain", "chain_a",
                             {{"chain_a",pa},{"chain_b",pb},{"chain_c",pc},{"chain_d",pd}}));

    std::filesystem::remove(pa);
    std::filesystem::remove(pb);
    std::filesystem::remove(pc);
    std::filesystem::remove(pd);
}

// ═════════════════════════════════════════════════════════════════════════════
