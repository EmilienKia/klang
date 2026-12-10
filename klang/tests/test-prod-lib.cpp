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

#include <catch2/catch_all.hpp>

#include <kdi.hpp>
#include <kdi_symbols.hpp>

#include "helpers.hpp"

#include <set>
#include <vector>

// ---------------------------------------------------------------------------
// unit_name_to_lib_base — pure utility
// ---------------------------------------------------------------------------

TEST_CASE("unit_name_to_lib_base: simple name is unchanged", "[prod-lib][unit-name]") {
    REQUIRE(k::compiler::unit_name_to_lib_base("mylib")        == "mylib");
}

TEST_CASE("unit_name_to_lib_base: :: replaced by .", "[prod-lib][unit-name]") {
    REQUIRE(k::compiler::unit_name_to_lib_base("my::test::lib") == "my.test.lib");
}

TEST_CASE("unit_name_to_lib_base: single separator", "[prod-lib][unit-name]") {
    REQUIRE(k::compiler::unit_name_to_lib_base("math::utils")  == "math.utils");
}

TEST_CASE("unit_name_to_lib_base: empty string", "[prod-lib][unit-name]") {
    REQUIRE(k::compiler::unit_name_to_lib_base("") == "");
}

// ---------------------------------------------------------------------------
// Shared library (.so)
// ---------------------------------------------------------------------------

TEST_CASE("Shared library: simple module without main produces a .so", "[prod-lib][shared]") {
    std::string so_path;
    REQUIRE_NOTHROW(so_path = build_shared_library(R"SRC(
        module math::utils_pl01;

        namespace math {
            namespace utils {
                add(a: int, b: int) : int {
                    return a + b;
                }
            }
        }
    )SRC"));

    REQUIRE( !so_path.empty() );
    REQUIRE( std::filesystem::exists(so_path) );
    REQUIRE( std::filesystem::file_size(so_path) > 0 );

    // nm --dynamic --defined-only must report at least the 'add' symbol
    auto nm_res = k::tools::lookup_run_process("nm", {"--dynamic", "--defined-only", so_path});
    INFO( "nm stdout: " << nm_res.out );
    INFO( "nm stderr: " << nm_res.err );
    REQUIRE( nm_res.exit_code == 0 );
    REQUIRE( nm_res.out.find("add") != std::string::npos );

    std::filesystem::remove(so_path);
}

TEST_CASE("Shared library: compound module — symbol 'square' exported", "[prod-lib][shared]") {
    std::string so_path;
    REQUIRE_NOTHROW(so_path = build_shared_library(R"SRC(
        module mylib::core;

        namespace mylib {
            namespace core {
                square(x: int) : int {
                    return x * x;
                }
            }
        }
    )SRC"));

    REQUIRE( std::filesystem::exists(so_path) );
    REQUIRE( has_defined_symbol_containing(so_path, "square") );

    std::filesystem::remove(so_path);
}

// ---------------------------------------------------------------------------
// Static library (.a)
// ---------------------------------------------------------------------------

TEST_CASE("Static library: module without main produces a .a", "[prod-lib][static]") {
    std::string a_path;
    REQUIRE_NOTHROW(a_path = build_static_library(R"SRC(
        module math::utils_pl02;

        namespace math {
            namespace utils {
                add(a: int, b: int) : int {
                    return a + b;
                }
            }
        }
    )SRC"));

    REQUIRE( !a_path.empty() );
    REQUIRE( std::filesystem::exists(a_path) );
    REQUIRE( std::filesystem::file_size(a_path) > 0 );

    // nm on an archive must report the 'add' symbol
    auto nm_res = k::tools::lookup_run_process("nm", {"--defined-only", a_path});
    INFO( "nm stdout: " << nm_res.out );
    INFO( "nm stderr: " << nm_res.err );
    REQUIRE( nm_res.exit_code == 0 );
    REQUIRE( nm_res.out.find("add") != std::string::npos );

    std::filesystem::remove(a_path);
}

TEST_CASE("Static library: compound module — symbol 'cube' present", "[prod-lib][static]") {
    std::string a_path;
    REQUIRE_NOTHROW(a_path = build_static_library(R"SRC(
        module math::extra;

        namespace math {
            namespace extra {
                cube(x: int) : int {
                    return x * x * x;
                }
            }
        }
    )SRC"));

    REQUIRE( std::filesystem::exists(a_path) );
    REQUIRE( has_defined_symbol_containing(a_path, "cube") );

    std::filesystem::remove(a_path);
}

// ---------------------------------------------------------------------------
// Both libraries in a single compilation pass (gen_libraries)
// ---------------------------------------------------------------------------

TEST_CASE("Both libraries: single pass produces .so and .a with same symbols", "[prod-lib][both]") {
    auto [so_path, a_path] = build_both_libraries(R"SRC(
        module geometry::shapes;

        namespace geometry {
            namespace shapes {
                area_rect(w: int, h: int) : int {
                    return w * h;
                }
                perimeter_rect(w: int, h: int) : int {
                    return 2 * (w + h);
                }
            }
        }
    )SRC");

    // Both files must exist and be non-empty
    REQUIRE( std::filesystem::exists(so_path) );
    REQUIRE( std::filesystem::file_size(so_path) > 0 );
    REQUIRE( std::filesystem::exists(a_path) );
    REQUIRE( std::filesystem::file_size(a_path) > 0 );

    // The shared library must export both symbols
    auto nm_so = k::tools::lookup_run_process("nm", {"--dynamic", "--defined-only", so_path});
    INFO(".so nm: " << nm_so.out);
    REQUIRE( nm_so.exit_code == 0 );
    REQUIRE( nm_so.out.find("area_rect") != std::string::npos );
    REQUIRE( nm_so.out.find("perimeter_rect") != std::string::npos );

    // The static archive must contain both symbols too
    auto nm_a = k::tools::lookup_run_process("nm", {"--defined-only", a_path});
    INFO(".a  nm: " << nm_a.out);
    REQUIRE( nm_a.exit_code == 0 );
    REQUIRE( nm_a.out.find("area_rect") != std::string::npos );
    REQUIRE( nm_a.out.find("perimeter_rect") != std::string::npos );

    std::filesystem::remove(so_path);
    std::filesystem::remove(a_path);
}

// ---------------------------------------------------------------------------
// KDI file generation
// ---------------------------------------------------------------------------

TEST_CASE("KDI: .kdi file generated alongside shared library", "[prod-lib][kdi][shared]") {
    std::string so_path;
    REQUIRE_NOTHROW(so_path = build_shared_library(R"SRC(
        module kdi::test::sharedlib;

        namespace kdi {
            namespace test {
                namespace sharedlib {
                    compute(x: int) : int {
                        return x * 2;
                    }
                }
            }
        }
    )SRC"));

    REQUIRE( std::filesystem::exists(so_path) );

    // A .kdi file must have been produced next to the .so
    auto kdi_p = kdi_path_for(so_path);
    INFO("Expected KDI path: " << kdi_p);
    REQUIRE( std::filesystem::exists(kdi_p) );
    REQUIRE( std::filesystem::file_size(kdi_p) > 0 );

    // Parse and validate the KDI file
    kdi::kdi_file kdi_file;
    REQUIRE_NOTHROW( kdi_file = kdi::kdi_read_cbor_file(kdi_p.string()) );

    // Schema version must match current KDI_SCHEMA constants
    REQUIRE( kdi_file.header.schema_major == kdi::KDI_SCHEMA_MAJOR );
    REQUIRE( kdi_file.header.schema_minor == kdi::KDI_SCHEMA_MINOR );

    // Module name must match
    REQUIRE( kdi_file.header.module_name == "kdi::test::sharedlib" );

    // Lib base must be derived correctly
    REQUIRE( kdi_file.header.lib_base == "kdi.test.sharedlib" );

    // Walk the namespace tree to find the 'compute' function
    // root_ns → kdi → test → sharedlib → functions
    bool found_compute = false;
    for (auto& ns1 : kdi_file.unit.root_ns.namespaces) {
        if (ns1.name != "kdi") continue;
        for (auto& ns2 : ns1.namespaces) {
            if (ns2.name != "test") continue;
            for (auto& ns3 : ns2.namespaces) {
                if (ns3.name != "sharedlib") continue;
                for (auto& fn : ns3.functions) {
                    if (fn.name == "compute") {
                        found_compute = true;
                        // Mangled name must be non-empty
                        REQUIRE_FALSE( fn.mangled_name.empty() );
                        // Return type: int (32-bit signed)
                        REQUIRE( std::holds_alternative<kdi::kdi_int_type>(fn.return_type.value) );
                        // One parameter: x: int
                        REQUIRE( fn.params.size() == 1 );
                        REQUIRE( fn.params[0].name == "x" );
                    }
                }
            }
        }
    }
    INFO("KDI root_ns.namespaces: " << kdi_file.unit.root_ns.namespaces.size());
    REQUIRE( found_compute );

    // kdi validate must report VALID
    auto val_result = kdi::kdi_validate(kdi_file);
    for (auto& e : val_result.errors) INFO("KDI validation error: " << e.path << ": " << e.message);
    REQUIRE( val_result.is_valid() );

    std::filesystem::remove(so_path);
    std::filesystem::remove(kdi_p);
}

TEST_CASE("KDI: .kdi file generated alongside static library", "[prod-lib][kdi][static]") {
    std::string a_path;
    REQUIRE_NOTHROW(a_path = build_static_library(R"SRC(
        module kdi::test::staticlib;

        namespace kdi {
            namespace test {
                namespace staticlib {
                    triple(x: int) : int {
                        return x * 3;
                    }
                }
            }
        }
    )SRC"));

    REQUIRE( std::filesystem::exists(a_path) );

    auto kdi_p = kdi_path_for(a_path);
    INFO("Expected KDI path: " << kdi_p);
    REQUIRE( std::filesystem::exists(kdi_p) );

    kdi::kdi_file kdi_file2;
    REQUIRE_NOTHROW( kdi_file2 = kdi::kdi_read_cbor_file(kdi_p.string()) );
    REQUIRE( kdi_file2.header.module_name == "kdi::test::staticlib" );
    REQUIRE( kdi_file2.header.schema_major == kdi::KDI_SCHEMA_MAJOR );
    REQUIRE( kdi_file2.header.schema_minor == kdi::KDI_SCHEMA_MINOR );

    // Find 'triple'
    bool found = false;
    for (auto& ns1 : kdi_file2.unit.root_ns.namespaces) {
        if (ns1.name != "kdi") continue;
        for (auto& ns2 : ns1.namespaces) {
            if (ns2.name != "test") continue;
            for (auto& ns3 : ns2.namespaces) {
                if (ns3.name != "staticlib") continue;
                for (auto& fn : ns3.functions) {
                    if (fn.name == "triple") { found = true; REQUIRE_FALSE(fn.mangled_name.empty()); }
                }
            }
        }
    }
    REQUIRE( found );

    std::filesystem::remove(a_path);
    std::filesystem::remove(kdi_p);
}

TEST_CASE("KDI: both-library pass produces a single .kdi keyed on .so", "[prod-lib][kdi][both]") {
    auto [so_path, a_path] = build_both_libraries(R"SRC(
        module kdi::test::bothlibs;

        namespace kdi {
            namespace test {
                namespace bothlibs {
                    halve(x: int) : int {
                        return x / 2;
                    }
                }
            }
        }
    )SRC");

    REQUIRE( std::filesystem::exists(so_path) );
    REQUIRE( std::filesystem::exists(a_path) );

    // KDI is keyed on the .so
    auto kdi_p = kdi_path_for(so_path);
    REQUIRE( std::filesystem::exists(kdi_p) );

    kdi::kdi_file kdi_file3;
    REQUIRE_NOTHROW( kdi_file3 = kdi::kdi_read_cbor_file(kdi_p.string()) );
    REQUIRE( kdi_file3.header.module_name == "kdi::test::bothlibs" );

    bool found = false;
    for (auto& ns1 : kdi_file3.unit.root_ns.namespaces) {
        if (ns1.name != "kdi") continue;
        for (auto& ns2 : ns1.namespaces) {
            if (ns2.name != "test") continue;
            for (auto& ns3 : ns2.namespaces) {
                if (ns3.name != "bothlibs") continue;
                for (auto& fn : ns3.functions) {
                    if (fn.name == "halve") { found = true; }
                }
            }
        }
    }
    REQUIRE( found );

    std::filesystem::remove(so_path);
    std::filesystem::remove(a_path);
    std::filesystem::remove(kdi_p);
}

// ---------------------------------------------------------------------------
// check-symbols: cross-check .kdi against the produced binary
// ---------------------------------------------------------------------------

TEST_CASE("check-symbols: .kdi vs .so — all symbols present", "[prod-lib][check-symbols][so]") {
    std::string so_path;
    REQUIRE_NOTHROW(so_path = build_shared_library(R"SRC(
        module chksym::sotest;

        namespace chksym {
            namespace sotest {
                multiply(a: int, b: int) : int {
                    return a * b;
                }
                subtract(a: int, b: int) : int {
                    return a - b;
                }
            }
        }
    )SRC"));

    REQUIRE( std::filesystem::exists(so_path) );
    auto kdi_p = kdi_path_for(so_path);
    REQUIRE( std::filesystem::exists(kdi_p) );

    kdi::kdi_file kdi_file;
    REQUIRE_NOTHROW( kdi_file = kdi::kdi_read_cbor_file(kdi_p.string()) );

    // Collect symbols from the .so and check
    std::set<std::string> binary_syms;
    REQUIRE_NOTHROW( binary_syms = kdi::kdi_collect_binary_symbols(so_path) );
    REQUIRE( !binary_syms.empty() );

    auto result = kdi::kdi_check_symbols(kdi_file, binary_syms);
    INFO( "Missing symbols:" );
    for (auto& m : result.missing) INFO( "  [" << m.context << "] " << m.mangled_name );
    REQUIRE( result.is_ok() );

    std::filesystem::remove(so_path);
    std::filesystem::remove(kdi_p);
}

TEST_CASE("check-symbols: .kdi vs .a — all symbols present", "[prod-lib][check-symbols][a]") {
    std::string a_path;
    REQUIRE_NOTHROW(a_path = build_static_library(R"SRC(
        module chksym::atest;

        namespace chksym {
            namespace atest {
                divide(a: int, b: int) : int {
                    return a / b;
                }
            }
        }
    )SRC"));

    REQUIRE( std::filesystem::exists(a_path) );
    auto kdi_p = kdi_path_for(a_path);
    REQUIRE( std::filesystem::exists(kdi_p) );

    kdi::kdi_file kdi_file;
    REQUIRE_NOTHROW( kdi_file = kdi::kdi_read_cbor_file(kdi_p.string()) );

    auto result = kdi::kdi_check_symbols(kdi_file, a_path);
    INFO( "Missing symbols:" );
    for (auto& m : result.missing) INFO( "  [" << m.context << "] " << m.mangled_name );
    REQUIRE( result.is_ok() );

    std::filesystem::remove(a_path);
    std::filesystem::remove(kdi_p);
}

TEST_CASE("check-symbols: convenience overload (path) works end-to-end", "[prod-lib][check-symbols][so]") {
    std::string so_path;
    REQUIRE_NOTHROW(so_path = build_shared_library(R"SRC(
        module chksym::conv;

        namespace chksym {
            namespace conv {
                negate(x: int) : int {
                    return 0 - x;
                }
            }
        }
    )SRC"));

    REQUIRE( std::filesystem::exists(so_path) );
    auto kdi_p = kdi_path_for(so_path);
    REQUIRE( std::filesystem::exists(kdi_p) );

    kdi::kdi_file kdi_file;
    REQUIRE_NOTHROW( kdi_file = kdi::kdi_read_cbor_file(kdi_p.string()) );

    // Use the convenience overload (passes binary path directly)
    kdi::kdi_symbol_check_result result;
    REQUIRE_NOTHROW( result = kdi::kdi_check_symbols(kdi_file, so_path) );
    INFO( "Missing symbols:" );
    for (auto& m : result.missing) INFO( "  [" << m.context << "] " << m.mangled_name );
    REQUIRE( result.is_ok() );

    std::filesystem::remove(so_path);
    std::filesystem::remove(kdi_p);
}

namespace {

void collect_kdi_aggregates(const kdi::kdi_aggregate& agg, std::vector<const kdi::kdi_aggregate*>& out) {
    out.push_back(&agg);
    for (const auto& nested : agg.nested) collect_kdi_aggregates(nested, out);
}

void collect_kdi_aggregates(const kdi::kdi_namespace& ns, std::vector<const kdi::kdi_aggregate*>& out) {
    for (const auto& agg : ns.aggregates) collect_kdi_aggregates(agg, out);
    for (const auto& child : ns.namespaces) collect_kdi_aggregates(child, out);
}

} // namespace

// A non-empty C2/D2 entry advertises a distinct exported base-subobject body:
// it must exist in the binary. CHECK is used so every missing variant is reported.
TEST_CASE("check-symbols: advertised constructor and destructor variants exist in the .so",
          "[prod-lib][check-symbols][so][ctor-variants]") {
    std::string so_path;
    REQUIRE_NOTHROW(so_path = build_shared_library(R"SRC(
        module chksym_variants;
        public:
        struct Counter {
            value : int;
            Counter() {}
            Counter(start : int) : value(start) {}
            ~Counter() {}
        }
        struct Host {
            marker : int;
            Host() {}
            ~Host() {}
            static struct Inner {
                value : int;
                Inner(start : int) : value(start) {}
                ~Inner() {}
            }
        }
    )SRC"));

    REQUIRE( std::filesystem::exists(so_path) );
    auto kdi_p = kdi_path_for(so_path);
    REQUIRE( std::filesystem::exists(kdi_p) );

    kdi::kdi_file kdi_file;
    REQUIRE_NOTHROW( kdi_file = kdi::kdi_read_cbor_file(kdi_p.string()) );
    std::set<std::string> binary_syms;
    REQUIRE_NOTHROW( binary_syms = kdi::kdi_collect_binary_symbols(so_path) );

    std::vector<const kdi::kdi_aggregate*> aggregates;
    collect_kdi_aggregates(kdi_file.unit.root_ns, aggregates);

    auto find_aggregate = [&](const std::string& name) -> const kdi::kdi_aggregate* {
        for (const auto* agg : aggregates) if (agg->name == name) return agg;
        return nullptr;
    };
    const auto* counter = find_aggregate("Counter");
    const auto* host = find_aggregate("Host");
    const auto* inner = find_aggregate("Inner");
    REQUIRE( counter );
    REQUIRE( host );
    REQUIRE( inner );
    CHECK( counter->constructors.size() >= 2 );
    CHECK( host->constructors.size() >= 1 );
    CHECK( inner->constructors.size() >= 1 );
    for (const auto* agg : {counter, host, inner}) {
        REQUIRE( agg->destructor );
        CHECK_FALSE( agg->destructor->is_compiler_generated );
    }

    for (const auto* agg : aggregates) {
        for (const auto& ctor : agg->constructors) {
            INFO( "constructor of " << agg->fq_name << " C1=" << ctor.mangled_name
                  << " C2=" << ctor.mangled_name_c2 );
            CHECK_FALSE( ctor.mangled_name.empty() );
            CHECK_FALSE( ctor.llvm_def.empty() );
            CHECK( binary_syms.count(ctor.mangled_name) == 1 );
            if (!ctor.mangled_name_c2.empty()) CHECK( binary_syms.count(ctor.mangled_name_c2) == 1 );
        }
        if (agg->destructor) {
            const auto& dtor = *agg->destructor;
            INFO( "destructor of " << agg->fq_name << " D1=" << dtor.mangled_name
                  << " D2=" << dtor.mangled_name_d2 );
            CHECK_FALSE( dtor.mangled_name.empty() );
            CHECK_FALSE( dtor.llvm_def.empty() );
            CHECK( binary_syms.count(dtor.mangled_name) == 1 );
            if (!dtor.mangled_name_d2.empty()) CHECK( binary_syms.count(dtor.mangled_name_d2) == 1 );
        }
    }

    auto result = kdi::kdi_check_symbols(kdi_file, binary_syms);
    std::string missing;
    for (auto& m : result.missing) missing += "\n  [" + m.context + "] " + m.mangled_name;
    INFO( "Missing symbols:" << missing );
    CHECK( result.is_ok() );

    auto validation = kdi::kdi_validate(kdi_file);
    std::string validation_errors;
    for (auto& e : validation.errors) validation_errors += "\n  " + e.path + ": " + e.message;
    INFO( "KDI validation errors:" << validation_errors );
    CHECK( validation.is_valid() );

    std::filesystem::remove(so_path);
    std::filesystem::remove(kdi_p);
}

// A class with a virtual-base closure advertises distinct, really exported base-object
// bodies; a class without one advertises none (C1/D1 serve both roles).
TEST_CASE("check-symbols: virtual-closure classes export base-object constructor and destructor bodies",
          "[prod-lib][check-symbols][so][ctor-variants][virtual-lifecycle]") {
    std::string so_path;
    REQUIRE_NOTHROW(so_path = build_shared_library(R"SRC(
        module chksym_virtual_variants;
        public:
        class Base {
        public:
            n : int;
            Base() : n(11) {}
            ~Base() {}
        }
        class Leaf : public Base {
        public:
            Leaf() : Base() {}
            ~Leaf() {}
        }
        class Sibling : public Base {
        public:
            Sibling() : Base() {}
            ~Sibling() {}
        }
        class Diamond : public Leaf, public Sibling {
        public:
            Diamond() : Base() {}
            ~Diamond() {}
        }
    )SRC"));
    REQUIRE( std::filesystem::exists(so_path) );
    auto kdi_p = kdi_path_for(so_path);
    REQUIRE( std::filesystem::exists(kdi_p) );

    kdi::kdi_file kdi_file;
    REQUIRE_NOTHROW( kdi_file = kdi::kdi_read_cbor_file(kdi_p.string()) );
    std::set<std::string> binary_syms;
    REQUIRE_NOTHROW( binary_syms = kdi::kdi_collect_binary_symbols(so_path) );

    std::vector<const kdi::kdi_aggregate*> aggregates;
    collect_kdi_aggregates(kdi_file.unit.root_ns, aggregates);
    auto find_aggregate = [&](const std::string& name) -> const kdi::kdi_aggregate* {
        for (const auto* agg : aggregates) if (agg->name == name) return agg;
        return nullptr;
    };

    const auto* base = find_aggregate("Base");
    REQUIRE( base );
    REQUIRE( !base->constructors.empty() );
    REQUIRE( base->destructor );
    for (const auto& ctor : base->constructors) CHECK( ctor.mangled_name_c2.empty() );
    CHECK( base->destructor->mangled_name_d2.empty() );

    for (const auto* name : {"Leaf", "Sibling", "Diamond"}) {
        const auto* agg = find_aggregate(name);
        INFO( "aggregate " << name );
        REQUIRE( agg );
        REQUIRE( !agg->constructors.empty() );
        for (const auto& ctor : agg->constructors) {
            INFO( "C1=" << ctor.mangled_name << " C2=" << ctor.mangled_name_c2 );
            CHECK_FALSE( ctor.mangled_name_c2.empty() );
            CHECK( ctor.mangled_name_c2 != ctor.mangled_name );
            CHECK( binary_syms.count(ctor.mangled_name_c2) == 1 );
        }
        REQUIRE( agg->destructor );
        INFO( "D1=" << agg->destructor->mangled_name << " D2=" << agg->destructor->mangled_name_d2 );
        CHECK_FALSE( agg->destructor->mangled_name_d2.empty() );
        CHECK( agg->destructor->mangled_name_d2 != agg->destructor->mangled_name );
        CHECK( binary_syms.count(agg->destructor->mangled_name_d2) == 1 );
    }

    auto result = kdi::kdi_check_symbols(kdi_file, binary_syms);
    CHECK( result.is_ok() );

    std::filesystem::remove(so_path);
    std::filesystem::remove(kdi_p);
}

