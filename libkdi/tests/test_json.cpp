/*
 * K Language compiler — libkdi tests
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

#include <catch2/catch_all.hpp>
#include "kdi.hpp"
#include "kdi_json.hpp"
#include <nlohmann/json.hpp>

#include <filesystem>
#include <sstream>

using namespace kdi;

// ─────────────────────────────────────────────────────────────────────────────
// Helpers
// ─────────────────────────────────────────────────────────────────────────────

/** Round-trip a kdi_file through JSON (write → parse → compare header). */
static kdi_file json_round_trip(const kdi_file& original) {
    std::ostringstream oss;
    kdi_write_json(original, oss);
    std::istringstream iss(oss.str());
    return kdi_read_json(iss);
}

static kdi_file make_minimal_file() {
    kdi_file f;
    f.header.module_name = "test::json";
    f.header.lib_base    = "test.json";
    f.header.lib_path    = "/tmp/libtest.json.so";
    f.header.compiler_ver = "klangc-test";
    f.unit.name = "test::json";
    return f;
}

TEST_CASE("JSON preserves native callable and CString metadata", "[json][ffi]") {
    auto file = make_minimal_file();
    kdi_param param;
    param.name = "text";
    param.type = kdi_type::make_int(8);
    param.is_ffi_cstring = true;
    kdi_function fn;
    fn.name = "alias";
    fn.fq_name = "test::json::alias";
    fn.mangled_name = "native_symbol";
    fn.is_extern = true;
    fn.params.push_back(param);
    file.unit.root_ns.functions.push_back(fn);
    kdi_method method;
    method.name = "method";
    method.fq_name = "test::json::Box::method";
    method.mangled_name = "native_method";
    method.is_static = true;
    method.is_extern = true;
    method.params.push_back(param);
    kdi_aggregate aggregate;
    aggregate.name = "Box";
    aggregate.fq_name = "test::json::Box";
    aggregate.methods.push_back(method);
    file.unit.root_ns.aggregates.push_back(aggregate);
    kdi_template_def generic;
    generic.name = "Generic";
    generic.aggregate_signature = std::make_shared<kdi_aggregate>(aggregate);
    generic.function_signature = std::make_shared<kdi_function>(fn);
    file.unit.root_ns.template_defs.push_back(generic);

    std::ostringstream out;
    kdi_write_json(file, out);
    auto payload = nlohmann::json::parse(out.str());
    std::istringstream input(payload.dump());
    auto restored = kdi_read_json(input);
    const auto& result_fn = restored.unit.root_ns.functions.at(0);
    const auto& result_method = restored.unit.root_ns.aggregates.at(0).methods.at(0);
    CHECK(result_fn.is_extern);
    CHECK(result_fn.mangled_name == "native_symbol");
    CHECK(result_fn.params.at(0).is_ffi_cstring);
    CHECK(result_method.is_extern);
    CHECK(result_method.mangled_name == "native_method");
    CHECK(result_method.params.at(0).is_ffi_cstring);
    const auto& result_generic = restored.unit.root_ns.template_defs.at(0);
    REQUIRE(result_generic.function_signature);
    REQUIRE(result_generic.aggregate_signature);
    CHECK(result_generic.function_signature->is_extern);
    CHECK(result_generic.aggregate_signature->methods.at(0).is_extern);
    CHECK(result_generic.aggregate_signature->methods.at(0).params.at(0).is_ffi_cstring);

    auto& json_fn = payload["unit"]["root_ns"]["functions"][0];
    auto& json_method = payload["unit"]["root_ns"]["aggregates"][0]["methods"][0];
    json_fn.erase("is_extern");
    json_fn["params"][0].erase("is_ffi_cstring");
    json_method.erase("is_extern");
    json_method["params"][0].erase("is_ffi_cstring");
    std::istringstream legacy(payload.dump());
    auto old = kdi_read_json(legacy);
    CHECK_FALSE(old.unit.root_ns.functions[0].is_extern);
    CHECK_FALSE(old.unit.root_ns.functions[0].params[0].is_ffi_cstring);
    CHECK_FALSE(old.unit.root_ns.aggregates[0].methods[0].is_extern);
    CHECK_FALSE(old.unit.root_ns.aggregates[0].methods[0].params[0].is_ffi_cstring);

    for (bool member : {false, true}) {
        for (bool parameter : {false, true}) {
            for (const auto& invalid : {nlohmann::json(nullptr), nlohmann::json("true"),
                                        nlohmann::json(1)}) {
                auto bad = payload;
                auto& callable = member ? bad["unit"]["root_ns"]["aggregates"][0]["methods"][0]
                                        : bad["unit"]["root_ns"]["functions"][0];
                if (parameter) callable["params"][0]["is_ffi_cstring"] = invalid;
                else callable["is_extern"] = invalid;
                std::istringstream malformed(bad.dump());
                CHECK_THROWS(kdi_read_json(malformed));
            }
        }
    }
}

TEST_CASE("JSON preserves constructor exception contract presence", "[json][constructor][throws]") {
    auto file = make_minimal_file();
    kdi_aggregate agg;
    agg.name = "Value";
    agg.fq_name = "test::json::Value";
    kdi_constructor throwing;
    throwing.throws_spec = std::vector<kdi_type>{
        kdi_type::make_aggregate("test::json::FirstError"),
        kdi_type::make_aggregate("test::json::SecondError")};
    kdi_constructor no_throw;
    no_throw.throws_spec.emplace();
    kdi_constructor legacy;
    agg.constructors = {throwing, no_throw, legacy};
    file.unit.root_ns.aggregates.push_back(agg);

    std::ostringstream out;
    kdi_write_json(file, out);
    auto payload = nlohmann::json::parse(out.str());
    auto& ctors = payload["unit"]["root_ns"]["aggregates"][0]["constructors"];
    REQUIRE(ctors[0]["throws_spec"].size() == 2);
    REQUIRE(ctors[1]["throws_spec"].is_array());
    REQUIRE(ctors[1]["throws_spec"].empty());
    REQUIRE_FALSE(ctors[2].contains("throws_spec"));
    std::istringstream input(payload.dump());
    auto restored = kdi_read_json(input);
    const auto& result = restored.unit.root_ns.aggregates[0].constructors;
    REQUIRE(result[0].throws_spec);
    REQUIRE(result[0].throws_spec->size() == 2);
    CHECK(std::get<kdi_aggregate_ref>((*result[0].throws_spec)[0].value).fq_name == "test::json::FirstError");
    CHECK(std::get<kdi_aggregate_ref>((*result[0].throws_spec)[1].value).fq_name == "test::json::SecondError");
    REQUIRE(result[1].throws_spec);
    CHECK(result[1].throws_spec->empty());
    CHECK_FALSE(result[2].throws_spec);

    ctors[1]["throws_spec"] = nullptr;
    std::istringstream invalid(payload.dump());
    CHECK_THROWS(kdi_read_json(invalid));
}

TEST_CASE("JSON preserves deleted private copy metadata and legacy defaults", "[json][copy][regression]") {
    auto file = make_minimal_file();
    kdi_aggregate agg;
    agg.name = "Key";
    agg.fq_name = "test::json::Key";
    kdi_constructor ctor;
    ctor.is_copy_constructor = true;
    ctor.is_deleted = true;
    ctor.is_private = true;
    agg.constructors.push_back(ctor);
    kdi_method method;
    method.name = "__operator_aS_";
    method.is_operator = true;
    method.is_deleted = true;
    method.is_private = true;
    agg.methods.push_back(method);
    file.unit.root_ns.aggregates.push_back(agg);
    auto restored = json_round_trip(file);
    CHECK(restored.unit.root_ns.aggregates[0].constructors[0].is_private);
    CHECK(restored.unit.root_ns.aggregates[0].constructors[0].is_deleted);
    CHECK(restored.unit.root_ns.aggregates[0].methods[0].is_private);
    CHECK(restored.unit.root_ns.aggregates[0].methods[0].is_deleted);

    file.unit.root_ns.aggregates[0].constructors[0].is_private = false;
    file.unit.root_ns.aggregates[0].methods[0].is_private = false;
    file.unit.root_ns.aggregates[0].methods[0].is_deleted = false;
    restored = json_round_trip(file);
    CHECK_FALSE(restored.unit.root_ns.aggregates[0].constructors[0].is_private);
    CHECK_FALSE(restored.unit.root_ns.aggregates[0].methods[0].is_private);
    CHECK_FALSE(restored.unit.root_ns.aggregates[0].methods[0].is_deleted);
}

TEST_CASE("JSON preserves member-template instance provenance and legacy absence",
          "[json][constructor][copy][regression]") {
    auto file = make_minimal_file();
    kdi_aggregate agg;
    agg.name = "Gen";
    agg.fq_name = "test::json::Gen";
    agg.constructors.emplace_back();
    agg.constructors.emplace_back();
    agg.constructors[1].is_copy_constructor = true;
    agg.constructors[1].is_member_template_instance = true;
    file.unit.root_ns.aggregates.push_back(agg);

    std::ostringstream out;
    kdi_write_json(file, out);
    auto payload = nlohmann::json::parse(out.str());
    const auto& ctors = payload.at("unit").at("root_ns").at("aggregates")[0].at("constructors");
    CHECK_FALSE(ctors[0].contains("is_member_template_instance"));
    CHECK(ctors[1].at("is_member_template_instance") == true);

    auto restored = json_round_trip(file);
    const auto& back = restored.unit.root_ns.aggregates[0].constructors;
    CHECK_FALSE(back[0].is_member_template_instance);
    CHECK(back[1].is_member_template_instance);
    CHECK(back[1].is_copy_constructor);

    for (const auto& invalid : {nlohmann::json(nullptr), nlohmann::json("true"),
                               nlohmann::json(1)}) {
        auto malformed = payload;
        malformed["unit"]["root_ns"]["aggregates"][0]["constructors"][1]["is_member_template_instance"] = invalid;
        std::istringstream input(malformed.dump());
        CHECK_THROWS(kdi_read_json(input));
    }

    // A legacy payload without the field reads as an ordinary constructor.
    payload["unit"]["root_ns"]["aggregates"][0]["constructors"][1].erase("is_member_template_instance");
    std::istringstream legacy(payload.dump());
    auto legacy_file = kdi_read_json(legacy);
    CHECK_FALSE(legacy_file.unit.root_ns.aggregates[0].constructors[1].is_member_template_instance);
}

TEST_CASE("JSON rejects malformed deletion and privacy flags", "[json][copy][regression]") {
    auto file = make_minimal_file();
    kdi_aggregate agg;
    agg.name = "Key";
    agg.fq_name = "test::json::Key";
    agg.constructors.emplace_back();
    kdi_method method;
    method.name = "assign";
    agg.methods.push_back(method);
    file.unit.root_ns.aggregates.push_back(agg);
    std::ostringstream out;
    kdi_write_json(file, out);
    const auto original = nlohmann::json::parse(out.str());
    for (const std::string member : {"constructors", "methods"}) {
        for (const std::string key : {"is_deleted", "is_private"}) {
            CAPTURE(member, key);
            for (const auto& invalid : {nlohmann::json(nullptr), nlohmann::json("true"),
                                        nlohmann::json(1)}) {
                auto payload = original;
                payload["unit"]["root_ns"]["aggregates"][0][member][0][key] = invalid;
                std::istringstream input(payload.dump());
                CHECK_THROWS(kdi_read_json(input));
            }
        }
    }
}

TEST_CASE("JSON legacy reader view cannot enforce new method metadata", "[json][copy][compatibility]") {
    auto file = make_minimal_file();
    kdi_aggregate agg;
    agg.name = "Key";
    agg.fq_name = "test::json::Key";
    kdi_constructor ctor;
    ctor.visibility = kdi_visibility::protected_;
    ctor.is_deleted = true;
    ctor.is_private = true;
    agg.constructors.push_back(ctor);
    kdi_method method;
    method.name = "__operator_aS_";
    method.visibility = kdi_visibility::protected_;
    method.is_deleted = true;
    method.is_private = true;
    agg.methods.push_back(method);
    file.unit.root_ns.aggregates.push_back(agg);
    std::ostringstream out;
    kdi_write_json(file, out);
    auto payload = nlohmann::json::parse(out.str());
    auto& encoded = payload["unit"]["root_ns"]["aggregates"][0];
    CHECK(encoded["constructors"][0]["is_private"] == true);
    CHECK(encoded["methods"][0]["is_deleted"] == true);
    // Simulate the old reader ignoring the keys it did not understand.
    encoded["constructors"][0].erase("is_private");
    encoded["methods"][0].erase("is_private");
    encoded["methods"][0].erase("is_deleted");
    std::istringstream input(payload.dump());
    auto legacy_view = kdi_read_json(input);
    const auto& old_agg = legacy_view.unit.root_ns.aggregates[0];
    CHECK(old_agg.constructors[0].is_deleted);
    CHECK_FALSE(old_agg.constructors[0].is_private);
    CHECK(old_agg.constructors[0].visibility == kdi_visibility::protected_);
    CHECK_FALSE(old_agg.methods[0].is_deleted);
    CHECK_FALSE(old_agg.methods[0].is_private);
    CHECK(old_agg.methods[0].visibility == kdi_visibility::protected_);
}

// ─────────────────────────────────────────────────────────────────────────────
// Header round-trip
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("JSON: minimal file round-trips correctly", "[json][roundtrip]") {
    auto f = make_minimal_file();
    auto f2 = json_round_trip(f);
    REQUIRE( f2.header.schema_major  == f.header.schema_major );
    REQUIRE( f2.header.schema_minor  == f.header.schema_minor );
    REQUIRE( f2.header.module_name   == f.header.module_name );
    REQUIRE( f2.header.lib_base      == f.header.lib_base );
    REQUIRE( f2.header.lib_path      == f.header.lib_path );
    REQUIRE( f2.header.compiler_ver  == f.header.compiler_ver );
}

TEST_CASE("JSON: unit and namespace annotations round-trip; absent fields default empty", "[json][annotations]") {
    auto f = make_minimal_file();
    f.unit.annotations.push_back({"Version", "@Version(3)"});
    kdi_namespace child;
    child.name = "v2";
    child.fq_name = "test::json::v2";
    child.annotations.push_back({"Stable", "@Stable(\"yes\")"});
    f.unit.root_ns.namespaces.push_back(child);

    auto restored = json_round_trip(f);
    REQUIRE(restored.unit.annotations.size() == 1);
    CHECK(restored.unit.annotations[0].name == "Version");
    CHECK(restored.unit.annotations[0].source == "@Version(3)");
    CHECK(restored.unit.root_ns.annotations.empty());
    REQUIRE(restored.unit.root_ns.namespaces.size() == 1);
    REQUIRE(restored.unit.root_ns.namespaces[0].annotations.size() == 1);
    CHECK(restored.unit.root_ns.namespaces[0].annotations[0].source == "@Stable(\"yes\")");

    auto legacy = json_round_trip(make_minimal_file());
    CHECK(legacy.unit.annotations.empty());
    CHECK(legacy.unit.root_ns.annotations.empty());
}

// ─────────────────────────────────────────────────────────────────────────────
// Type round-trips
// ─────────────────────────────────────────────────────────────────────────────

static kdi_type rt_type(const kdi_type& t) {
    kdi_file f = make_minimal_file();
    kdi_function fn;
    fn.name         = "f";
    fn.fq_name      = "::f";
    fn.return_type  = t;
    fn.mangled_name = "_Kf";
    fn.llvm_def     = "declare void @_Kf()";
    f.unit.root_ns.functions.push_back(fn);
    auto f2 = json_round_trip(f);
    return f2.unit.root_ns.functions.at(0).return_type;
}

TEST_CASE("JSON: void type round-trips", "[json][type]") {
    auto t = rt_type(kdi_type::make_void());
    REQUIRE( std::holds_alternative<kdi_void_type>(t.value) );
}
TEST_CASE("JSON: bool type round-trips", "[json][type]") {
    auto t = rt_type(kdi_type::make_bool());
    REQUIRE( std::holds_alternative<kdi_bool_type>(t.value) );
}
TEST_CASE("JSON: int32 type round-trips", "[json][type]") {
    auto t = rt_type(kdi_type::make_int(32, true));
    REQUIRE( std::holds_alternative<kdi_int_type>(t.value) );
    REQUIRE( std::get<kdi_int_type>(t.value).bits == 32 );
    REQUIRE( std::get<kdi_int_type>(t.value).is_signed == true );
}
TEST_CASE("JSON: uint64 type round-trips", "[json][type]") {
    auto t = rt_type(kdi_type::make_int(64, false));
    REQUIRE( std::holds_alternative<kdi_int_type>(t.value) );
    REQUIRE( std::get<kdi_int_type>(t.value).bits == 64 );
    REQUIRE( std::get<kdi_int_type>(t.value).is_signed == false );
}
TEST_CASE("JSON: float64 type round-trips", "[json][type]") {
    auto t = rt_type(kdi_type::make_float(64));
    REQUIRE( std::holds_alternative<kdi_float_type>(t.value) );
    REQUIRE( std::get<kdi_float_type>(t.value).bits == 64 );
}
TEST_CASE("JSON: ref type round-trips", "[json][type]") {
    kdi_ref_type r; r.inner = std::make_shared<kdi_type>(kdi_type::make_int(32));
    auto t = rt_type(kdi_type{std::move(r)});
    REQUIRE( std::holds_alternative<kdi_ref_type>(t.value) );
}
TEST_CASE("JSON: ptr type round-trips", "[json][type]") {
    kdi_ptr_type p; p.inner = std::make_shared<kdi_type>(kdi_type::make_bool());
    auto t = rt_type(kdi_type{std::move(p)});
    REQUIRE( std::holds_alternative<kdi_ptr_type>(t.value) );
}
TEST_CASE("JSON: owner type round-trips", "[json][type]") {
    auto t = rt_type(kdi_type::make_owner(kdi_type::make_template_param("T")));
    REQUIRE( std::holds_alternative<kdi_owner_type>(t.value) );
    auto& inner = *std::get<kdi_owner_type>(t.value).inner;
    REQUIRE( std::holds_alternative<kdi_template_param_ref>(inner.value) );
    REQUIRE( std::get<kdi_template_param_ref>(inner.value).name == "T" );
}
TEST_CASE("JSON: erased_param type round-trips", "[json][type]") {
    // Erased stand-in of a generic type parameter, e.g. the pointee of 'T*' in a generic synthesis.
    kdi_ptr_type p; p.inner = std::make_shared<kdi_type>(kdi_type::make_erased_param());
    auto t = rt_type(kdi_type{std::move(p)});
    REQUIRE( std::holds_alternative<kdi_ptr_type>(t.value) );
    auto& inner = *std::get<kdi_ptr_type>(t.value).inner;
    REQUIRE( std::holds_alternative<kdi_erased_param_type>(inner.value) );
}
TEST_CASE("JSON: generic_ref type round-trips", "[json][type]") {
    // Reference to another (possibly still-uninstantiated) template applied
    // with template type arguments, e.g. "MultiSlot<T>" inside "Vector<T>".
    kdi_generic_ref_type gref;
    gref.name = "MultiSlot";
    gref.args.push_back(std::make_shared<kdi_type>(kdi_type::make_template_param("T")));

    auto t = rt_type(kdi_type{std::move(gref)});
    REQUIRE( std::holds_alternative<kdi_generic_ref_type>(t.value) );
    auto& g = std::get<kdi_generic_ref_type>(t.value);
    REQUIRE( g.name == "MultiSlot" );
    REQUIRE( g.args.size() == 1u );
    REQUIRE( std::holds_alternative<kdi_template_param_ref>(g.args[0]->value) );
    REQUIRE( std::get<kdi_template_param_ref>(g.args[0]->value).name == "T" );
}
TEST_CASE("JSON: const type round-trips", "[json][type]") {
    kdi_const_type c; c.inner = std::make_shared<kdi_type>(kdi_type::make_int(32));
    auto t = rt_type(kdi_type{std::move(c)});
    REQUIRE( std::holds_alternative<kdi_const_type>(t.value) );
}
TEST_CASE("JSON: sized_array type round-trips", "[json][type]") {
    kdi_sized_array_type a;
    a.elem = std::make_shared<kdi_type>(kdi_type::make_int(8));
    a.size = 42;
    auto t = rt_type(kdi_type{std::move(a)});
    REQUIRE( std::holds_alternative<kdi_sized_array_type>(t.value) );
    REQUIRE( std::get<kdi_sized_array_type>(t.value).size == 42 );
}
TEST_CASE("JSON: callable type round-trips", "[json][type][callable]") {
    kdi_callable_type f;
    f.addresser = kdi_callable_addresser::ptr;
    f.ret = std::make_shared<kdi_type>(kdi_type::make_void());
    f.params.push_back(std::make_shared<kdi_type>(kdi_type::make_int(32)));
    auto t = rt_type(kdi_type{std::move(f)});
    REQUIRE( std::holds_alternative<kdi_callable_type>(t.value) );
    auto& c = std::get<kdi_callable_type>(t.value);
    REQUIRE( c.addresser == kdi_callable_addresser::ptr );
    REQUIRE( c.params.size() == 1 );
    REQUIRE( std::holds_alternative<kdi_void_type>(c.ret->value) );
    REQUIRE( c.throws.empty() );
    REQUIRE( c.member_of.empty() );
}
TEST_CASE("JSON: callable type round-trips every addresser", "[json][type][callable]") {
    const kdi_callable_addresser all[] = {
        kdi_callable_addresser::none, kdi_callable_addresser::ptr,
        kdi_callable_addresser::view, kdi_callable_addresser::link,
        kdi_callable_addresser::ref,  kdi_callable_addresser::owner};
    for (auto a : all) {
        auto t = rt_type(kdi_type::make_callable(a, kdi_type::make_bool()));
        REQUIRE( std::get<kdi_callable_type>(t.value).addresser == a );
    }
}
TEST_CASE("JSON: callable type round-trips throws and member owner", "[json][type][callable]") {
    kdi_callable_type f;
    f.addresser = kdi_callable_addresser::ref;
    f.ret = std::make_shared<kdi_type>(kdi_type::make_int(32));
    f.params.push_back(std::make_shared<kdi_type>(kdi_type::make_int(32)));
    f.throws.push_back(std::make_shared<kdi_type>(kdi_type::make_aggregate("::k::IOException")));
    f.member_of = "::my::Counter";
    auto t = rt_type(kdi_type{std::move(f)});
    auto& c = std::get<kdi_callable_type>(t.value);
    REQUIRE( c.addresser == kdi_callable_addresser::ref );
    REQUIRE( c.throws.size() == 1 );
    REQUIRE( std::get<kdi_aggregate_ref>(c.throws[0]->value).fq_name == "::k::IOException" );
    REQUIRE( c.member_of == "::my::Counter" );
}
TEST_CASE("JSON: nested callable type round-trips", "[json][type][callable]") {
    auto inner = std::make_shared<kdi_type>(
        kdi_type::make_callable(kdi_callable_addresser::ptr, kdi_type::make_int(32)));
    kdi_callable_type outer;
    outer.addresser = kdi_callable_addresser::none;
    outer.ret = inner;
    outer.params.push_back(inner);
    auto t = rt_type(kdi_type{std::move(outer)});
    auto& c = std::get<kdi_callable_type>(t.value);
    REQUIRE( std::holds_alternative<kdi_callable_type>(c.ret->value) );
    REQUIRE( std::holds_alternative<kdi_callable_type>(c.params[0]->value) );
}
TEST_CASE("JSON: aggregate_ref type round-trips", "[json][type]") {
    auto t = rt_type(kdi_type::make_aggregate("my::Foo"));
    REQUIRE( std::holds_alternative<kdi_aggregate_ref>(t.value) );
    REQUIRE( std::get<kdi_aggregate_ref>(t.value).fq_name == "my::Foo" );
}

// ─────────────────────────────────────────────────────────────────────────────
// Function / variable round-trip
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("JSON: function with params round-trips", "[json][function]") {
    kdi_file f = make_minimal_file();
    kdi_function fn;
    fn.name         = "add";
    fn.fq_name      = "::math::add";
    fn.visibility   = kdi_visibility::public_;
    fn.is_static    = false;
    fn.return_type  = kdi_type::make_int(32);
    fn.mangled_name = "_KFN4math3addEii";
    fn.llvm_def     = "declare i32 @_KFN4math3addEii(i32, i32)";
    kdi_param p1; p1.name = "a"; p1.type = kdi_type::make_int(32);
    kdi_param p2; p2.name = "b"; p2.type = kdi_type::make_int(32);
    fn.params = {p1, p2};
    f.unit.root_ns.functions.push_back(fn);

    auto f2 = json_round_trip(f);
    REQUIRE( f2.unit.root_ns.functions.size() == 1 );
    auto& fn2 = f2.unit.root_ns.functions[0];
    REQUIRE( fn2.name         == "add" );
    REQUIRE( fn2.fq_name      == "::math::add" );
    REQUIRE( fn2.mangled_name == "_KFN4math3addEii" );
    REQUIRE( fn2.params.size() == 2 );
    REQUIRE( fn2.params[0].name == "a" );
    REQUIRE( fn2.params[1].name == "b" );
    REQUIRE( std::holds_alternative<kdi_int_type>(fn2.return_type.value) );
}

TEST_CASE("JSON: global variable round-trips", "[json][variable]") {
    kdi_file f = make_minimal_file();
    kdi_variable v;
    v.name            = "g_count";
    v.fq_name         = "::g_count";
    v.visibility      = kdi_visibility::public_;
    v.type            = kdi_type::make_int(32);
    v.is_thread_local = true;
    v.mangled_name    = "_KN7g_countE";
    f.unit.root_ns.variables.push_back(v);

    auto f2 = json_round_trip(f);
    REQUIRE( f2.unit.root_ns.variables.size() == 1 );
    REQUIRE( f2.unit.root_ns.variables[0].name == "g_count" );
    REQUIRE( f2.unit.root_ns.variables[0].is_thread_local == true );
    REQUIRE( f2.unit.root_ns.variables[0].mangled_name == "_KN7g_countE" );
}

TEST_CASE("JSON: parameter defaults preserve source and absence", "[json][function][default-args]") {
    auto f = make_minimal_file();
    kdi_function fn;
    fn.name = "defaults";
    fn.params = {{"required", kdi_type::make_int(32)},
                 {"capture", kdi_type::make_bool()},
                 {"abi", kdi_type::make_int(32)}};
    fn.params[1].default_source = "false";
    fn.params[2].default_source = "::producer::Abi::DEFAULT";
    f.unit.root_ns.functions.push_back(fn);
    kdi_aggregate agg;
    agg.name = "Defaults";
    kdi_method method;
    method.params = fn.params;
    agg.methods.push_back(method);
    kdi_constructor ctor;
    ctor.params = fn.params;
    agg.constructors.push_back(ctor);
    f.unit.root_ns.aggregates.push_back(agg);
    auto restored = json_round_trip(f);
    for (const auto* params : {&restored.unit.root_ns.functions.back().params,
                              &restored.unit.root_ns.aggregates.back().methods.front().params,
                              &restored.unit.root_ns.aggregates.back().constructors.front().params}) {
        REQUIRE(params->size() == 3);
        CHECK_FALSE((*params)[0].default_source);
        CHECK((*params)[1].default_source == "false");
        CHECK((*params)[2].default_source == "::producer::Abi::DEFAULT");
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Aggregate round-trip
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("JSON: aggregate with method and layout round-trips", "[json][aggregate]") {
    kdi_file f = make_minimal_file();
    kdi_aggregate agg;
    agg.kind         = kdi_aggregate_kind::struct_;
    agg.name         = "Point";
    agg.fq_name      = "::math::Point";
    agg.mangled_name = "_KN4math5PointE";
    agg.visibility   = kdi_visibility::public_;

    // layout: one public int member
    kdi_layout_member lm;
    lm.name             = "x";
    lm.fq_name          = "::math::Point::x";
    lm.visibility       = kdi_visibility::public_;
    lm.llvm_field_index = 0;
    lm.type             = kdi_type::make_int(32);
    lm.mangled_name     = "_KN4math5Point1xE";
    agg.layout.push_back(lm);

    // method
    kdi_method m;
    m.name            = "len";
    m.fq_name         = "::math::Point::len";
    m.visibility      = kdi_visibility::public_;
    m.is_const_member = true;
    m.return_type     = kdi_type::make_float(32);
    m.mangled_name    = "_KFN4math5Point3lenEv";
    m.llvm_def        = "declare float @_KFN4math5Point3lenEv(%struct.math.Point* %this)";
    agg.methods.push_back(m);

    agg.llvm_def = "%struct.math.Point = type { i32 }";
    f.unit.root_ns.aggregates.push_back(agg);
    auto f2 = json_round_trip(f);

    REQUIRE( f2.unit.root_ns.aggregates.size() == 1 );
    auto& a2 = f2.unit.root_ns.aggregates[0];
    REQUIRE( a2.name == "Point" );
    REQUIRE( a2.mangled_name == "_KN4math5PointE" );
    REQUIRE( a2.layout.size() == 1 );
    REQUIRE( std::holds_alternative<kdi_layout_member>(a2.layout[0]) );
    REQUIRE( std::get<kdi_layout_member>(a2.layout[0]).name == "x" );
    REQUIRE( a2.methods.size() == 1 );
    REQUIRE( a2.methods[0].name == "len" );
    REQUIRE( a2.methods[0].is_const_member == true );
}

TEST_CASE("JSON: aggregate annotations round-trip and default empty", "[json][aggregate][annotations]") {
    auto f = make_minimal_file();
    kdi_aggregate agg;
    agg.name = "CompileOnly";
    agg.fq_name = "test::json::CompileOnly";
    agg.kind = kdi_aggregate_kind::annotation_;
    agg.annotations.push_back({"annotations::Retention", "@annotations::Retention(Policy::SOURCE)"});
    f.unit.root_ns.aggregates.push_back(agg);

    auto restored = json_round_trip(f);
    REQUIRE(restored.unit.root_ns.aggregates.size() == 1);
    REQUIRE(restored.unit.root_ns.aggregates[0].annotations.size() == 1);
    CHECK(restored.unit.root_ns.aggregates[0].annotations[0].name == "annotations::Retention");
    CHECK(restored.unit.root_ns.aggregates[0].annotations[0].source
          == "@annotations::Retention(Policy::SOURCE)");

    auto legacy = make_minimal_file();
    legacy.unit.root_ns.aggregates.push_back(agg);
    legacy.unit.root_ns.aggregates[0].annotations.clear();
    auto restored_legacy = json_round_trip(legacy);
    CHECK(restored_legacy.unit.root_ns.aggregates[0].annotations.empty());
}

// ─────────────────────────────────────────────────────────────────────────────
// Aggregate nesting: is_static_nested, enclosing_fq_name, nested children
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("JSON: nested aggregate with enclosing info round-trips", "[json][aggregate][nested]") {
    kdi_file f = make_minimal_file();

    // Outer aggregate
    kdi_aggregate outer;
    outer.kind         = kdi_aggregate_kind::class_;
    outer.name         = "Outer";
    outer.fq_name      = "::ns::Outer";
    outer.mangled_name = "_KN2ns5OuterE";
    outer.llvm_def     = "%struct.ns.Outer = type { ptr }";

    // Inner aggregate (static nested, with enclosing reference)
    kdi_aggregate inner;
    inner.kind              = kdi_aggregate_kind::class_;
    inner.name              = "Inner";
    inner.fq_name           = "::ns::Outer::Inner";
    inner.mangled_name      = "_KN2ns5Outer5InnerE";
    inner.is_static_nested  = true;
    inner.enclosing_fq_name = "::ns::Outer";
    inner.llvm_def          = "%struct.ns.Outer.Inner = type { i32 }";

    outer.nested.push_back(inner);
    f.unit.root_ns.aggregates.push_back(outer);

    auto f2 = json_round_trip(f);

    REQUIRE( f2.unit.root_ns.aggregates.size() == 1 );
    auto& o2 = f2.unit.root_ns.aggregates[0];
    REQUIRE( o2.name == "Outer" );
    REQUIRE( o2.is_static_nested == false );
    REQUIRE( o2.enclosing_fq_name.empty() );

    REQUIRE( o2.nested.size() == 1 );
    auto& i2 = o2.nested[0];
    REQUIRE( i2.name == "Inner" );
    REQUIRE( i2.fq_name == "::ns::Outer::Inner" );
    REQUIRE( i2.is_static_nested == true );
    REQUIRE( i2.enclosing_fq_name == "::ns::Outer" );
}

// ─────────────────────────────────────────────────────────────────────────────
// Layout field variants
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("JSON: bases_complete round-trips and defaults to false when absent",
          "[json][aggregate][bases]") {
    for (const bool complete : {true, false}) {
        kdi_file f = make_minimal_file();
        kdi_aggregate agg;
        agg.kind         = kdi_aggregate_kind::class_;
        agg.name         = "Derived";
        agg.fq_name      = "::ns::Derived";
        agg.mangled_name = "_KN2ns7DerivedE";
        agg.bases_complete = complete;
        f.unit.root_ns.aggregates.push_back(agg);

        CHECK(json_round_trip(f).unit.root_ns.aggregates.at(0).bases_complete == complete);
    }

    // A file written before the flag existed must stay importable, conservatively.
    kdi_file f = make_minimal_file();
    kdi_aggregate agg;
    agg.name = "Old"; agg.fq_name = "::ns::Old"; agg.mangled_name = "_KN2ns3OldE";
    agg.bases_complete = true;
    f.unit.root_ns.aggregates.push_back(agg);
    std::ostringstream out;
    kdi_write_json(f, out);
    auto payload = nlohmann::json::parse(out.str());
    auto& written = payload.at("unit").at("root_ns").at("aggregates").at(0);
    REQUIRE(written.erase("bases_complete") == 1u);
    std::istringstream input(payload.dump());
    CHECK_FALSE(kdi_read_json(input).unit.root_ns.aggregates.at(0).bases_complete);
}

TEST_CASE("JSON: aggregate lifecycle metadata is optional and validated", "[json][aggregate][lifecycle]") {
    kdi_file f = make_minimal_file();
    kdi_aggregate agg;
    agg.name = "Old"; agg.fq_name = "::ns::Old"; agg.mangled_name = "_KN2ns3OldE";
    f.unit.root_ns.aggregates.push_back(agg);
    agg.name                   = "Owning";
    agg.has_resource_ownership = false;
    agg.copy_policy            = kdi_copy_policy::none;
    agg.zero_state_kind        = kdi_zero_state_kind::unsupported;
    f.unit.root_ns.aggregates.push_back(agg);

    const auto restored = json_round_trip(f);
    const auto& legacy = restored.unit.root_ns.aggregates.at(0);
    CHECK_FALSE(legacy.has_resource_ownership.has_value());
    CHECK_FALSE(legacy.copy_policy.has_value());
    CHECK_FALSE(legacy.zero_state_kind.has_value());
    const auto& current = restored.unit.root_ns.aggregates.at(1);
    CHECK(current.has_resource_ownership == false);
    CHECK(current.copy_policy == kdi_copy_policy::none);
    CHECK(current.zero_state_kind == kdi_zero_state_kind::unsupported);

    std::ostringstream out;
    kdi_write_json(f, out);
    for (const auto& [key, value] : std::vector<std::pair<std::string, nlohmann::json>>{
             {"has_resource_ownership", "yes"}, {"copy_policy", "deep"}, {"zero_state_kind", 1}}) {
        auto payload = nlohmann::json::parse(out.str());
        payload.at("unit").at("root_ns").at("aggregates").at(1)[key] = value;
        std::istringstream input(payload.dump());
        INFO(key);
        CHECK_THROWS_AS(kdi_read_json(input), kdi_json_error);
    }
}

TEST_CASE("JSON: all layout field variants round-trip", "[json][layout]") {
    kdi_file f = make_minimal_file();
    kdi_aggregate agg;
    agg.name    = "S"; agg.fq_name = "::S"; agg.mangled_name = "_KS";
    agg.llvm_def = "%struct.S = type { i8**, i8*, i8*, i32, i32, i32 }";

    kdi_layout_vptr vp; vp.llvm_field_index = 0; vp.vtable_symbol = "_ZTV1S";
    agg.layout.push_back(vp);

    kdi_layout_base_subobject bs; bs.llvm_field_index = 1; bs.base_fq_name = "::Base";
    agg.layout.push_back(bs);

    kdi_layout_opaque_block ob; ob.llvm_field_index = 2; ob.field_count = 3; ob.size_bits = 96;
    agg.layout.push_back(ob);

    kdi_layout_parent_ref pr; pr.llvm_field_index = 5; pr.parent_fq_name = "::Outer";
    agg.layout.push_back(pr);

    f.unit.root_ns.aggregates.push_back(agg);
    auto f2 = json_round_trip(f);
    auto& a2 = f2.unit.root_ns.aggregates[0];

    REQUIRE( std::holds_alternative<kdi_layout_vptr>(a2.layout[0]) );
    REQUIRE( std::get<kdi_layout_vptr>(a2.layout[0]).vtable_symbol == "_ZTV1S" );

    REQUIRE( std::holds_alternative<kdi_layout_base_subobject>(a2.layout[1]) );
    REQUIRE( std::get<kdi_layout_base_subobject>(a2.layout[1]).base_fq_name == "::Base" );

    REQUIRE( std::holds_alternative<kdi_layout_opaque_block>(a2.layout[2]) );
    REQUIRE( std::get<kdi_layout_opaque_block>(a2.layout[2]).size_bits == 96 );

    REQUIRE( std::holds_alternative<kdi_layout_parent_ref>(a2.layout[3]) );
    REQUIRE( std::get<kdi_layout_parent_ref>(a2.layout[3]).parent_fq_name == "::Outer" );
}

// ─────────────────────────────────────────────────────────────────────────────
// File I/O helpers
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("JSON: write/read file helpers produce identical files", "[json][file-io]") {
    auto tmp = std::filesystem::temp_directory_path() / "kdi_test_json.kdi.json";
    auto f   = make_minimal_file();
    kdi_function fn;
    fn.name = "foo"; fn.fq_name = "::foo";
    fn.return_type = kdi_type::make_void(); fn.mangled_name = "_Kfoo";
    fn.llvm_def    = "declare void @_Kfoo()";
    f.unit.root_ns.functions.push_back(fn);

    REQUIRE( kdi_write_json_file(f, tmp.string()) );
    kdi_file f2;
    REQUIRE_NOTHROW( f2 = kdi_read_json_file(tmp.string()) );    REQUIRE( f2.header.module_name == f.header.module_name );
    REQUIRE( f2.unit.root_ns.functions.size() == 1 );
    REQUIRE( f2.unit.root_ns.functions[0].name == "foo" );

    std::filesystem::remove(tmp);
}

TEST_CASE("JSON: invalid JSON throws kdi_json_error", "[json][error]") {
    std::istringstream bad("{ this is not json }");
    REQUIRE_THROWS_AS( kdi_read_json(bad), kdi_json_error );
}

TEST_CASE("JSON: missing required field throws kdi_json_error", "[json][error]") {
    // header present but unit missing root_ns
    std::istringstream j(R"({"header":{"schema_major":0,"schema_minor":1,"module_name":"x"},
                              "unit":{"name":"x"}})");
    // root_ns missing → json::at() throws → wrapped in kdi_json_error
    REQUIRE_THROWS_AS( kdi_read_json(j), kdi_json_error );
}

// ─────────────────────────────────────────────────────────────────────────────
// CBOR ↔ JSON round-trip
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("JSON: CBOR → JSON → CBOR round-trip preserves content", "[json][cbor-roundtrip]") {
    namespace fs = std::filesystem;

    // Build a file with a function
    kdi_file f = make_minimal_file();
    kdi_function fn;
    fn.name = "compute"; fn.fq_name = "::compute";
    fn.return_type = kdi_type::make_int(32); fn.mangled_name = "_Kcompute";
    kdi_param p; p.name = "x"; p.type = kdi_type::make_int(32);
    fn.params.push_back(p);
    f.unit.root_ns.functions.push_back(fn);

    auto kdi_path  = fs::temp_directory_path() / "kdi_cbor_json_rt.kdi";
    auto json_path = fs::temp_directory_path() / "kdi_cbor_json_rt.kdi.json";

    // Write CBOR
    REQUIRE( kdi_write_cbor_file(f, kdi_path.string()) );

    // Read CBOR → write JSON
    auto f_from_cbor = kdi_read_cbor_file(kdi_path.string());
    REQUIRE( kdi_write_json_file(f_from_cbor, json_path.string()) );

    // Read JSON → write CBOR again
    auto f_from_json = kdi_read_json_file(json_path.string());
    REQUIRE( f_from_json.header.module_name == f.header.module_name );
    REQUIRE( f_from_json.unit.root_ns.functions.size() == 1 );
    REQUIRE( f_from_json.unit.root_ns.functions[0].name == "compute" );
    REQUIRE( f_from_json.unit.root_ns.functions[0].params.size() == 1 );

    fs::remove(kdi_path);
    fs::remove(json_path);
}

TEST_CASE("JSON: template_origin round-trips on function", "[json][template]") {
    kdi_file f = make_minimal_file();

    kdi_function fn;
    fn.name         = "identity__int__";
    fn.fq_name      = "test::json::identity__int__";
    fn.return_type  = kdi_type::make_int(32);
    fn.mangled_name = "_KFN8identityIiEi";
    fn.llvm_def     = "declare i32 @_KFN8identityIiEi(i32)";
    fn.params.push_back({"x", kdi_type::make_int(32)});

    kdi_template_origin origin;
    origin.base_name    = "identity";
    origin.base_fq_name = "test::json::identity";
    kdi_template_arg arg1;
    arg1.type_arg = kdi_type::make_int(32);
    origin.args.push_back(arg1);
    fn.template_origin = origin;

    f.unit.root_ns.functions.push_back(fn);

    auto restored = json_round_trip(f);
    REQUIRE(restored.unit.root_ns.functions.size() == 1);
    auto& rfn = restored.unit.root_ns.functions[0];
    REQUIRE(rfn.template_origin.has_value());
    REQUIRE(rfn.template_origin->base_name == "identity");
    REQUIRE(rfn.template_origin->base_fq_name == "test::json::identity");
    REQUIRE(rfn.template_origin->args.size() == 1);
    REQUIRE(rfn.template_origin->args[0].type_arg.has_value());
    auto& targ = std::get<kdi_int_type>(rfn.template_origin->args[0].type_arg->value);
    REQUIRE(targ.bits == 32);
    REQUIRE(targ.is_signed);
}

TEST_CASE("JSON: template_origin round-trips on aggregate", "[json][template]") {
    kdi_file f = make_minimal_file();

    kdi_aggregate agg;
    agg.kind         = kdi_aggregate_kind::struct_;
    agg.name         = "Box__int__";
    agg.fq_name      = "test::json::Box__int__";
    agg.mangled_name = "_KS3BoxIiE";
    agg.llvm_def     = "%struct.Box__int__ = type { i32 }";

    kdi_template_origin origin;
    origin.base_name    = "Box";
    origin.base_fq_name = "test::json::Box";
    kdi_template_arg arg1;
    arg1.type_arg = kdi_type::make_int(32);
    origin.args.push_back(arg1);
    kdi_template_arg arg2;
    arg2.value_arg  = "42";
    arg2.value_type = kdi_type::make_int(32, true);
    origin.args.push_back(arg2);
    agg.template_origin = origin;

    f.unit.root_ns.aggregates.push_back(agg);

    auto restored = json_round_trip(f);
    REQUIRE(restored.unit.root_ns.aggregates.size() == 1);
    auto& ragg = restored.unit.root_ns.aggregates[0];
    REQUIRE(ragg.template_origin.has_value());
    REQUIRE(ragg.template_origin->base_name == "Box");
    REQUIRE(ragg.template_origin->base_fq_name == "test::json::Box");
    REQUIRE(ragg.template_origin->args.size() == 2);
    REQUIRE(ragg.template_origin->args[0].type_arg.has_value());
    REQUIRE(ragg.template_origin->args[1].value_arg.has_value());
    REQUIRE(*ragg.template_origin->args[1].value_arg == "42");
    REQUIRE(ragg.template_origin->args[1].value_type.has_value());
}

TEST_CASE("JSON: template_def round-trips in namespace", "[json][template]") {
    kdi_file f = make_minimal_file();

    kdi_template_def td;
    td.name        = "Pair";
    td.fq_name     = "test::json::Pair";
    td.entity_kind = "struct";
    td.visibility  = "public";
    kdi_template_param tp1;
    tp1.kind = "typename";
    tp1.name = "A";
    td.params.push_back(tp1);
    kdi_template_param tp2;
    tp2.kind = "typename";
    tp2.name = "B";
    tp2.default_type = kdi_type::make_int(32);
    td.params.push_back(tp2);
    td.source = "template<typename A, typename B = int> struct Pair { first: A; second: B; }";
    f.unit.root_ns.template_defs.push_back(td);

    auto restored = json_round_trip(f);
    REQUIRE(restored.unit.root_ns.template_defs.size() == 1);
    auto& rtd = restored.unit.root_ns.template_defs[0];
    REQUIRE(rtd.name == "Pair");
    REQUIRE(rtd.fq_name == "test::json::Pair");
    REQUIRE(rtd.entity_kind == "struct");
    REQUIRE(rtd.params.size() == 2);
    REQUIRE(rtd.params[0].name == "A");
    REQUIRE(rtd.params[1].name == "B");
    REQUIRE(rtd.params[1].default_type.has_value());
    REQUIRE(rtd.source.find("Pair") != std::string::npos);
}

TEST_CASE("JSON: member template_def keeps its host aggregate", "[json][template][generic]") {
    kdi_file f = make_minimal_file();

    kdi_template_def td;
    td.name          = "pass";
    td.fq_name       = "test::json::Host::pass";
    td.entity_kind   = "function";
    td.visibility    = "public";
    td.is_generic    = true;
    td.host_fq_name  = "::test::json::Host";
    f.unit.root_ns.template_defs.push_back(td);

    auto restored = json_round_trip(f);
    REQUIRE(restored.unit.root_ns.template_defs.size() == 1);
    REQUIRE(restored.unit.root_ns.template_defs[0].host_fq_name == "::test::json::Host");
}

TEST_CASE("JSON: template aliases preserve source and lexical origin", "[json][template][alias]") {
    auto file = make_minimal_file();
    kdi_alias alias;
    alias.name = "Completion";
    alias.fq_name = "facade::Completion";
    alias.is_template = true;
    alias.origin_module = "producer::io";
    alias.source = "template<typename T> alias Completion : !(Result<T, Error>);";
    alias.params.push_back(kdi_template_param{"typename", "T"});
    file.unit.root_ns.aliases.push_back(alias);
    auto restored = json_round_trip(file);
    REQUIRE(restored.unit.root_ns.aliases.size() == 1);
    const auto& result = restored.unit.root_ns.aliases.front();
    CHECK(result.is_template);
    CHECK(result.source == alias.source);
    CHECK(result.origin_module == alias.origin_module);
    REQUIRE(result.params.size() == 1);
    CHECK(result.params[0].name == "T");
    CHECK_FALSE(result.target_type.has_value());
    CHECK(restored.header.schema_major == 0);
    CHECK(restored.header.schema_minor == 1);

    alias.origin_module.clear();
    file.unit.root_ns.aliases[0] = alias;
    CHECK(json_round_trip(file).unit.root_ns.aliases.front().origin_module.empty());
}

TEST_CASE("JSON: generic template_def round-trips with signature and no source", "[json][template][generic]") {
    kdi_file f = make_minimal_file();

    kdi_template_def td;
    td.name = "Box";
    td.fq_name = "test::json::Box";
    td.entity_kind = "struct";
    td.visibility = "public";
    td.is_generic = true;

    kdi_template_param tp;
    tp.kind = "typename";
    tp.name = "T";
    td.params.push_back(tp);

    auto sig = std::make_shared<kdi_aggregate>();
    sig->kind = kdi_aggregate_kind::struct_;
    sig->name = "Box";
    sig->fq_name = "test::json::Box";

    kdi_layout_member member;
    member.name = "value";
    member.fq_name = "test::json::Box::value";
    member.visibility = kdi_visibility::public_;
    member.llvm_field_index = 0;
    kdi_ref_type ref_t;
    ref_t.inner = std::make_shared<kdi_type>(kdi_type::make_template_param("T"));
    member.type = kdi_type{std::move(ref_t)};
    sig->layout.push_back(member);

    td.aggregate_signature = sig;
    f.unit.root_ns.template_defs.push_back(td);

    auto restored = json_round_trip(f);
    REQUIRE(restored.unit.root_ns.template_defs.size() == 1);
    auto& rtd = restored.unit.root_ns.template_defs[0];
    REQUIRE(rtd.is_generic);
    REQUIRE(rtd.source.empty());
    REQUIRE(rtd.aggregate_signature != nullptr);
    REQUIRE(rtd.aggregate_signature->layout.size() == 1);
    auto* rmember = std::get_if<kdi_layout_member>(&rtd.aggregate_signature->layout[0]);
    REQUIRE(rmember != nullptr);
    REQUIRE(std::holds_alternative<kdi_ref_type>(rmember->type.value));
    auto& inner = *std::get<kdi_ref_type>(rmember->type.value).inner;
    REQUIRE(std::holds_alternative<kdi_template_param_ref>(inner.value));
    REQUIRE(std::get<kdi_template_param_ref>(inner.value).name == "T");
}

TEST_CASE("JSON: object-backed enum metadata round-trips", "[json][enum][typed]") {
    kdi_file f = make_minimal_file();

    kdi_enum en;
    en.name                = "Dir";
    en.fq_name             = "test::json::Dir";
    en.underlying_type     = kdi_type::make_int(8, false);
    en.object_type         = kdi_type::make_aggregate("test::json::Vec2");
    en.object_table_symbol = "__klang_enum_table_Dir__";

    kdi_enum_entry up;
    up.name = "UP";
    up.value = 0;
    up.is_default = true;
    up.object_init_members.emplace_back("x", 0);
    up.object_init_members.emplace_back("y", 1);
    en.entries.push_back(up);

    f.unit.root_ns.enums.push_back(en);

    auto restored = json_round_trip(f);
    REQUIRE(restored.unit.root_ns.enums.size() == 1);
    auto& ren = restored.unit.root_ns.enums[0];
    REQUIRE(ren.object_type.has_value());
    REQUIRE(std::holds_alternative<kdi_aggregate_ref>(ren.object_type->value));
    REQUIRE(std::get<kdi_aggregate_ref>(ren.object_type->value).fq_name == "test::json::Vec2");
    REQUIRE(ren.object_table_symbol.has_value());
    REQUIRE(*ren.object_table_symbol == "__klang_enum_table_Dir__");
    REQUIRE_FALSE(ren.object_table_kind.has_value());
    REQUIRE(ren.entries.size() == 1);
    REQUIRE(ren.entries[0].object_init_members.size() == 2);
    REQUIRE(ren.entries[0].object_init_members[0].first == "x");
    REQUIRE(ren.entries[0].object_init_members[0].second == 0);

    f.unit.root_ns.enums[0].object_table_symbol = "arbitrary_accessor";
    f.unit.root_ns.enums[0].object_table_kind = "runtime";
    restored = json_round_trip(f);
    REQUIRE(restored.unit.root_ns.enums[0].object_table_kind == "runtime");
    REQUIRE(restored.unit.root_ns.enums[0].object_table_symbol == "arbitrary_accessor");
}

TEST_CASE("JSON: polymorphic union round-trips", "[json][union][polymorphic]") {
    kdi_file f = make_minimal_file();

    kdi_union un;
    un.name                      = "AnyAnimal";
    un.fq_name                   = "test::json::AnyAnimal";
    un.mangled_name              = "_KU9AnyAnimal";
    un.visibility                = kdi_visibility::public_;
    un.polymorphic_base_fq_name = "test::json::Animal";
    un.llvm_def                  = "{ i32, [8 x i8] }";

    kdi_union_alternative alt1;
    alt1.name = "dog";
    alt1.type = kdi_type::make_aggregate("test::json::Dog");
    un.alternatives.push_back(alt1);

    kdi_union_alternative alt2;
    alt2.name = "cat";
    alt2.type = kdi_type::make_aggregate("test::json::Cat");
    un.alternatives.push_back(alt2);

    f.unit.root_ns.unions.push_back(un);

    auto restored = json_round_trip(f);
    REQUIRE(restored.unit.root_ns.unions.size() == 1);
    auto& run = restored.unit.root_ns.unions[0];
    REQUIRE(run.name == "AnyAnimal");
    REQUIRE(run.fq_name == "test::json::AnyAnimal");
    REQUIRE(run.polymorphic_base_fq_name == "test::json::Animal");
    REQUIRE(run.alternatives.size() == 2);
    REQUIRE(run.alternatives[0].name == "dog");
    REQUIRE(run.alternatives[1].name == "cat");
}
