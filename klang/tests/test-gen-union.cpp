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

#include <catch2/catch_all.hpp>
#include <cstring>

#include "helpers.hpp"

using namespace k::model;
using namespace k::model::gen;
using namespace k::parse;
using namespace k::parse::ast;

extern "C" int __k_test_disarm_duplicate_union_field_owner(void* source, void* copy) {
    void* source_value = nullptr;
    void* copy_value = nullptr;
    std::memcpy(&source_value, source, sizeof(source_value));
    std::memcpy(&copy_value, copy, sizeof(copy_value));
    if (source_value && source_value == copy_value) {
        void* empty = nullptr;
        std::memcpy(copy, &empty, sizeof(empty));
        return 1;
    }
    return 0;
}

TEST_CASE("Union lifecycle rejects an imported constructor with unknown exception contract",
          "[gen][union][copy][import][exceptions][regression]") {
    TmpKdi library(R"K(
        module unionlegacy;
        public struct Payload {
            Payload() {}
            Payload(other: const Payload&) {}
            ~Payload() {}
        }
    )K", true);
    auto make_compiler = [&]() {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("unionlegacy", library.kdi_path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        return compiler;
    };
    const auto copy_union = R"K(
        module unionlegacy_consumer;
        import unionlegacy;
        union Storage { empty: byte; value: unionlegacy::Payload; }
        copy(value: const Storage&) { result: Storage = value; }
    )K";
    REQUIRE_NOTHROW(make_compiler()->parse_source("unionlegacy_known.k", copy_union, false, false));

    auto metadata = kdi::kdi_read_cbor_file(library.kdi_path);
    bool found_copy = false;
    for (auto& agg : metadata.unit.root_ns.aggregates) {
        if (agg.name != "Payload") continue;
        for (auto& ctor : agg.constructors) {
            if (!ctor.is_copy_constructor) continue;
            REQUIRE(ctor.throws_spec);
            ctor.throws_spec.reset();
            found_copy = true;
        }
    }
    REQUIRE(found_copy);
    REQUIRE(kdi::kdi_write_cbor_file(metadata, library.kdi_path));

    auto has_regeneration_diagnostic = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            return error.get_diagnostic().message.find("regenerate its KDI descriptor") != std::string::npos;
        }, "requires KDI descriptor regeneration");
    REQUIRE_THROWS_MATCHES(
        make_compiler()->parse_source("unionlegacy_unknown.k", copy_union, false, false),
        k::log::compiler_error, has_regeneration_diagnostic);
    REQUIRE_THROWS_MATCHES(make_compiler()->parse_source("unionlegacy_activation.k", R"K(
        module unionlegacy_activation;
        import unionlegacy;
        union Storage { empty: byte; value: unionlegacy::Payload; }
        make(value: const unionlegacy::Payload&) { result: Storage(value); }
    )K", false, false), k::log::compiler_error, has_regeneration_diagnostic);
    REQUIRE_NOTHROW(make_compiler()->parse_source("unionlegacy_ordinary.k", R"K(
        module unionlegacy_ordinary;
        import unionlegacy;
        copy(value: const unionlegacy::Payload&) { result: unionlegacy::Payload = value; }
    )K", false, false));
}

TEST_CASE("Union payload copies enforce checked constructor exceptions",
          "[gen][union][copy][exceptions][contract][regression]") {
    const std::string declarations = R"K(
        module union_checked_copy;
        class CopyError : public Exception {}
        struct Payload {
            Payload() {}
            Payload(other: const Payload&) throws(CopyError) {}
        }
        union Storage { empty: byte; value: Payload; }
    )K";
    auto compile = [&](const std::string& body) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source("union_checked_copy.k", declarations + body, false, false);
    };
    auto uncaught = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            return error.get_diagnostic().message.find("neither caught nor declared") != std::string::npos;
        }, "rejects an unhandled copy constructor exception");
    REQUIRE_NOTHROW(compile(R"K(
        copy(value: const Storage&) throws(CopyError) { result: Storage = value; }
        activate(value: const Payload&) throws(CopyError) { result: Storage(value); }
    )K"));
    REQUIRE_THROWS_MATCHES(compile(R"K(
        copy(value: const Storage&) throws() { result: Storage = value; }
    )K"), k::log::compiler_error, uncaught);
    REQUIRE_THROWS_MATCHES(compile(R"K(
        activate(value: const Payload&) throws() { result: Storage(value); }
    )K"), k::log::compiler_error, uncaught);
}

TEST_CASE("Union array assignment enforces the element copy exception contract only for cleanup-needing unions",
          "[gen][union][array][assign][copy][exceptions][contract][regression]") {
    const std::string declarations = R"K(
        module union_array_checked_copy;
        class CopyError : public Exception {}
        struct Payload {
            Payload() {}
            Payload(other: const Payload&) throws(CopyError) {}
            ~Payload() {}
        }
        union Storage { empty: byte; value: Payload; }
    )K";
    auto compile = [&](const std::string& body) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source("union_array_checked_copy.k", declarations + body, false, false);
    };
    auto uncaught = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            return error.get_diagnostic().message.find("neither caught nor declared") != std::string::npos;
        }, "rejects an unhandled array element copy exception");
    // Raw struct/int element arrays keep their untouched bit-copy path and add no diagnostic.
    REQUIRE_NOTHROW(compile(R"K(
        copy() throws(CopyError) { a: Storage[2]; b: Storage[2]; a = b; }
        rawStructs() throws() { a: Payload[2]; b: Payload[2]; a = b; }
        rawInts() throws() { a: int[2]; b: int[3]; a = b; }
    )K"));
    REQUIRE_THROWS_MATCHES(compile(R"K(
        copy() throws() { a: Storage[2]; b: Storage[2]; a = b; }
    )K"), k::log::compiler_error, uncaught);
}

TEST_CASE("Union array assignment rejects non-copyable alternatives at compile time",
          "[gen][union][array][assign][copy][regression]") {
    const std::string declarations = R"K(
        module union_array_copyability;
        g : int = 0;
        struct Pt {
            public x : int;
            public y : long;
            public r : int*;
            Pt() : x(0), y(0L), r(&g) {}
            Pt(a : int, b : long) : x(a), y(b), r(&g) {}
        }
        union M { n : int; p : Pt; }
        union MWithArray { n : int; p : Pt; a : int[2]; }
    )K";
    auto compile = [&](const std::string& body) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source("union_array_copyability.k", declarations + body, false, false);
    };
    auto not_copyable = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            const auto& msg = error.get_diagnostic().message;
            return msg.find("not copyable") != std::string::npos
                && msg.find("copy constructor") != std::string::npos;
        }, "rejects union with non-copyable alternative");

    // Without the unused sized-array alternative: must be a compile-time error
    REQUIRE_THROWS_MATCHES(compile(R"K(
        make() : M[2] {
            result : M[2];
            result[0].n = 7;
            result[1].p = Pt(6, 60L);
            return result;
        }
        main() : int { result : M[2]; result = make(); return 0; }
    )K"), k::log::compiler_error, not_copyable);

    // With the unused sized-array alternative: must also be a compile-time error
    // (same behavior regardless of inactive alternatives)
    REQUIRE_THROWS_MATCHES(compile(R"K(
        make() : MWithArray[2] {
            result : MWithArray[2];
            result[0].n = 7;
            result[1].p = Pt(6, 60L);
            return result;
        }
        main() : int { result : MWithArray[2]; result = make(); return 0; }
    )K"), k::log::compiler_error, not_copyable);

    // Adding a copy constructor makes both cases pass
    const std::string declarations_fixed = R"K(
        module union_array_copyability_fixed;
        g : int = 0;
        struct Pt {
            public x : int;
            public y : long;
            public r : int*;
            Pt() : x(0), y(0L), r(&g) {}
            Pt(a : int, b : long) : x(a), y(b), r(&g) {}
            Pt(other : const Pt&) : x(other.x), y(other.y), r(other.r) {}
        }
        union M { n : int; p : Pt; }
        union MWithArray { n : int; p : Pt; a : int[2]; }
    )K";
    auto compile_fixed = [&](const std::string& body) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source("union_array_copyability_fixed.k", declarations_fixed + body, false, false);
    };
    REQUIRE_NOTHROW(compile_fixed(R"K(
        make() : M[2] {
            result : M[2];
            result[0].n = 7;
            result[1].p = Pt(6, 60L);
            return result;
        }
        main() : int { result : M[2]; result = make(); return 0; }
    )K"));
    REQUIRE_NOTHROW(compile_fixed(R"K(
        make() : MWithArray[2] {
            result : MWithArray[2];
            result[0].n = 7;
            result[1].p = Pt(6, 60L);
            return result;
        }
        main() : int { result : MWithArray[2]; result = make(); return 0; }
    )K"));
}

TEST_CASE("Union copies respect const alternatives and unconstructed first payloads",
          "[gen][union][copy][const][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_const_alternative_copy;
        mutableCopies: int = 0;
        constCopies: int = 0;
        drops: int = 0;
        class Value {
        public:
            Value() {}
            Value(other: Value&) { ++mutableCopies; }
            Value(other: const Value&) { ++constCopies; }
            ~Value() { ++drops; }
        }
        union Frozen { const value: Value; number: int; }
        union Mutable { value: Value; number: int; }
        test(): int {
            mutableCopies = 0; constCopies = 0; drops = 0;
            {
                cold: Frozen;
                coldCopy: Frozen = cold;
                if (mutableCopies != 0 || constCopies != 0 || drops != 0) return -1;
                source: Value;
                frozen: Frozen(source);
                ordinary: Mutable(source);
                mutableCopies = 0; constCopies = 0;
                frozenCopy: Frozen = frozen;
                ordinaryCopy: Mutable = ordinary;
                if (mutableCopies != 1 || constCopies != 1 || drops != 0) return -2;
            }
            return drops == 5 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Union payload copies select the same constructor as an ordinary copy, whatever the call order",
          "[gen][union][copy][const][lifecycle][ranked-copy][template][regression]") {
    // The exact mutable member-template recipe beats the widening const copy for a mutable
    // source; a const source can only use the const copy. An actual 'new' of the payload
    // materializes the recipe, but the selection must not depend on it.
    const std::string prelude = R"K(
        genericCopies: int = 0;
        dedicated: int = 0;
        struct Payload {
            n: int;
            Payload() { n = 1; }
            Payload(other: const Payload&) { ++dedicated; n = other.n; }
            template<typename U> Payload(other: U&) { ++genericCopies; n = other.n; }
        }
        class Guarded {
        public:
            n: int;
            Guarded() { n = 1; }
            Guarded(other: const Guarded&) { ++dedicated; n = other.n; }
            template<typename U> Guarded(other: U&) { ++genericCopies; n = other.n; }
        }
        union Slot { empty: byte; value: Payload; }
        union GuardedSlot { empty: byte; value: Guarded; }
    )K";
    const std::string copies = R"K(
        mutableCopy(): int {
            s: Payload; a: Slot(s); genericCopies = 0; dedicated = 0;
            b: Slot = a;
            return genericCopies * 100 + dedicated;
        }
        constCopy(): int {
            s: Payload; a: Slot(s); genericCopies = 0; dedicated = 0;
            ro: const Slot& = a;
            b: Slot = ro;
            return genericCopies * 100 + dedicated;
        }
        mutableAssign(): int {
            s: Payload; a: Slot(s); b: Slot; genericCopies = 0; dedicated = 0;
            b = a;
            return genericCopies * 100 + dedicated;
        }
        guardedMutable(): int {
            g: Guarded; a: GuardedSlot(g); genericCopies = 0; dedicated = 0;
            b: GuardedSlot = a;
            return genericCopies * 100 + dedicated;
        }
        guardedConst(): int {
            g: Guarded; a: GuardedSlot(g); genericCopies = 0; dedicated = 0;
            ro: const GuardedSlot& = a;
            b: GuardedSlot = ro;
            return genericCopies * 100 + dedicated;
        }
    )K";
    const std::string materializing = R"K(
        warm(): int {
            genericCopies = 0; dedicated = 0;
            x: Payload; y: Guarded;
            p: Payload! = new Payload(x);
            q: Guarded! = new Guarded(y);
            return genericCopies * 100 + dedicated;
        }
    )K";
    const std::vector<std::pair<const char*, int>> expected{
        {"warm", 200}, {"mutableCopy", 100}, {"constCopy", 1}, {"mutableAssign", 100},
        {"guardedMutable", 100}, {"guardedConst", 1}};
    auto run_all = [&](const std::string& module_name, const std::string& functions) {
        auto jit = gen_jit("module " + module_name + ";\n" + prelude + functions);
        REQUIRE(jit);
        for (const auto& [name, value] : expected) {
            auto fn = jit->lookup_symbol<int (*)()>(name);
            REQUIRE(fn);
            INFO(name);
            CHECK(fn() == value);
        }
    };
    SECTION("the payload was materialized before the union copies") {
        run_all("union_ranked_payload_new_first", materializing + copies);
    }
    SECTION("the payload is materialized after the union copies") {
        run_all("union_ranked_payload_new_last", copies + materializing);
    }
}

TEST_CASE("A template payload is ready before a union copy selects its constructor",
          "[gen][union][copy][const][ranked-copy][template][regression]") {
    // The first use of the instantiated payload may be the union copy itself: the declared copies
    // of the specialization are synthesized before the copy is classified, not after.
    const std::string prelude = R"K(
        genericCopies: int = 0;
        dedicated: int = 0;
        template<typename T>
        struct Box {
            n: T;
            Box() { n = 1; }
            Box(other: const Box<T>&) { ++dedicated; n = other.n; }
            template<typename U> Box(other: U&) { ++genericCopies; n = other.n; }
        }
        union Slot { empty: byte; value: Box<int>; }
    )K";
    const std::string copies = R"K(
        mutableCopy(): int {
            a: Slot; genericCopies = 0; dedicated = 0;
            b: Slot = a;
            return genericCopies * 100 + dedicated;
        }
        constCopy(): int {
            a: Slot; genericCopies = 0; dedicated = 0;
            ro: const Slot& = a;
            b: Slot = ro;
            return genericCopies * 100 + dedicated;
        }
        activeMutable(): int {
            s: Box<int>; a: Slot(s); genericCopies = 0; dedicated = 0;
            b: Slot = a;
            return genericCopies * 100 + dedicated;
        }
        activeConst(): int {
            s: Box<int>; a: Slot(s); genericCopies = 0; dedicated = 0;
            ro: const Slot& = a;
            b: Slot = ro;
            return genericCopies * 100 + dedicated;
        }
    )K";
    const std::string materializing = R"K(
        warm(): int {
            genericCopies = 0; dedicated = 0;
            x: Box<int>;
            p: Box<int>! = new Box<int>(x);
            return genericCopies * 100 + dedicated;
        }
    )K";
    const std::vector<std::pair<const char*, int>> expected{
        {"warm", 100}, {"mutableCopy", 0}, {"constCopy", 0}, {"activeMutable", 100}, {"activeConst", 1}};
    auto run_all = [&](const std::string& module_name, const std::string& functions) {
        auto jit = gen_jit("module " + module_name + ";\n" + prelude + functions);
        REQUIRE(jit);
        for (const auto& [name, value] : expected) {
            auto fn = jit->lookup_symbol<int (*)()>(name);
            REQUIRE(fn);
            INFO(name);
            CHECK(fn() == value);
        }
    };
    SECTION("the instantiation is first reached by the union copies") {
        run_all("union_template_payload_ready_first", copies + materializing);
    }
    SECTION("the instantiation was materialized before the union copies") {
        run_all("union_template_payload_ready_last", materializing + copies);
    }
}

TEST_CASE("Union payload copies type only the selected, reachable and accessible recipe body",
          "[gen][union][copy][ranked-copy][template][access][error][regression]") {
    // The invalid body of a recipe is never typed unless a copy edge actually selects it
    // through an accessible constructor.
    SECTION("a declaration and a const-only copy never type the mutable recipe") {
        auto jit = gen_jit(R"K(
            module union_unused_invalid_recipe;
            class Payload {
            public:
                Payload() {}
                Payload(other: const Payload&) {}
                template<typename U> Payload(other: U&) { missingSymbol(); }
            }
            union Declared { empty: byte; value: Payload; }
            constOnly(): int {
                a: Declared;
                ro: const Declared& = a;
                b: Declared = ro;
                return 42;
            }
        )K");
        REQUIRE(jit);
        auto fn = jit->lookup_symbol<int (*)()>("constOnly");
        REQUIRE(fn);
        CHECK(fn() == 42);
    }
    SECTION("an inaccessible best recipe keeps the runtime copy failure and is never typed") {
        auto jit = gen_jit(R"K(
            module union_inaccessible_invalid_recipe;
            class Payload {
            public:
                Payload() {}
                Payload(other: const Payload&) {}
            private:
                template<typename U> Payload(other: U&) { missingSymbol(); }
            }
            union Storage { empty: byte; value: Payload; }
            test(): int {
                source: Payload;
                frozen: const Payload& = source;
                active: Storage(frozen);
                caught: bool = false;
                try { forbidden: Storage = active; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                return caught ? 42 : -1;
            }
        )K");
        REQUIRE(jit);
        auto fn = jit->lookup_symbol<int (*)()>("test");
        REQUIRE(fn);
        CHECK(fn() == 42);
    }
    SECTION("a selected accessible recipe body is fully diagnosed") {
        REQUIRE_THROWS(gen_jit_throws(R"K(
            module union_selected_invalid_recipe;
            class Payload {
            public:
                Payload() {}
                Payload(other: const Payload&) {}
                template<typename U> Payload(other: U&) { missingSymbol(); }
            }
            union Storage { empty: byte; value: Payload; }
            copy(source: Storage&): int { result: Storage = source; return 0; }
        )K"));
    }
}

TEST_CASE("Union array payload copies propagate a const element to every nested copy",
          "[gen][union][copy][array][const][ranked-copy][template][regression]") {
    const std::string prelude = R"K(
        genericCopies: int = 0;
        dedicated: int = 0;
        struct Payload {
            Payload() {}
            Payload(other: const Payload&) { ++dedicated; }
            template<typename U> Payload(other: U&) { ++genericCopies; }
        }
        union Frozen { empty: byte; items: const Payload[2]; }
        union Mutable { empty: byte; items: Payload[2]; }
        frozenCopies(): int {
            genericCopies = 0; dedicated = 0;
            source: const Payload[2];
            first: Frozen(source);
            second: Frozen = first;
            return genericCopies * 100 + dedicated;
        }
        mutableCopies(): int {
            genericCopies = 0; dedicated = 0;
            source: Payload[2];
            first: Mutable(source);
            second: Mutable = first;
            return genericCopies * 100 + dedicated;
        }
    )K";
    auto jit = gen_jit("module union_const_element_copies;\n" + prelude);
    REQUIRE(jit);
    auto frozen = jit->lookup_symbol<int (*)()>("frozenCopies");
    auto mutables = jit->lookup_symbol<int (*)()>("mutableCopies");
    REQUIRE(frozen);
    REQUIRE(mutables);
    // A const element is only ever read as const: the mutable recipe never runs.
    CHECK(frozen() == 4);
    CHECK(mutables() == 400);
}

TEST_CASE("A class payload is copied by a union only through a dedicated copy",
          "[gen][union][copy][class-copy][ranked-copy][template][regression]") {
    // A member-template specialization materialized by 'new' never makes a class copyable.
    REQUIRE_THROWS(gen_jit_throws(R"K(
        module union_generic_only_class_new_first;
        class Gen {
        public:
            Gen() {}
            template<typename U> Gen(other: U&) {}
        }
        union Slot { empty: byte; value: Gen; }
        run(): int {
            x: Gen;
            p: Gen! = new Gen(x);
            a: Slot;
            b: Slot = a;
            return 0;
        }
    )K"));
    REQUIRE_THROWS(gen_jit_throws(R"K(
        module union_generic_only_class;
        class Gen {
        public:
            Gen() {}
            template<typename U> Gen(other: U&) {}
        }
        union Slot { empty: byte; value: Gen; }
        run(): int { a: Slot; b: Slot = a; return 0; }
    )K"));
}

TEST_CASE("Union payload copies apply the exception contract of the selected recipe",
          "[gen][union][copy][exceptions][contract][ranked-copy][template][regression]") {
    const std::string declarations = R"K(
        class CopyError : public Exception {}
        struct Payload {
            Payload() {}
            Payload(other: const Payload&) {}
            template<typename U> Payload(other: U&) throws(CopyError) {}
        }
        union Storage { empty: byte; value: Payload; }
    )K";
    const std::string materializing = R"K(
        warm() throws(CopyError) { x: Payload; p: Payload! = new Payload(x); }
    )K";
    auto compile = [&](const std::string& source) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source("union_selected_recipe_contract.k", "module union_selected_recipe_contract;\n" + source,
                               false, false);
    };
    auto uncaught = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            return error.get_diagnostic().message.find("neither caught nor declared") != std::string::npos;
        }, "rejects an unhandled recipe exception");
    const std::string const_copy = "copyConst(value: const Storage&) throws() { result: Storage = value; }\n";
    const std::string mutable_copy = "copyMutable(value: Storage&) throws() { result: Storage = value; }\n";
    const std::string declared_copy = "copyMutable(value: Storage&) throws(CopyError) { result: Storage = value; }\n";
    SECTION("the const source selects the non-throwing dedicated copy") {
        REQUIRE_NOTHROW(compile(declarations + const_copy));
        REQUIRE_NOTHROW(compile(declarations + materializing + const_copy));
        REQUIRE_NOTHROW(compile(declarations + const_copy + materializing));
    }
    SECTION("the mutable source selects the throwing recipe whether it was materialized or not") {
        REQUIRE_THROWS_MATCHES(compile(declarations + mutable_copy), k::log::compiler_error, uncaught);
        REQUIRE_THROWS_MATCHES(compile(declarations + materializing + mutable_copy), k::log::compiler_error, uncaught);
        REQUIRE_THROWS_MATCHES(compile(declarations + mutable_copy + materializing), k::log::compiler_error, uncaught);
        REQUIRE_NOTHROW(compile(declarations + declared_copy));
    }
}

TEST_CASE("Const union alternatives copyable when all alternatives are copyable",
          "[gen][union][wrapper][nested][copy][const][owner][regression]") {
    auto jit = gen_jit(R"K(
        module union_const_alternative_copyable;
        copies: int = 0;
        class Resource {
        public:
            Resource() {}
        }
        class Key {
            owned: Resource!;
        public:
            Key(): owned(new Resource()) {}
            Key(other: Key&) { ++copies; }
            Key(other: const Key&) { ++copies; }
            ~Key() {}
        }
        union Storage { const key: Key; number: int; }
        test(): int {
            copies = 0;
            ordinary: Storage;
            ordinary.number = 42;
            copy: Storage = ordinary;
            return copy.number == 42 ? 42 : -1;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Const union alternatives reject deleted copy constructor at compile time",
          "[gen][union][wrapper][nested][copy][const][owner][regression]") {
    auto compile = [&](const std::string& src) -> bool {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        try {
            compiler->parse_source("test.k", src, false, false);
            return !compiler->has_compilation_error();
        } catch (...) {
            return false;
        }
    };

    // This should fail to compile: union has non-copyable alternative
    CHECK_FALSE(compile(R"K(
        module union_const_alternative_owner;
        class Resource {
        public:
            Resource() {}
        }
        class Key {
            owned: Resource!;
        public:
            Key(): owned(new Resource()) {}
            Key(other: Key&) {}
            Key(other: const Key&) -> delete;
        }
        union Storage { number: int; const key: Key; }
        test(): int {
            active: Storage;
            active.number = 42;
            forbidden: Storage = active;
            return 0;
        }
    )K"));
}

TEST_CASE("Throwing const alternative copies leave the destination inactive",
          "[gen][union][copy][const][exceptions][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_const_alternative_throw;
        fail: bool = false;
        mutableCopies: int = 0;
        constCopies: int = 0;
        drops: int = 0;
        class Value {
        public:
            Value() {}
            Value(other: Value&) { ++mutableCopies; }
            Value(other: const Value&) {
                if (fail) throw FatalError(925);
                ++constCopies;
            }
            ~Value() { ++drops; }
        }
        union Storage { const value: Value; number: int; }
        test(): int {
            fail = false; mutableCopies = 0; constCopies = 0; drops = 0;
            {
                source: Storage(Value());
                dest: Storage(Value());
                fail = true;
                code: int = 0;
                try { dest = source; }
                catch (error: FatalError&) { code = error.getCode(); }
                if (code != 925 || mutableCopies != 0 || constCopies != 0 || drops != 1)
                    return -1;
                if (dest.index() == Storage::Kind::value || dest.index() == Storage::Kind::number)
                    return -2;
                fail = false;
                dest = source;
                if (mutableCopies != 0 || constCopies != 1 || drops != 1) return -3;
            }
            return drops == 3 ? 42 : -4;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Union copy contracts consider both mutable and const alternatives",
          "[gen][union][wrapper][nested][copy][const][contract][regression]") {
    const std::string declarations = R"K(
        module union_const_alternative_contract;
        class CopyError : public Exception {}
        struct Payload {
            Payload() {}
            Payload(other: Payload&) {}
            Payload(other: const Payload&) throws(CopyError) {}
        }
        union Storage { mutableValue: Payload; const frozenValue: Payload; }
        struct Inner { data: Storage; }
        struct Outer { inner: Inner; }
    )K";
    auto compile = [&](const std::string& body) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source("union_const_contract.k", declarations + body, false, false);
    };
    auto uncaught = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            return error.get_diagnostic().message.find("neither caught nor declared") != std::string::npos;
        }, "rejects an unhandled const copy constructor exception");
    REQUIRE_NOTHROW(compile(R"K(
        copy(value: Storage&) throws(CopyError) { result: Storage = value; }
        copyWrapper(value: Outer&) throws(CopyError) { result: Outer = value; }
    )K"));
    REQUIRE_THROWS_MATCHES(compile(R"K(
        copy(value: Storage&) throws() { result: Storage = value; }
    )K"), k::log::compiler_error, uncaught);
    REQUIRE_THROWS_MATCHES(compile(R"K(
        copy(value: Outer&) throws() { result: Outer = value; }
    )K"), k::log::compiler_error, uncaught);
}

TEST_CASE("Scalar union wrappers copy only the active payload",
          "[gen][union][wrapper][copy][regression]") {
    auto jit = gen_jit(R"K(
        module scalar_union_wrapper_copy;
        copies: int = 0;
        constCopies: int = 0;
        drops: int = 0;
        class Value {
        public:
            number: int = 42;
            Value() {}
            Value(other: Value&) : number(other.number) { ++copies; }
            Value(other: const Value&) : number(other.number) { ++constCopies; }
            ~Value() { ++drops; }
        }
        union Storage { empty: byte; value: Value; }
        struct Wrapper { marker: int; data: Storage; }
        consume(value: Wrapper): int { return value.data.value.number; }
        test(): int {
            copies = 0; constCopies = 0; drops = 0;
            {
                source: Value;
                first: Wrapper;
                first.marker = 7;
                first.data = Storage(source);
                second: Wrapper = first;
                second = second;
                third: Wrapper;
                third = first;
                readonly: const Wrapper& = first;
                fourth: Wrapper = readonly;
                if (second.marker != 7 || third.marker != 7 || consume(first) != 42) return -1;
                if (copies != 4 || constCopies != 1 || drops != 1) return -2;
            }
            return drops == 6 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Scalar union wrapper assignment transfers a temporary owner",
          "[gen][union][wrapper][move][regression]") {
    auto jit = gen_jit(R"K(
        module scalar_union_wrapper_move;
        drops: int = 0;
        class Key {
        public:
            Key() {}
            ~Key() { ++drops; }
        }
        union Storage { number: int; key: Key!; }
        struct Wrapper {
            data: Storage;
            Wrapper(key: Key!) : data(key) {}
        }
        test(): int {
            drops = 0;
            {
                first: Wrapper(new Key());
                first = Wrapper(new Key());
                if (drops != 1) return -1;
            }
            return drops == 2 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Scalar union wrappers preserve explicit copy operations",
          "[gen][union][wrapper][copy][regression]") {
    auto jit = gen_jit(R"K(
        module scalar_union_wrapper_explicit;
        union Storage { number: int; }
        struct Wrapper {
            data: Storage;
            marker: int;
            Wrapper() {}
            Wrapper(other: Wrapper&) : data(other.data), marker(99) {}
            operator =(other: const Wrapper&): Wrapper& {
                marker = other.marker + 100;
                return this;
            }
        }
        test(): int {
            first: Wrapper;
            first.data.number = 7;
            first.marker = 3;
            second: Wrapper = first;
            third: Wrapper;
            third.data.number = 1;
            third = first;
            return second.data.number == 7 && second.marker == 99
                && third.data.number == 1 && third.marker == 103 ? 42 : -1;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Scalar union wrapper rejects a noncopyable active payload",
          "[gen][union][wrapper][copy][regression]") {
    auto jit = gen_jit(R"K(
        module scalar_union_wrapper_noncopyable;
        drops: int = 0;
        class Key {
        private:
            Key(other: const Key&) -> delete;
        public:
            Key() {}
            ~Key() { ++drops; }
        }
        union Storage { number: int; key: Key; }
        struct Wrapper { data: Storage; marker: int; }
        test(): int {
            drops = 0;
            {
                ordinary: Wrapper;
                ordinary.data.number = 42;
                copied: Wrapper = ordinary;
                if (copied.data.number != 42) return -1;
                owned: Wrapper;
                owned.data = Storage(Key());
                caught: bool = false;
                try { forbidden: Wrapper = owned; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught || drops != 0) return -2;
                caught = false;
                try { copied = owned; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught || drops != 0) return -3;
                copied.data.number = 19;
            }
            return drops == 1 ? 42 : -4;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("A throwing scalar union wrapper copy destroys only completed objects",
          "[gen][union][wrapper][copy][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module scalar_union_wrapper_throw;
        fail: bool = false;
        copies: int = 0;
        drops: int = 0;
        class Value {
        public:
            Value() {}
            Value(other: const Value&) {
                if (fail) throw FatalError(927);
                ++copies;
            }
            ~Value() { ++drops; }
        }
        union Storage { empty: byte; value: Value; }
        struct Wrapper { marker: int; data: Storage; }
        test(): int {
            fail = false; copies = 0; drops = 0;
            {
                source: Value;
                first: Wrapper;
                first.data = Storage(source);
                replacement: Wrapper;
                replacement.data = Storage(source);
                fail = true;
                code: int = 0;
                try { second: Wrapper = first; }
                catch (error: FatalError&) { code = error.getCode(); }
                if (code != 927 || copies != 2 || drops != 0) return -1;
                code = 0;
                try { replacement = first; }
                catch (error: FatalError&) { code = error.getCode(); }
                if (code != 927 || copies != 2 || drops != 1) return -2;
                replacement.data.empty = 1;
                fail = false;
            }
            return drops == 3 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Copying a default scalar union wrapper does not construct its first payload",
          "[gen][union][wrapper][copy][default][regression]") {
    auto jit = gen_jit(R"K(
        module scalar_union_wrapper_default;
        constructs: int = 0;
        drops: int = 0;
        struct Value {
            Value() { ++constructs; }
            Value(other: const Value&) { ++constructs; }
            ~Value() { ++drops; }
        }
        union Storage { value: Value; number: int; }
        struct Wrapper { data: Storage; marker: int; }
        test(): int {
            constructs = 0; drops = 0;
            {
                first: Wrapper;
                second: Wrapper = first;
                if (first.data.index() != 0 || second.data.index() != 0) return -1;
            }
            return constructs == 0 && drops == 0 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Scalar union wrapper copies enforce payload exception contracts",
          "[gen][union][wrapper][copy][exceptions][contract][regression]") {
    const std::string declarations = R"K(
        module scalar_union_wrapper_checked;
        class CopyError : public Exception {}
        struct Payload {
            Payload() {}
            Payload(other: const Payload&) throws(CopyError) {}
        }
        union Storage { empty: byte; value: Payload; }
        struct Wrapper { marker: int; data: Storage; }
        consume(value: Wrapper) {}
    )K";
    auto compile = [&](const std::string& body) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source("scalar_union_wrapper_checked.k", declarations + body, false, false);
    };
    auto uncaught = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            return error.get_diagnostic().message.find("neither caught nor declared") != std::string::npos;
        }, "rejects an unhandled payload copy exception");
    REQUIRE_NOTHROW(compile(R"K(
        copy(value: const Wrapper&) throws(CopyError) { result: Wrapper = value; }
        temporary(value: const Wrapper&) throws(CopyError) { result: Wrapper = Wrapper(value); }
        assign(dest: Wrapper&, value: const Wrapper&) throws(CopyError) { dest = value; }
        pass(value: const Wrapper&) throws(CopyError) { consume(value); }
        caught(value: const Wrapper&) throws() {
            try { result: Wrapper = value; } catch (error: CopyError&) {}
        }
    )K"));
    REQUIRE_THROWS_MATCHES(compile(R"K(
        copy(value: const Wrapper&) throws() { result: Wrapper = value; }
    )K"), k::log::compiler_error, uncaught);
    REQUIRE_THROWS_MATCHES(compile(R"K(
        temporary(value: const Wrapper&) throws() { result: Wrapper = Wrapper(value); }
    )K"), k::log::compiler_error, uncaught);
    REQUIRE_THROWS_MATCHES(compile(R"K(
        assign(dest: Wrapper&, value: const Wrapper&) throws() { dest = value; }
    )K"), k::log::compiler_error, uncaught);
    REQUIRE_THROWS_MATCHES(compile(R"K(
        pass(value: const Wrapper&) throws() { consume(value); }
    )K"), k::log::compiler_error, uncaught);
}

TEST_CASE("Nested scalar union wrappers preserve active copy and destruction",
          "[gen][union][wrapper][nested][copy][regression]") {
    auto jit = gen_jit(R"K(
        module nested_scalar_union_wrapper_copy;
        copies: int = 0;
        constCopies: int = 0;
        drops: int = 0;
        class Value {
        public:
            number: int = 42;
            Value() {}
            Value(other: Value&) : number(other.number) { ++copies; }
            Value(other: const Value&) : number(other.number) { ++constCopies; }
            ~Value() { ++drops; }
        }
        union Storage { empty: byte; value: Value; }
        struct Inner { data: Storage; marker: int; }
        struct Middle { inner: Inner; marker: int; }
        struct Outer { middle: Middle; marker: int; }
        consume(value: Outer): int { return value.middle.inner.data.value.number; }
        test(): int {
            copies = 0; constCopies = 0; drops = 0;
            {
                source: Value;
                first: Outer;
                first.middle.inner.data = Storage(source);
                first.middle.inner.marker = 7;
                first.middle.marker = 8;
                first.marker = 9;
                second: Outer = first;
                second = second;
                third: Outer;
                third = first;
                readonly: const Outer& = first;
                fourth: Outer = readonly;
                if (second.middle.inner.marker != 7 || third.middle.marker != 8
                    || fourth.marker != 9 || consume(first) != 42) return -1;
                if (copies != 4 || constCopies != 1 || drops != 1) return -2;
            }
            return drops == 6 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Nested scalar union wrappers reject noncopyable active payloads",
          "[gen][union][wrapper][nested][copy][regression]") {
    auto jit = gen_jit(R"K(
        module nested_scalar_union_wrapper_noncopyable;
        drops: int = 0;
        class Key {
        private:
            Key(other: const Key&) -> delete;
        public:
            Key() {}
            ~Key() { ++drops; }
        }
        union Storage { number: int; key: Key; }
        struct Inner { data: Storage; }
        struct Outer { inner: Inner; marker: int; }
        test(): int {
            drops = 0;
            {
                ordinary: Outer;
                ordinary.inner.data.number = 42;
                copied: Outer = ordinary;
                if (copied.inner.data.number != 42) return -1;
                owned: Outer;
                owned.inner.data = Storage(Key());
                caught: bool = false;
                try { forbidden: Outer = owned; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught || drops != 0) return -2;
                caught = false;
                try { copied = owned; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught || drops != 0) return -3;
                copied.inner.data.number = 19;
            }
            return drops == 1 ? 42 : -4;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Nested union wrappers preserve explicit inner copy operations",
          "[gen][union][wrapper][nested][copy][regression]") {
    auto jit = gen_jit(R"K(
        module nested_scalar_union_wrapper_explicit;
        union Storage { number: int; }
        struct Inner {
            data: Storage;
            marker: int;
            Inner() {}
            Inner(other: Inner&) : data(other.data), marker(99) {}
            operator =(other: const Inner&): Inner& {
                marker = other.marker + 100;
                return this;
            }
        }
        struct Outer {
            inner: Inner;
            Outer() {}
            Outer(other: Outer&) : inner(other.inner) {}
            operator =(other: const Outer&): Outer& {
                inner = other.inner;
                return this;
            }
        }
        test(): int {
            first: Outer;
            first.inner.data.number = 7;
            first.inner.marker = 3;
            second: Outer = first;
            third: Outer;
            third.inner.data.number = 1;
            third = first;
            return second.inner.data.number == 7 && second.inner.marker == 99
                && third.inner.data.number == 1 && third.inner.marker == 103 ? 42 : -1;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Nested scalar union wrappers transfer temporary owners",
          "[gen][union][wrapper][nested][move][regression]") {
    auto jit = gen_jit(R"K(
        module nested_scalar_union_wrapper_move;
        drops: int = 0;
        class Key {
        public:
            Key() {}
            ~Key() { ++drops; }
        }
        union Storage { number: int; key: Key!; }
        struct Inner {
            data: Storage;
            Inner(key: Key!) : data(key) {}
        }
        struct Outer {
            inner: Inner;
            Outer(key: Key!) : inner(key) {}
        }
        test(): int {
            drops = 0;
            {
                first: Outer(new Key());
                first = Outer(new Key());
                if (drops != 1) return -1;
            }
            return drops == 2 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Nested scalar union wrapper move cleans its temporary when replacement throws",
          "[gen][union][wrapper][nested][move][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module nested_scalar_union_wrapper_move_throw;
        oldDrops: int = 0;
        keyDrops: int = 0;
        class Old {
        public:
            Old() {}
            ~Old() { ++oldDrops; throw FatalError(929); }
        }
        class Key {
        public:
            Key() {}
            ~Key() { ++keyDrops; }
        }
        union Storage { empty: byte; old: Old; key: Key!; }
        struct Inner {
            data: Storage;
            Inner() {}
            Inner(key: Key!) : data(key) {}
        }
        struct Outer {
            inner: Inner;
            Outer() {}
            Outer(key: Key!) : inner(key) {}
        }
        test(): int {
            oldDrops = 0; keyDrops = 0;
            {
                target: Outer;
                target.inner.data = Storage(Old());
                caught: bool = false;
                try { target = Outer(new Key()); }
                catch (error: FatalError&) { caught = error.getCode() == 929; }
                if (!caught || oldDrops != 1 || keyDrops != 1) return -1;
            }
            return oldDrops == 1 && keyDrops == 1 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Nested scalar union wrapper copy unwinds without duplicate destruction",
          "[gen][union][wrapper][nested][copy][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module nested_scalar_union_wrapper_throw;
        fail: bool = false;
        copies: int = 0;
        drops: int = 0;
        class Value {
        public:
            Value() {}
            Value(other: const Value&) {
                if (fail) throw FatalError(928);
                ++copies;
            }
            ~Value() { ++drops; }
        }
        union Storage { empty: byte; value: Value; }
        struct Inner { data: Storage; marker: int; }
        struct Outer { marker: int; inner: Inner; }
        test(): int {
            fail = false; copies = 0; drops = 0;
            {
                source: Value;
                first: Outer;
                first.inner.data = Storage(source);
                replacement: Outer;
                replacement.inner.data = Storage(source);
                fail = true;
                code: int = 0;
                try { second: Outer = first; }
                catch (error: FatalError&) { code = error.getCode(); }
                if (code != 928 || copies != 2 || drops != 0) return -1;
                code = 0;
                try { replacement = first; }
                catch (error: FatalError&) { code = error.getCode(); }
                if (code != 928 || copies != 2 || drops != 1) return -2;
                replacement.inner.data.empty = 1;
                fail = false;
            }
            return drops == 3 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Nested scalar union wrapper retains the default unconstructed alternative",
          "[gen][union][wrapper][nested][copy][default][regression]") {
    auto jit = gen_jit(R"K(
        module nested_scalar_union_wrapper_default;
        constructs: int = 0;
        drops: int = 0;
        struct Value {
            Value() { ++constructs; }
            Value(other: const Value&) { ++constructs; }
            ~Value() { ++drops; }
        }
        union Storage { value: Value; number: int; }
        struct Inner { data: Storage; }
        struct Outer { inner: Inner; }
        test(): int {
            constructs = 0; drops = 0;
            {
                first: Outer;
                second: Outer = first;
                if (first.inner.data.index() != 0 || second.inner.data.index() != 0) return -1;
            }
            return constructs == 0 && drops == 0 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Scalar union wrapper prvalues are transferred without a payload copy",
          "[gen][union][wrapper][copy][const][ranked-copy][template][regression]") {
    // A prvalue wrapper is moved into its destination whether or not it registers a cleanup, so
    // only the explicit const copy runs and the invalid mutable recipe is never selected or typed.
    const std::string body = R"K(
        dedicated: int = 0;
        struct Payload {
            Payload() {}
            Payload(other: const Payload&) { ++dedicated; }
            template<typename U> Payload(other: U&) { missingSymbol(); }
        }
        union Storage { empty: byte; value: Payload; }
        struct WRAPPER { marker: int; data: Storage; DTOR }
        make(value: const WRAPPER&): WRAPPER { return WRAPPER(value); }
        consume(value: WRAPPER): int { return value.data.index(); }
        test(): int {
            source: Payload;
            frozen: const Payload& = source;
            holder: WRAPPER;
            holder.data = Storage(frozen);
            ro: const WRAPPER& = holder;
            before: int = dedicated;
            copy: WRAPPER = ro;
            if (dedicated - before != 1) return -1;
            before = dedicated;
            direct: WRAPPER = WRAPPER(ro);
            if (dedicated - before != 1) return -2;
            before = dedicated;
            assigned: WRAPPER;
            assigned = WRAPPER(ro);
            if (dedicated - before != 1) return -3;
            before = dedicated;
            returned: WRAPPER = make(ro);
            if (dedicated - before != 1) return -4;
            before = dedicated;
            if (consume(WRAPPER(ro)) != 1) return -5;
            if (dedicated - before != 1) return -6;
            return 42;
        }
    )K";
    auto instantiate = [&](const std::string& module_name, const std::string& wrapper,
                           const std::string& destructor) {
        std::string source = "module " + module_name + ";\n" + body;
        auto replace_all = [&](const std::string& from, const std::string& to) {
            for (size_t at = source.find(from); at != std::string::npos; at = source.find(from, at + to.size()))
                source.replace(at, from.size(), to);
        };
        replace_all("WRAPPER", wrapper);
        replace_all("DTOR", destructor);
        return source;
    };
    SECTION("a wrapper without a destructor has no registered temporary") {
        auto jit = gen_jit(instantiate("union_wrapper_prvalue_plain", "Plain", ""));
        REQUIRE(jit);
        auto fn = jit->lookup_symbol<int (*)()>("test");
        REQUIRE(fn);
        CHECK(fn() == 42);
    }
    SECTION("a wrapper with a destructor behaves identically") {
        auto jit = gen_jit(instantiate("union_wrapper_prvalue_owned", "Owned", "~Owned() {}"));
        REQUIRE(jit);
        auto fn = jit->lookup_symbol<int (*)()>("test");
        REQUIRE(fn);
        CHECK(fn() == 42);
    }
}

TEST_CASE("Nested scalar union wrapper copies enforce payload exception contracts",
          "[gen][union][wrapper][nested][copy][exceptions][contract][regression]") {
    const std::string declarations = R"K(
        module nested_scalar_union_wrapper_checked;
        class CopyError : public Exception {}
        struct Payload {
            Payload() {}
            Payload(other: const Payload&) throws(CopyError) {}
        }
        union Storage { empty: byte; value: Payload; }
        struct Inner { data: Storage; }
        struct Outer { inner: Inner; marker: int; }
        consume(value: Outer) {}
    )K";
    auto compile = [&](const std::string& body) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source("nested_scalar_union_wrapper_checked.k", declarations + body, false, false);
    };
    auto uncaught = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            return error.get_diagnostic().message.find("neither caught nor declared") != std::string::npos;
        }, "rejects an unhandled payload copy exception");
    REQUIRE_NOTHROW(compile(R"K(
        copy(value: const Outer&) throws(CopyError) { result: Outer = value; }
        temporary(value: const Outer&) throws(CopyError) { result: Outer = Outer(value); }
        assign(dest: Outer&, value: const Outer&) throws(CopyError) { dest = value; }
        pass(value: const Outer&) throws(CopyError) { consume(value); }
        caught(value: const Outer&) throws() {
            try { result: Outer = value; } catch (error: CopyError&) {}
        }
    )K"));
    REQUIRE_THROWS_MATCHES(compile(R"K(
        copy(value: const Outer&) throws() { result: Outer = value; }
    )K"), k::log::compiler_error, uncaught);
    REQUIRE_THROWS_MATCHES(compile(R"K(
        temporary(value: const Outer&) throws() { result: Outer = Outer(value); }
    )K"), k::log::compiler_error, uncaught);
    REQUIRE_THROWS_MATCHES(compile(R"K(
        assign(dest: Outer&, value: const Outer&) throws() { dest = value; }
    )K"), k::log::compiler_error, uncaught);
    REQUIRE_THROWS_MATCHES(compile(R"K(
        pass(value: const Outer&) throws() { consume(value); }
    )K"), k::log::compiler_error, uncaught);
}

TEST_CASE("Union owner alternatives transfer their source on construction",
          "[gen][union][lifecycle][owner][regression]") {
    auto jit = gen_jit(R"K(
        module union_owner_construct;
        drops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++drops; }
        }
        union Storage { empty: byte; value: Resource!; }
        test(): int {
            drops = 0;
            {
                first: Resource! = new Resource();
                second: Resource! = new Resource();
                a: Storage(first);
                b: Storage = Storage(second);
                if (first != null || second != null || drops != 0) return -1;
            }
            return drops == 2 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("A union temporary constructs a distinct union alternative",
          "[gen][union][construction][copy][regression]") {
    auto jit = gen_jit(R"K(
        module union_nested_value_construction;
        union Inner { number: int; }
        union Outer { empty: byte; value: Inner; }
        test(): int {
            original: Inner(42);
            outer: Outer = Outer(original);
            copied: Inner = outer.value;
            return outer.index() == 1 && copied.number == 42 ? 42 : -1;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Union local is not destroyed when unwinding before its declaration",
          "[gen][union][lifecycle][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module union_unreached_local;
        drops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++drops; }
        }
        union Storage { empty: byte; value: Resource; }
        fail() { throw FatalError(717); }
        test(): int {
            drops = 0;
            code: int = 0;
            try {
                fail();
                local: Storage(Resource());
            } catch (error: FatalError&) { code = error.getCode(); }
            return code == 717 && drops == 0 ? 42 : -1;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Union replacement unwinds incoming owners and temporaries",
          "[gen][union][lifecycle][exceptions][owner][regression]") {
    auto jit = gen_jit(R"K(
        module union_replacement_unwind;
        oldDrops: int = 0;
        newDrops: int = 0;
        class Old {
        public:
            Old() {}
            ~Old() { ++oldDrops; throw FatalError(718); }
        }
        class Incoming {
        public:
            Incoming() {}
            ~Incoming() { ++newDrops; }
        }
        union Storage { old: Old; owned: Incoming!; value: Incoming; }
        test(): int {
            oldDrops = 0; newDrops = 0;
            {
                first: Storage(Old());
                incoming: Incoming! = new Incoming();
                caught: bool = false;
                try { first.owned = incoming; }
                catch (error: FatalError&) { caught = error.getCode() == 718; }
                if (!caught || incoming != null || oldDrops != 1 || newDrops != 1) return -1;
                second: Storage(Old());
                caught = false;
                try { second.value = Incoming(); }
                catch (error: FatalError&) { caught = error.getCode() == 718; }
                if (!caught || oldDrops != 2 || newDrops != 2) return -2;
            }
            return oldDrops == 2 && newDrops == 2 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Union array cleanup continues after an element destructor throws",
          "[gen][union][lifecycle][array][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module union_array_unwind;
        nextId: int = 0;
        copies: int = 0;
        order: int = 0;
        fail: bool = false;
        class Item {
        public:
            id: int;
            Item() : id(nextId) { ++nextId; }
            Item(other: const Item&) : id(other.id) { ++copies; }
            ~Item() {
                order = order * 10 + id;
                if (fail && id == 1) throw FatalError(719);
            }
        }
        union Storage { empty: byte; items: Item[3]; }
        test(): int {
            nextId = 0; copies = 0; order = 0; fail = false;
            {
                source: Item[3];
                value: Storage(source);
                index: int = value.index();
                if (nextId != 3 || index != 1 || copies != 3) return -2;
                caught: bool = false;
                fail = true;
                try { value.empty = 1; }
                catch (error: FatalError&) { caught = error.getCode() == 719; }
                fail = false;
                if (!caught) return -3;
                if (order != 210) return -4;
            }
            return 42;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Union copy declares its failure constructor without an explicit error reference",
          "[gen][union][copy][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module union_copy_implicit_error;
        class Key {
        public:
            Key() {}
            Key(other: const Key&) -> delete;
            ~Key() {}
        }
        union Storage { number: int; key: Key; }
        test(): int {
            first: Storage;
            first.number = 42;
            second: Storage = first;
            return second.number;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Whole union copies dispatch the active copy constructor and handle self assignment",
          "[gen][union][copy][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_whole_copy;
        copies: int = 0;
        constCopies: int = 0;
        drops: int = 0;
        class Value {
        public:
            number: int = 42;
            Value() {}
            Value(other: Value&) : number(other.number) { ++copies; }
            Value(other: const Value&) : number(other.number) { ++constCopies; }
            ~Value() { ++drops; }
        }
        union Storage { empty: byte; value: Value; }
        consume(value: Storage): int { return value.value.number; }
        test(): int {
            copies = 0; constCopies = 0; drops = 0;
            {
                source: Value;
                first: Storage(source);
                second: Storage = first;
                second = second;
                readonly: const Storage& = first;
                third: Storage = readonly;
                fourth: Storage;
                fourth = first;
                if (consume(first) != 42) return -1;
                if (copies != 4 || constCopies != 1 || drops != 1) return -2;
            }
            return drops == 6 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Whole union rejects a noncopyable active payload with an unwinding error",
          "[gen][union][copy][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module union_whole_noncopyable;
        drops: int = 0;
        markerDrops: int = 0;
        class Key {
        private:
            handle: int* = null;
            Key(other: const Key&) -> delete;
        public:
            Key() {}
            ~Key() { ++drops; }
        }
        class Marker {
        public:
            Marker() {}
            ~Marker() { ++markerDrops; }
        }
        union Storage { number: int; key: Key; }
        consume(marker: Marker, value: Storage) {}
        test(): int {
            drops = 0; markerDrops = 0;
            {
                first: Storage;
                first.number = 42;
                second: Storage = first;
                if (second.number != 42) return -1;
                owned: Storage(Key());
                caught: bool = false;
                try { forbidden: Storage = owned; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught || drops != 0) return -2;
                caught = false;
                try { consume(Marker(), owned); }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught || drops != 0 || markerDrops != 1) return -4;
                caught = false;
                try { second = owned; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught || drops != 0) return -5;
                second.number = 19;
                if (second.number != 19) return -6;
            }
            return drops == 1 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Copying a default union does not construct or destroy its first payload",
          "[gen][union][copy][default][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_copy_default;
        constructs: int = 0;
        drops: int = 0;
        struct Value {
            Value() { ++constructs; }
            Value(other: const Value&) { ++constructs; }
            ~Value() { ++drops; }
        }
        union Storage { value: Value; number: int; }
        test(): int {
            constructs = 0; drops = 0;
            {
                first: Storage;
                second: Storage = first;
                if (first.index() != 0 || second.index() != 0) return -1;
            }
            return constructs == 0 && drops == 0 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Escaped reference mutation cleans up a default first union alternative",
          "[gen][union][reference][default][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_escaped_default_mutation;
        copies: int = 0;
        drops: int = 0;
        class Tracked {
        public:
            Tracked() {}
            Tracked(other: const Tracked&) { ++copies; }
            ~Tracked() { ++drops; }
        }
        union Inner { empty: int; value: Tracked; }
        union Outer { value: Inner; number: int; }
        borrow(value: Outer&): Inner& { return value.value; }
        test(): int {
            copies = 0; drops = 0;
            {
                source: Tracked;
                {
                    outer: Outer;
                    if (outer.index() != 0) return -1;
                    innerRef: Inner& = borrow(outer);
                    innerRef.value = source;
                    if (copies != 1 || drops != 0) return -2;
                    outer.number = 7;
                    if (drops != 1) return -3;
                }
            }
            return drops == 2 ? 42 : -4;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Escaped first struct owner is cleaned on union replacement and drop",
          "[gen][union][reference][default][struct][owner][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_escaped_default_struct_owner;
        constructs: int = 0;
        parentDrops: int = 0;
        resourceDrops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++resourceDrops; }
        }
        struct Payload {
            owned: Resource!;
            Payload() { ++constructs; }
            ~Payload() { ++parentDrops; }
        }
        union Storage { value: Payload; number: int; }
        borrow(value: Storage&): Payload& { return value.value; }
        install(value: Payload&) { value.owned = new Resource(); }
        test(): int {
            constructs = 0; parentDrops = 0; resourceDrops = 0;
            result: int = 0;
            {
                storage: Storage;
                install(borrow(storage));
                if (constructs != 0 || parentDrops != 0 || resourceDrops != 0) result = -1;
                storage.number = 7;
                if (constructs != 0 || parentDrops != 0 || resourceDrops != 1) result = -2;
            }
            if (constructs != 0 || parentDrops != 0 || resourceDrops != 1) result = -3;
            {
                storage: Storage;
                install(borrow(storage));
                if (constructs != 0 || parentDrops != 0 || resourceDrops != 1) result = -4;
            }
            if (constructs != 0 || parentDrops != 0 || resourceDrops != 2) result = -5;
            return result == 0 ? 42 : result;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Escaped first class owner is cleaned on union replacement and drop",
          "[gen][union][reference][default][class][owner][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_escaped_default_class_owner;
        constructs: int = 0;
        parentDrops: int = 0;
        resourceDrops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++resourceDrops; }
        }
        class Payload {
        public:
            owned: Resource!;
            Payload() { ++constructs; }
            ~Payload() { ++parentDrops; }
        }
        union Storage { value: Payload; number: int; }
        borrow(value: Storage&): Payload& { return value.value; }
        install(value: Payload&) { value.owned = new Resource(); }
        test(): int {
            constructs = 0; parentDrops = 0; resourceDrops = 0;
            result: int = 0;
            {
                storage: Storage;
                install(borrow(storage));
                if (constructs != 0 || parentDrops != 0 || resourceDrops != 0) result = -1;
                storage.number = 7;
                if (constructs != 0 || parentDrops != 0 || resourceDrops != 1) result = -2;
            }
            if (constructs != 0 || parentDrops != 0 || resourceDrops != 1) result = -3;
            {
                storage: Storage;
                install(borrow(storage));
                if (constructs != 0 || parentDrops != 0 || resourceDrops != 1) result = -4;
            }
            if (constructs != 0 || parentDrops != 0 || resourceDrops != 2) result = -5;
            return result == 0 ? 42 : result;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Copy rejects an escaped owner in a default first struct",
          "[gen][union][reference][default][struct][owner][copy][regression]") {
    auto jit = gen_jit(R"K(
        module union_escaped_default_struct_owner_copy;
        constructs: int = 0;
        parentDrops: int = 0;
        resourceDrops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++resourceDrops; }
        }
        struct Payload {
            owned: Resource!;
            Payload() { ++constructs; }
            ~Payload() { ++parentDrops; }
        }
        union Storage { value: Payload; number: int; }
        @ffi::Extern("C")
        __k_test_disarm_duplicate_union_field_owner(source: Resource!*, copy: Resource!*): int;
        borrow(value: Storage&): Payload& { return value.value; }
        install(value: Payload&) { value.owned = new Resource(); }
        test(): int {
            constructs = 0; parentDrops = 0; resourceDrops = 0;
            result: int = 0;
            {
                source: Storage;
                payload: Payload& = borrow(source);
                install(payload);
                caught: bool = false;
                try {
                    copy: Storage = source;
                    __k_test_disarm_duplicate_union_field_owner(&payload.owned, &copy.value.owned);
                    result = -1;
                }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught || payload.owned == null || constructs != 0 ||
                    parentDrops != 0 || resourceDrops != 0) result = -2;
                payload.owned = null;
                if (resourceDrops != 1) result = -3;
            }
            if (constructs != 0 || parentDrops != 0 || resourceDrops != 1) result = -4;
            return result == 0 ? 42 : result;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default aggregate owner cleanup continues after one destructor throws",
          "[gen][union][reference][default][struct][owner][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_owner_fields_throw;
        trace: int = 0;
        parentDrops: int = 0;
        struct Resource {
            id: int;
            Resource(value: int): id(value) {}
            ~Resource() {
                trace = trace * 10 + id;
                if (id == 2) throw FatalError(933);
            }
        }
        struct Payload {
            first: Resource!;
            second: Resource!;
            Payload() {}
            ~Payload() { ++parentDrops; }
        }
        union Storage { value: Payload; number: int; }
        borrow(value: Storage&): Payload& { return value.value; }
        install(value: Payload&) {
            value.first = new Resource(1);
            value.second = new Resource(2);
        }
        test(): int {
            trace = 0; parentDrops = 0;
            {
                storage: Storage;
                install(borrow(storage));
                caught: bool = false;
                try { storage.number = 7; }
                catch (error: FatalError&) { caught = error.getCode() == 933; }
                if (!caught || trace != 21 || parentDrops != 0) return -1;
                storage.number = 9;
            }
            return trace == 21 && parentDrops == 0 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default aggregate copies preserve scalar fields and owner self assignment",
          "[gen][union][reference][default][struct][owner][copy][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_owner_fields_self;
        drops: int = 0;
        parentDrops: int = 0;
        struct Resource { Resource() {} ~Resource() { ++drops; } }
        struct Payload {
            number: int;
            first: Resource!;
            second: Resource!;
            Payload() {}
            ~Payload() { ++parentDrops; }
        }
        union Storage { value: Payload; other: int; }
        borrow(value: Storage&): Payload& { return value.value; }
        test(): int {
            drops = 0; parentDrops = 0;
            {
                source: Storage;
                payload: Payload& = borrow(source);
                payload.number = 37;
                copy: Storage = source;
                if (copy.value.number != 37 || copy.value.first != null ||
                    copy.value.second != null) return -1;
                payload.second = new Resource();
                sourceRef: Storage& = source;
                source = sourceRef;
                if (payload.second == null || drops != 0 || parentDrops != 0) return -2;
                source.other = 7;
                if (drops != 1 || parentDrops != 0) return -3;
            }
            return drops == 1 && parentDrops == 0 ? 42 : -4;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default aggregate same alternative replacement cleans fields but not the parent",
          "[gen][union][reference][default][struct][owner][copy][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_owner_same_alternative;
        drops: int = 0;
        parentDrops: int = 0;
        copies: int = 0;
        struct Resource { Resource() {} ~Resource() { ++drops; } }
        struct Payload {
            owned: Resource!;
            Payload() { owned = new Resource(); }
            Payload(other: const Payload&) { owned = new Resource(); ++copies; }
            ~Payload() { ++parentDrops; }
        }
        union Storage { value: Payload; other: int; }
        borrow(value: Storage&): Payload& { return value.value; }
        test(): int {
            drops = 0; parentDrops = 0; copies = 0;
            {
                source: Payload;
                storage: Storage;
                payload: Payload& = borrow(storage);
                payload.owned = new Resource();
                storage.value = payload;
                if (drops != 0 || parentDrops != 0 || copies != 0 || payload.owned == null)
                    return -1;
                storage.value = source;
                if (drops != 1 || parentDrops != 0 || copies != 1 || storage.value.owned == null)
                    return -2;
                copied: Storage = storage;
                if (drops != 1 || parentDrops != 0 || copies != 2 || copied.value.owned == null)
                    return -3;
            }
            return drops == 4 && parentDrops == 3 && copies == 2 ? 42 : -4;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default aggregate copy rechecks owners after destination destruction",
          "[gen][union][reference][default][struct][owner][copy][reentrant][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_owner_copy_reentrant;
        drops: int = 0;
        parentDrops: int = 0;
        struct Resource { Resource() {} ~Resource() { ++drops; } }
        slot: Resource!* = null;
        struct Payload {
            owned: Resource!;
            Payload() {}
            ~Payload() { ++parentDrops; }
        }
        class Trigger {
        public:
            Trigger() {}
            Trigger(other: const Trigger&) -> default;
            ~Trigger() { if (slot != null) *slot = new Resource(); }
        }
        union Storage { value: Payload; trigger: Trigger; }
        @ffi::Extern("C")
        __k_test_disarm_duplicate_union_field_owner(source: Resource!*, copy: Resource!*): int;
        borrow(value: Storage&): Payload& { return value.value; }
        test(): int {
            drops = 0; parentDrops = 0;
            result: int = 0;
            {
                source: Storage;
                payload: Payload& = borrow(source);
                destination: Storage(Trigger());
                slot = &payload.owned;
                caught: bool = false;
                try {
                    destination = source;
                    __k_test_disarm_duplicate_union_field_owner(&payload.owned, &destination.value.owned);
                    result = -1;
                }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                slot = null;
                if (!caught || payload.owned == null || drops != 0 || parentDrops != 0) result = -2;
            }
            if (drops != 1 || parentDrops != 0) result = -3;
            return result == 0 ? 42 : result;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default aggregate copy redispatches a reentrantly changed source",
          "[gen][union][reference][default][struct][owner][copy][reentrant][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_copy_reentrant_tag;
        drops: int = 0;
        struct Resource { ~Resource() {} }
        struct Payload {
            owned: Resource!;
            Payload() {}
            ~Payload() {}
        }
        class Trigger {
        public:
            Trigger() {}
            Trigger(other: const Trigger&) -> default;
            ~Trigger() { rewriteSource(); }
        }
        union Storage { value: Payload; trigger: Trigger; number: int; }
        sourcePointer: Storage* = null;
        rewrite(value: Storage&) { value.number = 33; }
        rewriteSource() {
            if (sourcePointer != null) { ++drops; rewrite(*sourcePointer); }
        }
        test(): int {
            drops = 0;
            result: int = 0;
            {
                source: Storage;
                destination: Storage(Trigger());
                sourcePointer = &source;
                destination = source;
                sourcePointer = null;
                if (drops != 1 || source.index() != 2 || destination.index() != 2)
                    result = -1;
                else if (destination.number != 33) result = -2;
            }
            return result == 0 && drops == 1 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Union copy reads reentrantly changed default fields without reevaluating source",
          "[gen][union][copy][default][reentrant][regression]") {
    auto jit = gen_jit(R"K(
        module union_copy_reentrant_field;
        drops: int = 0;
        parentDrops: int = 0;
        evaluations: int = 0;
        field: int* = null;
        struct Payload {
            number: int;
            Payload() {}
            ~Payload() { ++parentDrops; }
        }
        class Trigger {
        public:
            Trigger() {}
            Trigger(other: const Trigger&) -> default;
            ~Trigger() {
                if (field != null) { ++drops; *field = 37; }
            }
        }
        union Storage { value: Payload; trigger: Trigger; }
        sourcePointer: Storage* = null;
        getSource(): Storage& { ++evaluations; return *sourcePointer; }
        test(): int {
            drops = 0; parentDrops = 0; evaluations = 0;
            {
                source: Storage;
                destination: Storage(Trigger());
                field = &source.value.number;
                sourcePointer = &source;
                destination = getSource();
                field = null; sourcePointer = null;
                if (drops != 1 || evaluations != 1 || parentDrops != 0 ||
                    source.value.number != 37 || destination.value.number != 37) return -1;
                destination = destination;
                copy: Storage = destination;
                if (copy.value.number != 37 || drops != 1 || parentDrops != 0) return -2;
            }
            return drops == 1 && parentDrops == 0 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Union copy redispatches when the first source payload becomes live",
          "[gen][union][copy][default][lifecycle][reentrant][regression]") {
    auto jit = gen_jit(R"K(
        module union_copy_reentrant_lifecycle;
        copies: int = 0;
        payloadDrops: int = 0;
        triggerDrops: int = 0;
        struct Payload {
            number: int;
            Payload(value: int): number(value) {}
            Payload(other: const Payload&): number(other.number) { ++copies; }
            ~Payload() { ++payloadDrops; }
        }
        class Trigger {
        public:
            Trigger() {}
            Trigger(other: const Trigger&) -> default;
            ~Trigger() { replaceSource(); }
        }
        union Storage { value: Payload; trigger: Trigger; }
        sourcePointer: Storage* = null;
        seedPointer: Payload* = null;
        activate(value: Storage&, seed: Payload&) { value.value = seed; }
        replaceSource() {
            if (sourcePointer != null) {
                ++triggerDrops;
                activate(*sourcePointer, *seedPointer);
            }
        }
        test(): int {
            copies = 0; payloadDrops = 0; triggerDrops = 0;
            {
                seed: Payload(33);
                source: Storage;
                destination: Storage(Trigger());
                sourcePointer = &source; seedPointer = &seed;
                destination = source;
                sourcePointer = null; seedPointer = null;
                if (copies != 2 || payloadDrops != 0 || triggerDrops != 1 ||
                    source.value.number != 33 || destination.value.number != 33) return -1;
                destination = destination;
                if (copies != 2 || payloadDrops != 0 || triggerDrops != 1) return -2;
            }
            return copies == 2 && payloadDrops == 3 && triggerDrops == 1 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Inherited union copy redispatches a reentrantly changed source",
          "[gen][union][inheritance][copy][reentrant][regression]") {
    auto jit = gen_jit(R"K(
        module union_copy_reentrant_inherited;
        drops: int = 0;
        class Trigger {
        public:
            Trigger() {}
            Trigger(other: const Trigger&) -> default;
            ~Trigger() { replaceSource(); }
        }
        union Base { number: int; intermediate: byte; trigger: Trigger; }
        union Derived : Base { special: int; }
        sourcePointer: Derived* = null;
        activate(value: Derived&) { value.special = 33; }
        replaceSource() {
            if (sourcePointer != null) { ++drops; activate(*sourcePointer); }
        }
        test(): int {
            drops = 0;
            {
                source: Derived;
                source.intermediate = 7;
                destination: Derived(Trigger());
                sourcePointer = &source;
                destination = source;
                sourcePointer = null;
                if (drops != 1 || source.index() != 3 || destination.index() != 3)
                    return -1;
                if (destination.special != 33) return -2;
                destination = destination;
                if (drops != 1 || destination.special != 33) return -3;
            }
            return drops == 1 ? 42 : -4;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Cross-alternative union assignment stages the source before replacement cleanup",
          "[gen][union][assignment][cross-alternative][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_cross_alternative_assignment;
        class Buffer {
        public:
            number: int;
            Buffer() : number(40) {}
            Buffer(other: const Buffer&) : number(other.number) {}
            ~Buffer() { number = -99; }
        }
        union Storage { first: Buffer; second: Buffer; }
        test(): int {
            u: Storage;
            u.second.number = 41;
            u.first = u.second;
            return u.first.number;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 41);
}

TEST_CASE("Cross-alternative union array assignment stages the source array",
          "[gen][union][assignment][cross-alternative][array][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_cross_alternative_array_assignment;
        union Storage { left: int[2]; right: int[2]; }
        test(): int {
            u: Storage;
            source: int[2]{10, 12};
            u.left = #source;
            u.right = u.left;
            return u.right[0] + u.right[1];
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 22);
}

TEST_CASE("Escaped default union cleanup clears staged slots and reactivated alternatives",
          "[gen][union][default][cleanup][reentrant][exceptions][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_cleanup_reactivation;
        drops: int = 0;
        class CleanupResource {
        public:
            id: int;
            CleanupResource(i: int) : id(i) {}
            ~CleanupResource() {
                ++drops;
                if (id == 1 && target != null) {
                    (*target).owned = new CleanupResource(2);
                }
            }
        }
        struct CleanupPair { first: CleanupResource!; second: CleanupResource!; }
        union CleanupTarget { pair: CleanupPair; owned: CleanupResource!; }
        target: CleanupTarget* = null;
        test(): int {
            drops = 0;
            {
                u: CleanupTarget;
                target = &u;
                pair: CleanupPair& = u.pair;
                pair.first = new CleanupResource(1);
                pair.second = new CleanupResource(3);
            }
            target = null;
            return drops == 3 ? 42 : -drops;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Throwing destination cleanup leaves union copy inactive",
          "[gen][union][copy][exceptions][reentrant][regression]") {
    auto jit = gen_jit(R"K(
        module union_copy_reentrant_throw;
        drops: int = 0;
        class Trigger {
        public:
            Trigger() {}
            Trigger(other: const Trigger&) -> default;
            ~Trigger() { replaceAndFail(); }
        }
        union Storage { number: int; trigger: Trigger; }
        sourcePointer: Storage* = null;
        rewrite(value: Storage&) { value.number = 33; }
        replaceAndFail() {
            if (sourcePointer != null) {
                ++drops;
                rewrite(*sourcePointer);
                throw FatalError(934);
            }
        }
        test(): int {
            drops = 0;
            {
                source: Storage;
                source.number = 5;
                destination: Storage(Trigger());
                sourcePointer = &source;
                caught: bool = false;
                try { destination = source; }
                catch (error: FatalError&) { caught = error.getCode() == 934; }
                sourcePointer = null;
                if (!caught || drops != 1 || source.number != 33) return -1;
                destination.number = 9;
                destination = source;
                if (drops != 1 || destination.number != 33) return -2;
            }
            return drops == 1 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default nested union aliases preserve copy and replacement lifetimes",
          "[gen][union][reference][default][copy][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_nested_default_copy;
        constructs: int = 0;
        copies: int = 0;
        drops: int = 0;
        class Tracked {
        public:
            Tracked() { ++constructs; }
            Tracked(other: const Tracked&) { ++copies; }
            ~Tracked() { ++drops; }
        }
        union Inner { empty: int; value: Tracked; }
        union Middle { value: Inner; number: int; }
        union Outer { value: Middle; number: int; }
        borrow(value: Outer&): Inner& { return value.value.value; }
        test(): int {
            constructs = 0; copies = 0; drops = 0;
            {
                source: Tracked;
                outer: Outer;
                emptyCopy: Outer = outer;
                innerRef: Inner& = borrow(outer);
                if (innerRef.empty != 0 || constructs != 1 || copies != 0) return -1;
                innerRef.value = source;
                copied: Outer = outer;
                if (copies != 2 || drops != 0) return -2;
                copied.number = 1;
                if (drops != 1) return -3;
                replacement: Middle;
                replacement.number = 17;
                outer.value = outer.value;
                if (drops != 1) return -4;
                outer.value = replacement;
                if (drops != 2 || outer.value.number != 17) return -5;
            }
            return constructs == 1 && copies == 2 && drops == 3 ? 42 : -6;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default nested union alias preserves ownership on failed copy",
          "[gen][union][reference][default][copy][owner][regression]") {
    auto jit = gen_jit(R"K(
        module union_nested_default_owner_copy;
        drops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++drops; }
        }
        union Inner { empty: int; owned: Resource!; }
        union Outer { value: Inner; number: int; }
        borrow(value: Outer&): Inner& { return value.value; }
        test(): int {
            drops = 0;
            {
                outer: Outer;
                emptyCopy: Outer = outer;
                innerRef: Inner& = borrow(outer);
                innerRef.owned = new Resource();
                caught: bool = false;
                try { forbidden: Outer = outer; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught || drops != 0) return -1;
                outer.number = 7;
                if (drops != 1) return -2;
            }
            return drops == 1 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default nested union aliases leave failed transitions inactive",
          "[gen][union][reference][default][exceptions][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_nested_default_throw;
        fail: bool = false;
        drops: int = 0;
        class Tracked {
        public:
            Tracked() {}
            Tracked(other: const Tracked&) {
                if (fail) throw FatalError(921);
            }
            operator=(other: const Tracked&): Tracked& { return this; }
            ~Tracked() { ++drops; }
        }
        union Inner { empty: int; first: Tracked; second: Tracked; }
        union Outer { value: Inner; number: int; }
        borrow(value: Outer&): Inner& { return value.value; }
        test(): int {
            fail = false; drops = 0;
            {
                source: Tracked;
                outer: Outer;
                innerRef: Inner& = borrow(outer);
                innerRef.first = source;
                fail = true;
                caught: bool = false;
                try { copied: Outer = outer; }
                catch (error: FatalError&) { caught = error.getCode() == 921; }
                if (!caught || drops != 0) return -1;
                caught = false;
                try { innerRef.second = source; }
                catch (error: FatalError&) { caught = error.getCode() == 921; }
                if (!caught) return -2;
                if (drops != 1) return -3;
                if (outer.value.index() == Inner::Kind::first ||
                    outer.value.index() == Inner::Kind::second) return -4;
                outer.number = 7;
                if (drops != 1) return -5;
            }
            return drops == 2 ? 42 : -6;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default nested union retains its payload when RHS evaluation throws",
          "[gen][union][reference][default][exceptions][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_nested_default_rhs_throw;
        fail: bool = false;
        drops: int = 0;
        class Tracked {
        public:
            Tracked() {}
            Tracked(other: const Tracked&) {
                if (fail) throw FatalError(923);
            }
            ~Tracked() { ++drops; }
        }
        union Inner { empty: int; first: Tracked; second: Tracked; }
        union Outer { value: Inner; number: int; }
        borrow(value: Outer&): Inner& { return value.value; }
        test(): int {
            fail = false; drops = 0;
            {
                source: Tracked;
                outer: Outer;
                innerRef: Inner& = borrow(outer);
                innerRef.first = source;
                fail = true;
                caught: bool = false;
                try { innerRef.second = source; }
                catch (error: FatalError&) { caught = error.getCode() == 923; }
                if (!caught) return -1;
                if (drops != 0 || outer.value.index() != Inner::Kind::first) return -2;
                outer.number = 7;
                if (drops != 1) return -3;
            }
            return drops == 2 ? 42 : -4;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Nested union activation enforces the selected copy exception contract",
          "[gen][union][reference][exceptions][contract][regression]") {
    const std::string declarations = R"K(
        module union_nested_activation_contract;
        class CopyError : public Exception {}
        class Payload {
        public:
            Payload() {}
            Payload(other: const Payload&) throws(CopyError) {}
            operator=(other: const Payload&): Payload& { return this; }
        }
        union Inner { empty: int; value: Payload; }
        union Outer { value: Inner; number: int; }
    )K";
    auto compile = [&](const std::string& body) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        compiler->parse_source("union_nested_activation_contract.k", declarations + body, false, false);
    };
    auto uncaught = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            return error.get_diagnostic().message.find("neither caught nor declared") != std::string::npos;
        }, "rejects an unhandled copy constructor exception");
    REQUIRE_NOTHROW(compile(R"K(
        activate(outer: Outer&, value: const Payload&) throws(CopyError) {
            innerRef: Inner& = outer.value;
            innerRef.value = value;
        }
    )K"));
    REQUIRE_THROWS_MATCHES(compile(R"K(
        activate(outer: Outer&, value: const Payload&) throws() {
            innerRef: Inner& = outer.value;
            innerRef.value = value;
        }
    )K"), k::log::compiler_error, uncaught);
}

TEST_CASE("Default nested union cleanup disarms before a throwing destructor",
          "[gen][union][reference][default][exceptions][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_nested_default_throwing_drop;
        failDrop: bool = false;
        drops: int = 0;
        class Tracked {
        public:
            Tracked() {}
            Tracked(other: const Tracked&) {}
            ~Tracked() {
                ++drops;
                if (failDrop) throw FatalError(922);
            }
        }
        union Inner { empty: int; value: Tracked; }
        union Outer { value: Inner; number: int; }
        borrow(value: Outer&): Inner& { return value.value; }
        test(): int {
            failDrop = false; drops = 0;
            {
                source: Tracked;
                outer: Outer;
                innerRef: Inner& = borrow(outer);
                innerRef.value = source;
                failDrop = true;
                caught: bool = false;
                try { outer.number = 7; }
                catch (error: FatalError&) { caught = error.getCode() == 922; }
                failDrop = false;
                if (!caught || drops != 1) return -1;
                outer.number = 8;
                if (drops != 1) return -2;
            }
            return drops == 2 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Borrowing a default nested class alternative does not construct it",
          "[gen][union][reference][default][class][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_nested_default_class_borrow;
        constructs: int = 0;
        drops: int = 0;
        class Tracked {
        public:
            Tracked() { ++constructs; }
            Tracked(other: const Tracked&) { ++constructs; }
            ~Tracked() { ++drops; }
        }
        union Inner { value: Tracked; number: int; }
        union Outer { value: Inner; number: int; }
        borrow(value: Outer&): Inner& { return value.value; }
        test(): int {
            constructs = 0; drops = 0;
            {
                outer: Outer;
                innerRef: Inner& = borrow(outer);
                valueRef: Tracked& = innerRef.value;
                copied: Outer = outer;
                if (outer.index() != 0 || constructs != 0 || drops != 0) return -1;
            }
            return constructs == 0 && drops == 0 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("First nested class alternatives activate and copy through escaped references",
          "[gen][union][nested-default-expanded][class][copy][regression]") {
    auto jit = gen_jit(R"K(
        module union_expanded_default_class;
        constructs: int = 0;
        copies: int = 0;
        drops: int = 0;
        class Value {
        public:
            Value() { ++constructs; }
            Value(other: const Value&) { ++copies; }
            operator=(other: const Value&): Value& { return this; }
            ~Value() { ++drops; }
        }
        union Inner { value: Value; number: int; }
        union Middle { value: Inner; number: int; }
        union Outer { value: Middle; number: int; }
        borrow(value: Outer&): Inner& { return value.value.value; }
        test(): int {
            constructs = 0; copies = 0; drops = 0;
            {
                cold: Outer;
                coldCopy: Outer = cold;
                innerRef: Inner& = borrow(cold);
                valueRef: Value& = innerRef.value;
                if (constructs != 0 || copies != 0 || drops != 0) return -1;
                source: Value;
                innerRef.value = source;
                copied: Outer = cold;
                readonly: const Outer& = cold;
                constCopy: Outer = readonly;
                if (constructs != 1 || copies != 3 || drops != 0) return -2;
                cold.number = 1;
                if (drops != 1) return -3;
            }
            return constructs == 1 && copies == 3 && drops == 4 ? 42 : -4;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("First nested owner alternatives preserve default copies and reject live owners",
          "[gen][union][nested-default-expanded][owner][copy][regression]") {
    auto jit = gen_jit(R"K(
        module union_expanded_default_owner;
        drops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++drops; }
        }
        union Inner { owned: Resource!; number: int; }
        union Middle { value: Inner; number: int; }
        union Outer { value: Middle; number: int; }
        borrow(value: Outer&): Resource!& { return value.value.value.owned; }
        test(): int {
            drops = 0;
            {
                outer: Outer;
                copied: Outer = outer;
                readonly: const Outer& = outer;
                constCopy: Outer = readonly;
                if (copied.value.value.owned != null || drops != 0) return -1;
                standalone: Inner;
                caught: bool = false;
                try { directCopy: Inner = standalone; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught) return -2;
                ownerRef: Resource!& = borrow(outer);
                ownerRef = new Resource();
                caught = false;
                try { forbidden: Outer = outer; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught || drops != 0 || ownerRef == null) return -3;
                outer.value.value.owned = new Resource();
                if (drops != 1) return -4;
                outer.number = 7;
                if (drops != 2) return -5;
                liveNull: Outer;
                liveNull.value.value.owned = null;
                caught = false;
                try { forbiddenNull: Outer = liveNull; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught) return -6;
            }
            return drops == 2 ? 42 : -7;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("First nested class copies preserve the source on a throwing copy",
          "[gen][union][nested-default-expanded][class][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module union_expanded_default_class_throw;
        fail: bool = false;
        drops: int = 0;
        class Value {
        public:
            Value() {}
            Value(other: const Value&) { if (fail) throw FatalError(921); }
            operator=(other: const Value&): Value& { return this; }
            ~Value() { ++drops; }
        }
        union Inner { value: Value; number: int; }
        union Outer { value: Inner; number: int; }
        test(): int {
            fail = false; drops = 0;
            {
                source: Value;
                outer: Outer;
                outer.value.value = source;
                fail = true;
                caught: bool = false;
                try { copied: Outer = outer; }
                catch (error: FatalError&) { caught = error.getCode() == 921; }
                fail = false;
                if (!caught || drops != 0 || outer.value.index() != Inner::Kind::value) return -1;
                outer.number = 7;
                if (drops != 1) return -2;
            }
            return drops == 2 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Indirect first nested owner cleanup disarms before throwing",
          "[gen][union][nested-default-expanded][owner][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module union_expanded_default_owner_throw;
        fail: bool = false;
        drops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++drops; if (fail) throw FatalError(922); }
        }
        union Inner { owned: Resource!; number: int; }
        union Outer { value: Inner; number: int; }
        borrow(value: Outer&): Resource!& { return value.value.owned; }
        test(): int {
            fail = false; drops = 0;
            {
                outer: Outer;
                ownerRef: Resource!& = borrow(outer);
                ownerRef = new Resource();
                fail = true;
                caught: bool = false;
                try { outer.number = 7; }
                catch (error: FatalError&) { caught = error.getCode() == 922; }
                fail = false;
                if (!caught || drops != 1) return -1;
                outer.number = 8;
                if (drops != 1) return -2;
            }
            return drops == 1 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("First nested callable alternatives preserve empty defaults and drop live closures",
          "[gen][union][nested-default-expanded][callable][copy][regression]") {
    auto jit = gen_jit(R"K(
        module union_expanded_default_callable;
        drops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++drops; }
        }
        answer(): int { return 42; }
        alias UnionTask: !():int;
        union Inner { callback: UnionTask; number: int; }
        union Outer { value: Inner; number: int; }
        test(): int {
            drops = 0;
            {
                outer: Outer;
                copied: Outer = outer;
                emptyCallback: ?():int = copied.value.callback;
                if (emptyCallback != null) return -1;
                standalone: Inner;
                caught: bool = false;
                try { directCopy: Inner = standalone; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught) return -2;
                liveNull: Outer;
                liveNull.value.callback = null;
                caught = false;
                try { forbiddenNull: Outer = liveNull; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                if (!caught) return -3;
                outer.value.callback = answer;
                caught = false;
                try { forbidden: Outer = outer; }
                catch (error: FatalError&) { caught = error.getCode() == 0x55434f50; }
                activeCallback: &():int = outer.value.callback;
                if (!caught || activeCallback() != 42) return -4;
                outer.number = 1;
                other: Outer;
                resource: Resource! = new Resource();
                task: !():int = [resource](): int { return 42; };
                other.value.callback = task;
                if (resource != null || task != null || drops != 0) return -5;
                other.number = 2;
                if (drops != 1) return -6;
            }
            return drops == 1 ? 42 : -7;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Nested union alternative assignment moves owning temporaries",
          "[gen][union][nested-default-expanded][owner][move][regression]") {
    auto jit = gen_jit(R"K(
        module union_expanded_nested_move;
        drops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++drops; }
        }
        union Inner { owned: Resource!; number: int; }
        union Outer { value: Inner; number: int; }
        test(): int {
            drops = 0;
            {
                outer: Outer;
                outer.value = Inner(new Resource());
                if (outer.value.owned == null || drops != 0) return -1;
                outer.value = Inner(new Resource());
                if (outer.value.owned == null || drops != 1) return -2;
                outer.number = 3;
                outer.value = Inner(new Resource());
                if (outer.value.owned == null || drops != 2) return -3;
            }
            return drops == 3 ? 42 : -4;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Nested union temporary is cleaned when replacing its payload throws",
          "[gen][union][nested-default-expanded][move][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module union_expanded_nested_move_throw;
        oldDrops: int = 0;
        resourceDrops: int = 0;
        class Old {
        public:
            Old() {}
            ~Old() { ++oldDrops; throw FatalError(929); }
        }
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++resourceDrops; }
        }
        union Inner { empty: int; old: Old; owned: Resource!; }
        union Outer { value: Inner; number: int; }
        test(): int {
            oldDrops = 0; resourceDrops = 0;
            {
                outer: Outer;
                outer.value = Inner(Old());
                caught: bool = false;
                try { outer.value = Inner(new Resource()); }
                catch (error: FatalError&) { caught = error.getCode() == 929; }
                if (!caught || oldDrops != 1 || resourceDrops != 1) return -1;
                outer.number = 7;
                if (oldDrops != 1 || resourceDrops != 1) return -2;
            }
            return oldDrops == 1 && resourceDrops == 1 ? 42 : -3;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Throwing whole union copies clean up only completed payloads",
          "[gen][union][copy][exceptions][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_copy_throw;
        fail: bool = false;
        copies: int = 0;
        drops: int = 0;
        class Value {
        public:
            Value() {}
            Value(other: const Value&) {
                if (fail) throw FatalError(921);
                ++copies;
            }
            ~Value() { ++drops; }
        }
        union Storage { empty: byte; value: Value; }
        test(): int {
            fail = false; copies = 0; drops = 0;
            {
                source: Value;
                first: Storage(source);
                fail = true;
                code: int = 0;
                try { second: Storage = first; }
                catch (error: FatalError&) { code = error.getCode(); }
                if (code != 921 || copies != 1 || drops != 0) return -1;
                fail = false;
            }
            return drops == 2 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Inherited union assignment copies the active base payload",
          "[gen][union][copy][inheritance][regression]") {
    auto jit = gen_jit(R"K(
        module union_inherited_copy;
        copies: int = 0;
        drops: int = 0;
        class Value {
        public:
            number: int = 42;
            Value() {}
            Value(other: const Value&) : number(other.number) { ++copies; }
            ~Value() { ++drops; }
        }
        union Base { empty: byte; value: Value; }
        union Derived : Base { extra: int; }
        test(): int {
            copies = 0; drops = 0;
            {
                source: Value;
                derived: Derived;
                derived.value = source;
                base: Base;
                base = derived;
                another: Derived;
                another = base;
                if (copies != 3 || base.value.number != 42 || another.value.number != 42) return -1;
            }
            return drops == 4 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Union construction and activation select the matching copy overload",
          "[gen][union][copy][overload][regression]") {
    auto jit = gen_jit(R"K(
        module union_copy_overload;
        copies: int = 0;
        assignments: int = 0;
        class Value {
        public:
            value: int = 42;
            Value() {}
            Value(other: const Value&) -> delete;
            Value(other: Value&) : value(other.value) { ++copies; }
            operator=(other: const Value&): Value& {
                value = other.value;
                ++assignments;
                return this;
            }
        }
        union Storage { empty: byte; value: Value; }
        test(): int {
            source: Value;
            {
                constructed: Storage(source);
                storage: Storage;
                storage.value = source;
                storage.value = source;
                if (copies != 2 || assignments != 1) return -1;
            }
            return 42;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Union construction transfers a noncopyable temporary",
          "[gen][union][copy][move][regression]") {
    auto jit = gen_jit(R"K(
        module union_move_temporary;
        drops: int = 0;
        class Value {
        public:
            Value() {}
            Value(other: const Value&) -> delete;
            ~Value() { ++drops; }
        }
        union Storage { empty: byte; value: Value; }
        test(): int {
            drops = 0;
            {
                storage: Storage(Value());
                if (drops != 0) return -1;
            }
            return drops;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 1);
}

TEST_CASE("Union activation rejects its selected deleted copy overload",
          "[gen][union][copy][overload][regression]") {
    REQUIRE_THROWS(gen_jit_throws(R"K(
        module union_deleted_activation;
        class Value {
        public:
            Value() {}
            Value(other: const Value&) {}
            Value(other: Value&) -> delete;
            operator=(other: const Value&): Value& { return this; }
        }
        union Storage { empty: byte; value: Value; }
        test(): int { source: Value; storage: Storage; storage.value = source; return 0; }
    )K"));
}

TEST_CASE("Union nominal equality distinguishes ownerless canonical types",
          "[model][union][nominal-equality][regression]") {
    auto compiler = compile_model(R"SRC(
        module k;
        union First { value : int; }
        union Second { value : int; }
        inspect(first : First&, second : Second&) {}
    )SRC");
    REQUIRE(compiler);
    auto inspect = compiler->get_unit()->get_root_namespace()->get_function("inspect");
    REQUIRE(inspect);
    auto first = inspect->parameters()[0]->get_type();
    auto second = inspect->parameters()[1]->get_type();
    REQUIRE(first->get_subtype());
    REQUIRE(second->get_subtype());
    CHECK(type::are_equal(first, first));
    CHECK(type::are_equal(first->get_subtype(), first->get_subtype()));
    CHECK_FALSE(type::are_equal(first, second));
    CHECK_FALSE(type::are_equal(second, first));
    CHECK_FALSE(type::are_equal(first->get_subtype(), second->get_subtype()));
}

TEST_CASE("Aggregate union members destroy only their active alternative",
          "[gen][union][lifecycle][regression]") {
    auto jit = gen_jit(R"(
        module gen_union_member_lifetime;
        destroyed : int = 0;
        struct Tracked {
            Tracked() {}
            Tracked(other : Tracked&) {}
            ~Tracked() { ++destroyed; }
        }
        template<typename T>
        struct Holder {
            union Storage {
                value : T;
                error : int;
            }
            storage : Storage;
            Holder(value : T&) {
                storage.value = value;
            }
        }
        test() : int {
            destroyed = 0;
            source : Tracked;
            before : int = 0;
            {
                holder : Holder<Tracked>(source);
                before = destroyed;
            }
            if (destroyed != before + 1) return 1;
            {
                holder : Holder<Tracked>(source);
                holder.storage.error = 7;
                before = destroyed;
            }
            if (destroyed != before) return 2;
            return 0;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 0);
}

TEST_CASE("Union: class activation uses construction and failed switches leave no live payload",
          "[gen][union][class][lifecycle][exceptions][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_class_activation;
        copies : int = 0;
        assignments : int = 0;
        drops : int = 0;
        invalid : int = 0;
        failCopy : bool = false;
        class Probe {
            magic : int = 73;
            Probe() {}
            Probe(other : const Probe&) {
                if (failCopy) throw Exception(922);
                if (other.magic != 73) ++invalid;
                ++copies;
            }
            operator=(other : const Probe&) : Probe& {
                if (magic != 73 || other.magic != 73) ++invalid;
                ++assignments;
                return this;
            }
            ~Probe() {
                if (magic != 73) ++invalid;
                magic = 0;
                ++drops;
            }
        }
        union Storage {
            empty : byte;
            result : Probe;
            error : Probe;
        }
        test() : int {
            copies = 0; assignments = 0; drops = 0; invalid = 0; failCopy = false;
            valid : bool = true;
            {
                source : Probe;
                {
                    storage : Storage;
                    storage.result = source;
                    valid = valid && copies == 1 && assignments == 0 && drops == 0;
                    storage.result = source;
                    valid = valid && copies == 1 && assignments == 1 && drops == 0;
                    failCopy = true;
                    code : int = 0;
                    try { storage.error = source; }
                    catch (e : Throwable&) { code = e.getCode(); }
                    valid = valid && code == 922 && drops == 1 && assignments == 1;
                    valid = valid && storage.index() != Storage::Kind::result;
                    valid = valid && storage.index() != Storage::Kind::error;
                    failCopy = false;
                    storage.result = source;
                    valid = valid && copies == 2 && drops == 1;
                    storage.empty = 0;
                    valid = valid && drops == 2 && storage.index() == Storage::Kind::empty;
                }
                valid = valid && drops == 2;
            }
            return valid && drops == 3 && invalid == 0 ? 1 : 0;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    int result = 0;
    REQUIRE_NOTHROW(result = fn());
    CHECK(result == 1);
}

// ============================================================
// Phase 1: Basic union declaration — parsing and type creation
// ============================================================

TEST_CASE("Union basic declaration compiles", "[gen][union]") {
    auto jit = gen_jit(R"(
        module gen_union_01;
        union MyUnion {
            first: int;
            second: long;
        }
        get_size() : int {
            return 1;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("get_size");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("Union variable declaration and default construction", "[gen][union]") {
    auto jit = gen_jit(R"(
        module gen_union_02;
        union MyUnion {
            first: int;
            second: long;
        }
        test_default() : int {
            u : MyUnion;
            return 0;
        }
    )", false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_default");
    REQUIRE(fn);
    REQUIRE(fn() == 0);
}

TEST_CASE("Union explicit member write and read", "[gen][union]") {
    auto jit = gen_jit(R"(
        module gen_union_03;
        union MyUnion {
            first: int;
            second: long;
        }
        test_write_read() : int {
            u : MyUnion;
            u.first = 42;
            return u.first;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_write_read");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

TEST_CASE("Union typed construction with initializer", "[gen][union]") {
    auto jit = gen_jit(R"(
        module gen_union_04;
        union MyUnion {
            first: int;
            second: long;
        }
        test_init() : int {
            u : MyUnion = 25;
            return u.first;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_init");
    REQUIRE(fn);
    REQUIRE(fn() == 25);
}

TEST_CASE("Union second alternative access", "[gen][union]") {
    auto jit = gen_jit(R"(
        module gen_union_05;
        union MyUnion {
            first: int;
            second: long;
        }
        test_second() : long {
            u : MyUnion;
            u.second = 100;
            return u.second;
        }
    )", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<long(*)()>("test_second");
    REQUIRE(fn);
    REQUIRE(fn() == 100L);
}

TEST_CASE("Union drain addresser rejected", "[gen][union]") {
    REQUIRE(compile_should_fail(R"(
        module gen_union_06;
        union MyUnion {
            first: int;
            second: int#;
        }
        dummy() : int { return 0; }
    )", nullptr));
}

TEST_CASE("Union multiple alternatives different sizes", "[gen][union]") {
    auto jit = gen_jit(R"(
        module gen_union_07;
        union NumUnion {
            i: int;
            l: long;
            b: byte;
        }
        test_int() : int {
            u : NumUnion;
            u.i = 42;
            return u.i;
        }
        test_long() : long {
            u : NumUnion;
            u.l = 1000000;
            return u.l;
        }
        test_byte() : byte {
            u : NumUnion;
            u.b = 7;
            return u.b;
        }
    )");
    REQUIRE(jit);
    auto fn_int = jit->lookup_symbol<int(*)()>("test_int");
    REQUIRE(fn_int);
    REQUIRE(fn_int() == 42);
    auto fn_long = jit->lookup_symbol<long(*)()>("test_long");
    REQUIRE(fn_long);
    REQUIRE(fn_long() == 1000000L);
    auto fn_byte = jit->lookup_symbol<int8_t(*)()>("test_byte");
    REQUIRE(fn_byte);
    REQUIRE(fn_byte() == 7);
}

TEST_CASE("Union passed to function by reference", "[gen][union]") {
    auto jit = gen_jit(R"(
        module gen_union_08;
        union MyUnion {
            first: int;
            second: long;
        }
        read_first(u: MyUnion&) : int {
            return u.first;
        }
        test_ref() : int {
            u : MyUnion;
            u.first = 99;
            return read_first(u);
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_ref");
    REQUIRE(fn);
    REQUIRE(fn() == 99);
}

// ============================================================
// Phase 2: Union with struct alternatives
// ============================================================

TEST_CASE("Union with struct alternative — write and read fields", "[gen][union][structs]") {
    auto jit = gen_jit(R"(
        module gen_union_09;
        struct Point {
            x: int = 0;
            y: int = 0;
        }
        union ShapeData {
            point: Point;
            radius: int;
        }
        test_struct_alt() : int {
            u : ShapeData;
            p : Point;
            p.x = 10;
            p.y = 20;
            u.point = p;
            return u.point.x + u.point.y;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_struct_alt");
    REQUIRE(fn);
    REQUIRE(fn() == 30);
}

TEST_CASE("Union with struct alternative — default construction", "[gen][union][structs]") {
    auto jit = gen_jit(R"(
        module gen_union_10;
        struct Pair {
            a: int = 5;
            b: int = 7;
        }
        union PairOrInt {
            pair: Pair;
            value: int;
        }
        test_default_struct() : int {
            u : PairOrInt;
            return u.pair.a + u.pair.b;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_default_struct");
    REQUIRE(fn);
    // Default-initialized union has discriminant=0, first alt (Pair) is zero-initialized memory
    // struct fields are zero because storage is zero-inited, not default-constructed
    REQUIRE(fn() == 0);
}

TEST_CASE("Union with struct — switch between struct and primitive", "[gen][union][structs]") {
    auto jit = gen_jit(R"(
        module gen_union_11;
        struct Vec2 {
            x: int = 0;
            y: int = 0;
        }
        union VecOrScalar {
            vec: Vec2;
            scalar: int;
        }
        test_switch() : int {
            u : VecOrScalar;
            u.scalar = 42;
            return u.scalar;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_switch");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

TEST_CASE("Union with struct — struct field modification via reference", "[gen][union][structs]") {
    auto jit = gen_jit(R"(
        module gen_union_12;
        struct Rect {
            w: int = 0;
            h: int = 0;
        }
        union Shape {
            rect: Rect;
            radius: int;
        }
        test_struct_ref() : int {
            u : Shape;
            r : Rect;
            r.w = 3;
            r.h = 4;
            u.rect = r;
            return u.rect.w * u.rect.h;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_struct_ref");
    REQUIRE(fn);
    REQUIRE(fn() == 12);
}



// ============================================================
// Phase 3: Union with class alternatives
// ============================================================

TEST_CASE("Union with class alternative — basic instantiation", "[gen][union][class]") {
    auto jit = gen_jit(R"(
        module gen_union_13;
        class Counter {
            count: int;
            Counter() : count(0) {}
            increment() { ++count; }
            get() : int { return count; }
        }
        union ValueOrCounter {
            value: int;
            counter: Counter;
        }
        test_class_alt() : int {
            u : ValueOrCounter;
            u.value = 77;
            return u.value;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_class_alt");
    REQUIRE(fn);
    REQUIRE(fn() == 77);
}

TEST_CASE("Union with struct and class mixed — access different alts", "[gen][union][class][structs]") {
    auto jit = gen_jit(R"(
        module gen_union_14;
        struct Coords {
            x: int = 0;
            y: int = 0;
        }
        class Label {
            id: int;
            Label() : id(0) {}
            Label(v: int) : id(v) {}
            get_id() : int { return id; }
        }
        union Element {
            coords: Coords;
            label: Label;
            tag: int;
        }
        test_mixed_tag() : int {
            u : Element;
            u.tag = 123;
            return u.tag;
        }
        test_mixed_coords() : int {
            u : Element;
            c : Coords;
            c.x = 5;
            c.y = 8;
            u.coords = c;
            return u.coords.x + u.coords.y;
        }
    )");
    REQUIRE(jit);
    auto fn_tag = jit->lookup_symbol<int(*)()>("test_mixed_tag");
    REQUIRE(fn_tag);
    REQUIRE(fn_tag() == 123);
    auto fn_coords = jit->lookup_symbol<int(*)()>("test_mixed_coords");
    REQUIRE(fn_coords);
    REQUIRE(fn_coords() == 13);
}

TEST_CASE("Union with pointer alternative", "[gen][union][structs]") {
    auto jit = gen_jit(R"(
        module gen_union_15;
        struct Data {
            val: int = 0;
        }
        union PtrOrVal {
            ptr: Data*;
            val: int;
        }
        test_ptr_alt() : int {
            u : PtrOrVal;
            u.val = 55;
            return u.val;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_ptr_alt");
    REQUIRE(fn);
    REQUIRE(fn() == 55);
}

// ============================================================
// Phase 4: Discriminant update on alternative assignment
// ============================================================

TEST_CASE("Union discriminant updated on alternative switch", "[gen][union]") {
    auto jit = gen_jit(R"(
        module gen_union_16;
        union MyUnion {
            first: int;
            second: long;
            third: byte;
        }
        test_switch_disc() : int {
            u : MyUnion;
            u.first = 10;
            u.second = 20;
            u.third = 30;
            // After assigning to third (index 2), accessing first (index 0) should fail
            // but we can verify the last assigned alternative is readable
            return u.third;
        }
    )", false, false);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int8_t(*)()>("test_switch_disc");
    REQUIRE(fn);
    REQUIRE(fn() == 30);
}

TEST_CASE("Union discriminant tracks last assigned alternative", "[gen][union]") {
    auto jit = gen_jit(R"(
        module gen_union_17;
        union NumVal {
            i: int;
            l: long;
        }
        get_disc(u: NumVal&) : int {
            // Assign to l (index 1) then read back l
            u.l = 99;
            return 1;
        }
        test_disc_track() : long {
            u : NumVal;
            u.i = 5;
            get_disc(u);
            return u.l;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<long(*)()>("test_disc_track");
    REQUIRE(fn);
    REQUIRE(fn() == 99L);
}

TEST_CASE("Union struct assignment updates discriminant", "[gen][union][structs]") {
    auto jit = gen_jit(R"(
        module gen_union_18;
        struct Vec2 {
            x: int = 0;
            y: int = 0;
        }
        union VecOrInt {
            vec: Vec2;
            val: int;
        }
        test_struct_disc() : int {
            u : VecOrInt;
            v : Vec2;
            v.x = 3;
            v.y = 4;
            u.vec = v;
            // Now switch to the int alternative
            u.val = 42;
            return u.val;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_struct_disc");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

// ============================================================
// Phase 5: Mangling — unions in function signatures
// ============================================================

TEST_CASE("Union passed by value to function", "[gen][union]") {
    auto jit = gen_jit(R"(
        module gen_union_19;
        union IntOrLong {
            i: int;
            l: long;
        }
        use_val(u: IntOrLong) : int {
            return u.i;
        }
        test_by_val() : int {
            u : IntOrLong;
            u.i = 77;
            return use_val(u);
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_by_val");
    REQUIRE(fn);
    REQUIRE(fn() == 77);
}

// ============================================================
// Phase 6: KDI export/import — unions across modules
// ============================================================

TEST_CASE("Union exported to shared library and used from another module", "[gen][union][import]") {
    auto result = build_exec_with_lib(R"(
        module gen_union_20;
        public:
        union IntOrLong {
            i: int;
            l: long;
        }
        get_forty_two() : int {
            u : IntOrLong;
            u.i = 42;
            return u.i;
        }
    )", R"(
        module gen_union_21;
        import gen_union_20;
        main() : int {
            return gen_union_20::get_forty_two();
        }
    )");
    REQUIRE(result.exit_code == 42);
}

TEST_CASE("Union passed by reference across modules", "[gen][union][import]") {
    auto result = build_exec_with_lib(R"(
        module gen_union_22;
        public:
        union IntOrLong {
            i: int;
            l: long;
        }
        read_int(u: IntOrLong&) : int {
            return u.i;
        }
    )", R"(
        module gen_union_23;
        import gen_union_22;
        main() : int {
            u : gen_union_22::IntOrLong;
            u.i = 99;
            return gen_union_22::read_int(u);
        }
    )");
    REQUIRE(result.exit_code == 99);
}

// ============================================================
// Imported aggregates whose private nested union owns resources
// ============================================================

static const char* const k_private_union_holder_lib = R"K(
    module gen_union_priv_lib;
    drops: int = 0;
    getDrops(): int { return drops; }
    class Resource {
        public:
        Resource() {}
        ~Resource() { ++drops; }
    }
    struct Holder {
        private:
        union Storage {
            key: Resource!;
            number: int;
        }
        _storage: Storage;
        public:
        Holder() {}
        setKey() { _storage.key = new Resource(); }
    }
)K";

TEST_CASE("Imported struct with a private owner union is cleaned up by its exported destructor",
          "[gen][union][import][owner]") {
    auto result = build_exec_with_lib(k_private_union_holder_lib, R"K(
        module gen_union_priv_app1;
        import gen_union_priv_lib;
        union Slot { number: int; holder: gen_union_priv_lib::Holder; }
        main(): int {
            {
                h: gen_union_priv_lib::Holder;
                h.setKey();
            }
            if (gen_union_priv_lib::getDrops() != 1) return 10 + gen_union_priv_lib::getDrops();
            {
                s: Slot;
                s.holder = gen_union_priv_lib::Holder();
                s.holder.setKey();
            }
            return gen_union_priv_lib::getDrops() == 2 ? 42 : 20 + gen_union_priv_lib::getDrops();
        }
    )K");
    REQUIRE(result.exit_code == 42);
}

TEST_CASE("Imported struct with hidden owner state is not bytewise copyable",
          "[gen][union][import][owner]") {
    REQUIRE_THROWS(build_exec_with_lib(k_private_union_holder_lib, R"K(
        module gen_union_priv_app2;
        import gen_union_priv_lib;
        main(): int {
            h: gen_union_priv_lib::Holder;
            h.setKey();
            c: gen_union_priv_lib::Holder = h;
            return 0;
        }
    )K"));
}

TEST_CASE("Copying a union holding an imported struct with hidden owner state is rejected at runtime",
          "[gen][union][import][owner]") {
    auto result = build_exec_with_lib(k_private_union_holder_lib, R"K(
        module gen_union_priv_app3;
        import gen_union_priv_lib;
        union Slot { number: int; holder: gen_union_priv_lib::Holder; }
        main(): int {
            caught: bool = false;
            {
                s: Slot;
                s.holder = gen_union_priv_lib::Holder();
                s.holder.setKey();
                try { c: Slot = s; }
                catch (e: FatalError&) { caught = true; }
            }
            return caught && gen_union_priv_lib::getDrops() == 1 ? 42 : 1;
        }
    )K");
    REQUIRE(result.exit_code == 42);
}

TEST_CASE("Union copy fails closed for a modified opaque imported default alternative",
          "[gen][union][import][owner][copy][default][regression]") {
    auto result = build_exec_with_lib(k_private_union_holder_lib, R"K(
        module gen_union_priv_app4;
        import gen_union_priv_lib;
        union Slot { holder: gen_union_priv_lib::Holder; number: int; }
        main(): int {
            untouched: Slot;
            copy: Slot = untouched;
            if (copy.index() != 0) return 1;
            caught: bool = false;
            s: Slot;
            s.holder.setKey();
            try { c: Slot = s; }
            catch (e: FatalError&) { caught = e.getCode() == 0x55434f50; }
            return caught ? 42 : 2;
        }
    )K");
    REQUIRE(result.exit_code == 42);
}

// ============================================================
// Nested unions inside aggregates
// ============================================================

TEST_CASE("Nested union inside struct - basic declaration and usage", "[gen][union][nested]") {
    auto jit = gen_jit(R"(
        module gen_union_24;
        struct Container {
            union Value {
                i: int;
                l: long;
            }
            v: Value;
            tag: int;
        }
        test_nested_union() : int {
            c : Container;
            c.v.i = 42;
            c.tag = 1;
            return c.v.i;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_nested_union");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

TEST_CASE("Nested union inside struct - multiple alternatives", "[gen][union][nested]") {
    auto jit = gen_jit(R"(
        module gen_union_25;
        struct Wrapper {
            union Data {
                x: int;
                y: long;
                z: double;
            }
            data: Data;
        }
        test_int() : int {
            w : Wrapper;
            w.data.x = 7;
            return w.data.x;
        }
        test_long() : long {
            w : Wrapper;
            w.data.y = 123L;
            return w.data.y;
        }
    )");
    REQUIRE(jit);
    auto fn_int = jit->lookup_symbol<int(*)()>("test_int");
    REQUIRE(fn_int);
    REQUIRE(fn_int() == 7);
    auto fn_long = jit->lookup_symbol<long(*)()>("test_long");
    REQUIRE(fn_long);
    REQUIRE(fn_long() == 123L);
}

TEST_CASE("Nested union inside class", "[gen][union][nested]") {
    auto jit = gen_jit(R"(
        module gen_union_26;
        class MyClass {
            public:
            union Result {
                value: int;
                error: long;
            }
            result: Result;
            getResult() : int {
                return result.value;
            }
        }
        test_class_nested_union() : int {
            obj : MyClass;
            obj.result.value = 55;
            return obj.getResult();
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_class_nested_union");
    REQUIRE(fn);
    REQUIRE(fn() == 55);
}

TEST_CASE("Nested union type used as function parameter type", "[gen][union][nested]") {
    auto jit = gen_jit(R"(
        module gen_union_27;
        struct Outer {
            union Inner {
                a: int;
                b: long;
            }
        }
        read_inner(u: Outer::Inner&) : int {
            return u.a;
        }
        test_param() : int {
            o : Outer;
            inner : Outer::Inner;
            inner.a = 33;
            return read_inner(inner);
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_param");
    REQUIRE(fn);
    REQUIRE(fn() == 33);
}


// ============================================================
// Phase 7: Union Kind enum and index() intrinsic
// ============================================================

TEST_CASE("union Kind enum basic values", "[gen][union][kind]") {
    auto jit = gen_jit(R"(
        module gen_union_28;
        union Value {
            i: int;
            d: double;
            s: byte;
        }
        get_first_kind() : int {
            k : int = Value::Kind::i;
            return k;
        }
        get_second_kind() : int {
            k : int = Value::Kind::d;
            return k;
        }
        get_third_kind() : int {
            k : int = Value::Kind::s;
            return k;
        }
    )");
    REQUIRE(jit);
    auto fn0 = jit->lookup_symbol<int(*)()>("get_first_kind");
    auto fn1 = jit->lookup_symbol<int(*)()>("get_second_kind");
    auto fn2 = jit->lookup_symbol<int(*)()>("get_third_kind");
    REQUIRE(fn0);
    REQUIRE(fn1);
    REQUIRE(fn2);
    REQUIRE(fn0() == 0);
    REQUIRE(fn1() == 1);
    REQUIRE(fn2() == 2);
}

TEST_CASE("union index() basic", "[gen][union][kind]") {
    auto jit = gen_jit(R"(
        module gen_union_29;
        union Value {
            i: int;
            d: double;
        }
        test_index_int() : int {
            v : Value;
            v.i = 42;
            idx : int = v.index();
            return idx;
        }
        test_index_double() : int {
            v : Value;
            v.d = 3.14;
            idx : int = v.index();
            return idx;
        }
    )");
    REQUIRE(jit);
    auto fn_i = jit->lookup_symbol<int(*)()>("test_index_int");
    auto fn_d = jit->lookup_symbol<int(*)()>("test_index_double");
    REQUIRE(fn_i);
    REQUIRE(fn_d);
    REQUIRE(fn_i() == 0);
    REQUIRE(fn_d() == 1);
}

TEST_CASE("union index() after reassignment", "[gen][union][kind]") {
    auto jit = gen_jit(R"(
        module gen_union_30;
        union Value {
            i: int;
            d: double;
        }
        test_reassign() : int {
            v : Value;
            v.i = 10;
            v.d = 2.5;
            idx : int = v.index();
            return idx;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_reassign");
    REQUIRE(fn);
    REQUIRE(fn() == 1); // last assignment was .d (index 1)
}

TEST_CASE("union index() compared with Kind enum", "[gen][union][kind]") {
    auto jit = gen_jit(R"(
        module gen_union_31;
        union Value {
            i: int;
            d: double;
            b: bool;
        }
        test_compare() : int {
            v : Value;
            v.d = 1.0;
            if(v.index() == Value::Kind::d) {
                return 1;
            }
            return 0;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_compare");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("union index() on nested union in struct", "[gen][union][kind]") {
    auto jit = gen_jit(R"(
        module gen_union_32;
        struct Container {
            union Inner {
                a: int;
                b: double;
            }
            val: Inner;
        }
        test_nested_index() : int {
            c : Container;
            c.val.b = 2.0;
            idx : int = c.val.index();
            return idx;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_nested_index");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("template union Kind enum and index()", "[gen][union][kind][template]") {
    auto jit = gen_jit(R"(
        module gen_union_33;
        template<typename T>
        union MaybeVal {
            some: T;
            none: byte;
        }
        test_optional_some() : int {
            o : MaybeVal<int>;
            o.some = 42;
            idx : int = o.index();
            return idx;
        }
        test_optional_none() : int {
            o : MaybeVal<int>;
            o.none = 0;
            idx : int = o.index();
            return idx;
        }
    )");
    REQUIRE(jit);
    auto fn_some = jit->lookup_symbol<int(*)()>("test_optional_some");
    auto fn_none = jit->lookup_symbol<int(*)()>("test_optional_none");
    REQUIRE(fn_some);
    REQUIRE(fn_none);
    REQUIRE(fn_some() == 0);
    REQUIRE(fn_none() == 1);
}

TEST_CASE("template struct with nested union — index and member access", "[gen][union][template][nested]") {
    auto jit = gen_jit(R"(
        module gen_union_34;
        template<typename R, typename E>
        struct Expected {
            union Storage {
                result: R;
                error: E;
            }
            _storage : Storage;

            hasResult() : bool {
                return _storage.index() == Storage::Kind::result;
            }
            setResult(value : R&) {
                _storage.result = value;
            }
            getResult() : R {
                return _storage.result;
            }
        }

        test() : int {
            e : Expected<int, int>;
            e.setResult(42);
            if (e.hasResult()) {
                return e.getResult();
            }
            return 0;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

TEST_CASE("template struct with nested union — factory function", "[gen][union][template][nested][factory]") {
    auto jit = gen_jit(R"(
        module gen_union_35;
        template<typename R, typename E>
        struct Expected {
            union Storage {
                result: R;
                error: E;
            }
            _storage : Storage;

            hasResult() : bool {
                return _storage.index() == Storage::Kind::result;
            }
            setResult(value : R&) {
                _storage.result = value;
            }
            getResult() : R {
                return _storage.result;
            }

            static expected(value : R&) : Expected<R, E> {
                e : Expected<R, E>;
                e.setResult(value);
                return e;
            }
        }

        test() : int {
            e : Expected<int, int> = Expected<int, int>::expected(42);
            if (e.hasResult()) {
                return e.getResult();
            }
            return 0;
        }
    )");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}



// Regression: assigning an owner-array alternative to a union must update the
// discriminant. Previously the owner-assignment codegen path returned early,
// before the discriminant update, leaving the union mistagged (and crashing on
// the next read).
TEST_CASE("Union owner-array alternative updates discriminant", "[gen][union][owner]") {
    auto jit = gen_jit(R"(
        module gen_union_36;
        union Store {
            u8  : unsigned byte[]!;
            u16 : unsigned short[]!;
            u32 : char[]!;
        }
        // index() after assigning the third (owner-array) alternative must be 2.
        test_index() : int {
            s : Store;
            s.u32 = new char[3];
            return (int) s.index();
        }
        // The stored content must be readable through the active alternative.
        test_value() : int {
            s : Store;
            s.u32 = new char[3];
            s.u32[0] = 'A';
            return (int) s.u32[0];
        }
        // Switching alternatives must re-tag the discriminant.
        test_switch() : int {
            s : Store;
            s.u32 = new char[2];
            s.u8 = new unsigned byte[4];
            return (int) s.index();   // now UTF-8 alternative → index 0
        }
    )");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("test_index")() == 2);
    CHECK(jit->lookup_symbol<int(*)()>("test_value")() == 65);
    CHECK(jit->lookup_symbol<int(*)()>("test_switch")() == 0);
}

TEST_CASE("Default first struct alternative owners written through references are released",
          "[gen][union][default][struct][owner][reference][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_struct_owners;
        drops: int = 0;
        class Resource { public: Resource() {} ~Resource() { ++drops; } }
        struct Pair { a: Resource!; b: Resource!; }
        union U { pair: Pair; number: int; }
        borrow(u: U&): Pair& { return u.pair; }
        viaReference(): int {
            drops = 0;
            {
                u: U;
                p: Pair& = borrow(u);
                p.a = new Resource();
                p.b = new Resource();
            }
            return drops == 2 ? 42 : -(100 + drops);
        }
        viaDirectAccess(): int {
            drops = 0;
            {
                u: U;
                u.pair.a = new Resource();
            }
            return drops == 1 ? 42 : -(200 + drops);
        }
        replaced(): int {
            drops = 0;
            {
                u: U;
                borrow(u).a = new Resource();
                u.number = 7;
                if (drops != 1) return -(300 + drops);
            }
            return drops == 1 ? 42 : -(400 + drops);
        }
        untouched(): int {
            drops = 0;
            {
                u: U;
                copy: U = u;
                if (copy.index() != 0) return -1;
            }
            return drops == 0 ? 42 : -(500 + drops);
        }
    )K");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int (*)()>("viaReference")() == 42);
    CHECK(jit->lookup_symbol<int (*)()>("viaDirectAccess")() == 42);
    CHECK(jit->lookup_symbol<int (*)()>("replaced")() == 42);
    CHECK(jit->lookup_symbol<int (*)()>("untouched")() == 42);
}

TEST_CASE("Copying a default first struct alternative holding owners is rejected",
          "[gen][union][default][struct][owner][copy][exceptions][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_struct_copy;
        drops: int = 0;
        class Resource { public: Resource() {} ~Resource() { ++drops; } }
        struct Pair { a: Resource!; }
        union U { pair: Pair; number: int; }
        struct Wrapper { value: U; tag: int; }
        borrow(u: U&): Pair& { return u.pair; }
        direct(): int {
            drops = 0;
            code: int = 0;
            {
                u: U;
                borrow(u).a = new Resource();
                try { c: U = u; }
                catch (error: FatalError&) { code = error.getCode(); }
            }
            return code == 0x55434f50 && drops == 1 ? 42 : -(100 + drops);
        }
        nested(): int {
            drops = 0;
            code: int = 0;
            {
                w: Wrapper;
                borrow(w.value).a = new Resource();
                try { c: Wrapper = w; }
                catch (error: FatalError&) { code = error.getCode(); }
            }
            return code == 0x55434f50 && drops == 1 ? 42 : -(200 + drops);
        }
        assignment(): int {
            drops = 0;
            code: int = 0;
            {
                source: U;
                borrow(source).a = new Resource();
                target: U;
                try { target = source; }
                catch (error: FatalError&) { code = error.getCode(); }
                if (target.index() != -1 && target.index() != 0) return -1;
            }
            return code == 0x55434f50 && drops == 1 ? 42 : -(300 + drops);
        }
    )K");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int (*)()>("direct")() == 42);
    CHECK(jit->lookup_symbol<int (*)()>("nested")() == 42);
    CHECK(jit->lookup_symbol<int (*)()>("assignment")() == 42);
}

TEST_CASE("Default first class alternative owners written through references are released",
          "[gen][union][default][class][owner][reference][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_class_owners;
        drops: int = 0;
        class Resource { public: Resource() {} ~Resource() { ++drops; } }
        class Holder { public: owned: Resource!; Holder() {} }
        union U { holder: Holder; number: int; }
        borrow(u: U&): Holder& { return u.holder; }
        test(): int {
            drops = 0;
            {
                u: U;
                h: Holder& = borrow(u);
                h.owned = new Resource();
            }
            return drops == 1 ? 42 : -(100 + drops);
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default first struct alternative with nested owner structs releases every field once",
          "[gen][union][default][struct][nested][owner][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_nested_struct_owners;
        drops: int = 0;
        class Resource { public: Resource() {} ~Resource() { ++drops; } }
        struct Inner { a: Resource!; }
        struct Outer { inner: Inner; b: Resource!; count: int; }
        union U { outer: Outer; number: int; }
        borrow(u: U&): Outer& { return u.outer; }
        test(): int {
            drops = 0;
            {
                u: U;
                o: Outer& = borrow(u);
                o.inner.a = new Resource();
                o.b = new Resource();
                o.count = 2;
            }
            return drops == 2 ? 42 : -(100 + drops);
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default first trivial struct alternative is still copied by value",
          "[gen][union][default][struct][copy][trivial][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_trivial_struct;
        struct Plain { a: int; b: int; }
        union U { plain: Plain; number: int; }
        borrow(u: U&): Plain& { return u.plain; }
        peek(u: const U&): const Plain& { return u.plain; }
        test(): int {
            u: U;
            p: Plain& = borrow(u);
            p.a = 40;
            p.b = 2;
            copy: U = u;
            if (copy.index() != 0) return -1;
            q: const Plain& = peek(copy);
            return q.a + q.b;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Default first owner array alternative element writes are released",
          "[gen][union][default][array][owner][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_array_owners;
        drops: int = 0;
        class Resource { public: Resource() {} ~Resource() { ++drops; } }
        union U { items: Resource![2]; number: int; }
        test(): int {
            drops = 0;
            {
                u: U;
                u.items[1] = new Resource();
            }
            return drops == 1 ? 42 : -(100 + drops);
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Nested sized arrays in a default first alternative are tracked and checked on copy",
          "[gen][union][default][array][nested][owner][copy][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_default_nested_arrays;
        drops: int = 0;
        class Resource { public: Resource() {} ~Resource() { ++drops; } }
        struct Holder { items: Resource![2]; extra: Resource!; tag: int; }
        union U { holder: Holder; number: int; }
        union Grid { cells: Resource![2][2]; number: int; }
        borrow(u: U&): Holder& { return u.holder; }
        siblingSlot(): int {
            drops = 0;
            {
                u: U;
                borrow(u).extra = new Resource();
            }
            return drops == 1 ? 42 : -(100 + drops);
        }
        arraySlot(): int {
            drops = 0;
            {
                source: Resource![2];
                source[0] = new Resource();
                source[1] = new Resource();
                u: U;
                borrow(u).items = #source;
            }
            return drops == 2 ? 42 : -(200 + drops);
        }
        emptyCopy(): int {
            u: U;
            borrow(u).tag = 42;
            copy: U = u;
            return copy.holder.tag;
        }
        occupiedCopy(): int {
            drops = 0;
            code: int = 0;
            {
                source: Resource![2];
                source[1] = new Resource();
                u: U;
                borrow(u).items = #source;
                try { copy: U = u; }
                catch (error: FatalError&) { code = error.getCode(); }
            }
            return code == 0x55434f50 && drops == 1 ? 42 : -(300 + drops);
        }
        arrayOfArrays(): int {
            drops = 0;
            {
                row: Resource![2];
                row[1] = new Resource();
                g: Grid;
                g.cells[1] = #row;
            }
            return drops == 1 ? 42 : -(400 + drops);
        }
    )K");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int (*)()>("siblingSlot")() == 42);
    CHECK(jit->lookup_symbol<int (*)()>("arraySlot")() == 42);
    CHECK(jit->lookup_symbol<int (*)()>("emptyCopy")() == 42);
    CHECK(jit->lookup_symbol<int (*)()>("occupiedCopy")() == 42);
    CHECK(jit->lookup_symbol<int (*)()>("arrayOfArrays")() == 42);
}

TEST_CASE("Union drain recursively clears the resources of the transferred payload",
          "[gen][union][owner][move][nested][array][callable][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_drain_recursive_reset;
        drops: int = 0;
        class Resource { public: Resource() {} ~Resource() { ++drops; } }
        union Choice { owned: Resource!; number: int; }
        struct Pair {
            direct: Resource!;
            list: Resource![2];
            call: !():int;
            choice: Choice;
            Pair() {}
        }
        union U { pair: Pair; number: int; }
        test(): int {
            drops = 0;
            {
                source: U;
                pairAlias: Pair& = source.pair;
                pairAlias.direct = new Resource();
                row: Resource![2];
                row[1] = new Resource();
                pairAlias.list = #row;
                captured: Resource! = new Resource();
                pairAlias.call = [captured]() : int { return 1; };
                pairAlias.choice.owned = new Resource();
                destination: U;
                destination = #source;
                if (pairAlias.direct != null) return -1;
                if (pairAlias.list.size != 0) return -2;
                if (pairAlias.call != null) return -3;
                if (pairAlias.choice.index() == Choice::Kind::owned) return -4;
                if (destination.pair.direct == null) return -5;
                if (drops != 0) return -6;
            }
            return drops == 4 ? 42 : -(100 + drops);
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Escaped first class owner is released once when an exception unwinds the scope",
          "[gen][union][reference][default][class][owner][exceptions][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_escaped_default_class_owner_unwind;
        constructs: int = 0;
        parentDrops: int = 0;
        resourceDrops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++resourceDrops; }
        }
        class Payload {
        public:
            owned: Resource!;
            Payload() { ++constructs; }
            ~Payload() { ++parentDrops; }
        }
        union Storage { value: Payload; number: int; }
        borrow(value: Storage&): Payload& { return value.value; }
        install(value: Payload&) { value.owned = new Resource(); }
        test(): int {
            constructs = 0; parentDrops = 0; resourceDrops = 0;
            caught: bool = false;
            try {
                storage: Storage;
                install(borrow(storage));
                throw Exception(6);
            } catch (error: Throwable&) {
                caught = error.getCode() == 6;
            }
            if (!caught) return -1;
            return constructs == 0 && parentDrops == 0 && resourceDrops == 1 ? 42 : -2;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Escaped first class owner in a local union array is released once",
          "[gen][union][reference][default][class][owner][array][exceptions][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_escaped_default_class_owner_array;
        constructs: int = 0;
        parentDrops: int = 0;
        resourceDrops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++resourceDrops; }
        }
        class Payload {
        public:
            owned: Resource!;
            Payload() { ++constructs; }
            Payload(other: const Payload&) -> default;
            ~Payload() { ++parentDrops; }
        }
        union Storage { value: Payload; number: int; }
        borrow(value: Storage&): Payload& { return value.value; }
        install(value: Payload&) { value.owned = new Resource(); }
        normal(): int {
            constructs = 0; parentDrops = 0; resourceDrops = 0;
            {
                values: Storage[2];
                install(borrow(values[1]));
                if (constructs != 0 || parentDrops != 0 || resourceDrops != 0) return -1;
            }
            return constructs == 0 && parentDrops == 0 && resourceDrops == 1 ? 42 : -2;
        }
        unwinding(): int {
            constructs = 0; parentDrops = 0; resourceDrops = 0;
            caught: bool = false;
            try {
                values: Storage[2];
                install(borrow(values[0]));
                throw Exception(7);
            } catch (error: Throwable&) {
                caught = error.getCode() == 7;
            }
            if (!caught) return -3;
            return constructs == 0 && parentDrops == 0 && resourceDrops == 1 ? 42 : -4;
        }
        assigned(): int {
            constructs = 0; parentDrops = 0; resourceDrops = 0;
            {
                a: Storage[2];
                b: Storage[2];
                install(borrow(a[0]));
                a = b;
                if (constructs != 0 || parentDrops != 0 || resourceDrops != 1) return -5;
            }
            return constructs == 0 && parentDrops == 0 && resourceDrops == 1 ? 42 : -6;
        }
        selfAssigned(): int {
            constructs = 0; parentDrops = 0; resourceDrops = 0;
            {
                a: Storage[2];
                install(borrow(a[0]));
                a = a;
                if (constructs != 0 || parentDrops != 0 || resourceDrops != 0) return -7;
            }
            return constructs == 0 && parentDrops == 0 && resourceDrops == 1 ? 42 : -8;
        }
        partial(): int {
            constructs = 0; parentDrops = 0; resourceDrops = 0;
            {
                a: Storage[3];
                b: Storage[2];
                install(borrow(a[0]));
                install(borrow(a[2]));
                a = b;
                if (constructs != 0 || parentDrops != 0 || resourceDrops != 1) return -9;
            }
            return constructs == 0 && parentDrops == 0 && resourceDrops == 2 ? 42 : -10;
        }
        nonowningAlternative(): int {
            constructs = 0; parentDrops = 0; resourceDrops = 0;
            {
                a: Storage[2];
                b: Storage[2];
                install(borrow(a[0]));
                a[1].number = 5;
                b[1].number = 9;
                a = b;
                if (resourceDrops != 1 || a[1].index() != Storage::Kind::number || a[1].number != 9)
                    return -11;
            }
            return constructs == 0 && parentDrops == 0 && resourceDrops == 1 ? 42 : -12;
        }
    )K");
    REQUIRE(jit);
    auto normal = jit->lookup_symbol<int (*)()>("normal");
    auto unwinding = jit->lookup_symbol<int (*)()>("unwinding");
    auto assigned = jit->lookup_symbol<int (*)()>("assigned");
    auto selfAssigned = jit->lookup_symbol<int (*)()>("selfAssigned");
    auto partial = jit->lookup_symbol<int (*)()>("partial");
    auto nonowningAlternative = jit->lookup_symbol<int (*)()>("nonowningAlternative");
    REQUIRE(normal);
    REQUIRE(unwinding);
    REQUIRE(assigned);
    REQUIRE(selfAssigned);
    REQUIRE(partial);
    REQUIRE(nonowningAlternative);
    CHECK(normal() == 42);
    CHECK(unwinding() == 42);
    CHECK(assigned() == 42);
    CHECK(selfAssigned() == 42);
    CHECK(partial() == 42);
    CHECK(nonowningAlternative() == 42);
}

TEST_CASE("Union array assignment disarms a throwing element copy and keeps the rest intact",
          "[gen][union][array][assign][copy][exceptions][lifecycle][regression]") {
    auto jit = gen_jit(R"K(
        module union_array_assign_throwing_copy;
        fail: bool = false;
        copies: int = 0;
        drops: int = 0;
        droppedIds: int = 0;
        class Value {
        public:
            id: int;
            Value() { id = 0; }
            Value(other: Value&) {
                if (fail && other.id == 99) throw FatalError(928);
                id = other.id;
                ++copies;
            }
            Value(other: const Value&) {
                if (fail && other.id == 99) throw FatalError(927);
                id = other.id;
                ++copies;
            }
            ~Value() { ++drops; droppedIds += id; }
        }
        union Storage { value: Value; number: int; }
        assign(dest: Storage[3]&, source: Storage[3]&) { dest = source; }
        test(): int {
            fail = false; copies = 0; drops = 0; droppedIds = 0;
            code: int = 0;
            {
                source: Value;
                a: Storage[3];
                b: Storage[3];
                source.id = 10; a[0] = Storage(source);
                source.id = 20; a[1] = Storage(source);
                source.id = 30; a[2] = Storage(source);
                source.id = 1;  b[0] = Storage(source);
                source.id = 99; b[1] = Storage(source);
                source.id = 3;  b[2] = Storage(source);
                copies = 0; drops = 0; droppedIds = 0;
                fail = true;
                try { assign(a, b); }
                catch (error: FatalError&) { code = error.getCode(); }
                fail = false;
                if (code != 928) return -1;
                // a[0] released once and replaced; a[1] released then disarmed; a[2] untouched.
                if (copies != 1 || drops != 2 || droppedIds != 30) return -2;
                if (a[0].value.id != 1 || a[2].value.id != 30) return -3;
                if (b[0].value.id != 1 || b[1].value.id != 99 || b[2].value.id != 3) return -4;
            }
            // Scope exit: a[0], a[2], b[0..2] and source (id 3); the disarmed a[1] is not destroyed.
            return drops == 8 && droppedIds == 167 ? 42 : -5;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 42);
}

TEST_CASE("Union array assignment rejects a noncopyable alternative at compile time",
          "[gen][union][array][assign][copy][private][regression]") {
    auto compile = [&](const std::string& src) -> bool {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        try {
            compiler->parse_source("test.k", src, false, false);
            return !compiler->has_compilation_error();
        } catch (...) {
            return false;
        }
    };

    // This should fail to compile: union array has non-copyable alternative
    CHECK_FALSE(compile(R"K(
        module union_array_assign_noncopyable;
        class Key {
        private:
            Key(other: const Key&) -> delete;
        public:
            Key() {}
        }
        union Storage { number: int; key: Key; }
        test(): int {
            a: Storage[2];
            b: Storage[2];
            a = b;
            return 0;
        }
    )K"));
}

TEST_CASE("Escaped default first struct with nested owner unions is released once as an aggregate member",
          "[gen][union][reference][default][struct][nested][owner][exceptions][lifecycle][regression]") {
    // LateHolder is declared before the types it depends on, EarlyHolder after them: the
    // implicit destructor of the holder must not depend on the declaration order.
    auto jit = gen_jit(R"K(
        module union_member_escaped_default_nested_owners;
        constructs: int = 0;
        resourceDrops: int = 0;
        class Resource {
        public:
            Resource() {}
            ~Resource() { ++resourceDrops; }
        }
        struct LateHolder { storage: LateStorage; mark: int; }
        union LateStorage { value: LatePayload; number: int; }
        struct LatePayload {
            early: Early;
            late: Late;
            LatePayload() { ++constructs; }
        }
        union Early { owned: Resource!; number: int; }
        union Late { number: int; owned: Resource!; }
        struct EarlyPayload {
            early: Early;
            late: Late;
            EarlyPayload() { ++constructs; }
        }
        union EarlyStorage { value: EarlyPayload; number: int; }
        struct EarlyHolder { storage: EarlyStorage; mark: int; }
        borrowLate(value: LateStorage&): LatePayload& { return value.value; }
        borrowEarly(value: EarlyStorage&): EarlyPayload& { return value.value; }
        installLate(value: LatePayload&) {
            value.early.owned = new Resource();
            value.late.owned = new Resource();
        }
        installEarly(value: EarlyPayload&) {
            value.early.owned = new Resource();
            value.late.owned = new Resource();
        }
        normal(): int {
            constructs = 0; resourceDrops = 0;
            {
                holder: LateHolder;
                installLate(borrowLate(holder.storage));
                if (constructs != 0 || resourceDrops != 0) return -1;
            }
            if (constructs != 0 || resourceDrops != 2) return -2;
            {
                holder: EarlyHolder;
                installEarly(borrowEarly(holder.storage));
                if (constructs != 0 || resourceDrops != 2) return -3;
            }
            return constructs == 0 && resourceDrops == 4 ? 42 : -4;
        }
        unwinding(): int {
            constructs = 0; resourceDrops = 0;
            caught: bool = false;
            try {
                holder: LateHolder;
                installLate(borrowLate(holder.storage));
                throw Exception(9);
            } catch (error: Throwable&) {
                caught = error.getCode() == 9;
            }
            if (!caught || constructs != 0 || resourceDrops != 2) return -5;
            caught = false;
            try {
                holder: EarlyHolder;
                installEarly(borrowEarly(holder.storage));
                throw Exception(10);
            } catch (error: Throwable&) {
                caught = error.getCode() == 10;
            }
            return caught && constructs == 0 && resourceDrops == 4 ? 42 : -6;
        }
    )K");
    REQUIRE(jit);
    auto normal = jit->lookup_symbol<int (*)()>("normal");
    auto unwinding = jit->lookup_symbol<int (*)()>("unwinding");
    REQUIRE(normal);
    REQUIRE(unwinding);
    CHECK(normal() == 42);
    CHECK(unwinding() == 42);
}

TEST_CASE("Union ownership cleanup: direct owners leave scope exactly once",
          "[gen][union][owner][lifecycle][union-owner-cleanup][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_owner_cleanup;
        dropped : int = 0;
        struct Resource {
            Resource() {}
            ~Resource() { dropped += 1; }
        }
        union Choice { owned : Resource!; empty : int; }
        reproduce() : int {
            dropped = 0;
            { item : Choice; item.owned = new Resource(); }
            return dropped;
        }
        overwrite() : int {
            dropped = 0;
            {
                item : Choice;
                item.owned = null;
                item.owned = new Resource();
                item.owned = item.owned;
                if (dropped != 0) return -1;
                item.owned = new Resource();
                if (dropped != 1) return -2;
                item.empty = 42;
                if (dropped != 2) return -3;
                item.owned = null;
            }
            return dropped;
        }
        fail() { throw Exception(801); }
        unwind(beforeDeclaration : bool) : int {
            dropped = 0;
            try {
                if (beforeDeclaration) fail();
                item : Choice;
                item.owned = new Resource();
                fail();
            } catch (error : Throwable&) {
                if (error.getCode() != 801) return -1;
            }
            return dropped;
        }
        earlyReturn() { item : Choice; item.owned = new Resource(); return; }
        exits() : int {
            dropped = 0;
            earlyReturn();
            for (i : int = 0; i < 2; ++i) {
                item : Choice;
                item.owned = new Resource();
                if (i == 0) continue;
                break;
            }
            return dropped;
        }
        struct Holder {
            item : Choice;
            Holder() { item.owned = new Resource(); }
        }
        construction() : int {
            dropped = 0;
            {
                source : Resource! = new Resource();
                item : Choice = source;
                if (source != null) return -1;
            }
            if (dropped != 1) return -2;
            Choice(new Resource());
            if (dropped != 2) return -3;
            { holder : Holder; }
            return dropped;
        }
    )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("reproduce")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("overwrite")() == 2);
    auto unwind = jit->lookup_symbol<int(*)(bool)>("unwind");
    REQUIRE(unwind);
    CHECK(unwind(false) == 1);
    CHECK(unwind(true) == 0);
    CHECK(jit->lookup_symbol<int(*)()>("exits")() == 3);
    CHECK(jit->lookup_symbol<int(*)()>("construction")() == 3);
}

TEST_CASE("Union ownership cleanup: callable alternatives own only owning environments",
          "[gen][union][callable][lifecycle][union-owner-cleanup][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_callable_cleanup;
        dropped : int = 0;
        struct Resource {
            value : int;
            Resource(v : int) : value(v) {}
            ~Resource() { ++dropped; }
        }
        union Choice { empty : int; owned : !():int; borrowed : *():int; }
        run(fail : bool) : int {
            dropped = 0;
            try {
                item : Choice;
                first : Resource! = new Resource(17);
                callback : !():int = [first]() : int { return first.value; };
                item.owned = callback;
                {
                    view : &():int = item.owned;
                    if (callback != null || view() != 17) return -1;
                }
                second : Resource! = new Resource(23);
                item.owned = [second]() : int { return second.value; };
                {
                    view : &():int = item.owned;
                    if (dropped != 1 || view() != 23) return -2;
                }
                if (fail) throw Exception(802);
                value : int = 42;
                borrowed : *():int = [value]() : int { return value; };
                item.borrowed = borrowed;
                {
                    view : *():int = item.borrowed;
                    if (dropped != 2 || view() != 42 || borrowed() != 42) return -3;
                }
                item.empty = 0;
                item.owned = null;
            } catch (error : Throwable&) {
                if (error.getCode() != 802) return -4;
            }
            return dropped;
        }
        transfer() : int {
            dropped = 0;
            {
                source : Choice;
                resource : Resource! = new Resource(42);
                source.owned = [resource]() : int { return resource.value; };
                destination : Choice = #source;
                view : &():int = destination.owned;
                if (source.index() == Choice::Kind::owned || view() != 42) return -1;
            }
            return dropped;
        }
    )SRC");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(bool)>("run");
    REQUIRE(run);
    CHECK(run(false) == 2);
    CHECK(run(true) == 2);
    CHECK(jit->lookup_symbol<int(*)()>("transfer")() == 1);
}

TEST_CASE("Union ownership cleanup: heap owner arrays destroy in reverse order",
          "[gen][union][owner][array][lifecycle][union-owner-cleanup][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_owner_array_cleanup;
        next : int = 0;
        order : int = 0;
        struct Resource {
            id : int;
            Resource() { id = ++next; }
            ~Resource() { order = order * 10 + id; }
        }
        union Choice { empty : int; fixed : Resource[3]!; dynamic : Resource[]!; }
        run(mode : int, count : unsigned int) : int {
            next = 0; order = 0;
            try {
                item : Choice;
                if (mode == 0 || mode == 3) item.fixed = new Resource[3];
                else item.dynamic = new Resource[count];
                if (mode == 3) item.fixed = new Resource[3];
                if (mode == 1) item.empty = 0;
                if (mode == 2) throw Exception(803);
            } catch (error : Throwable&) {
                if (error.getCode() != 803) return -1;
            }
            return order;
        }
    )SRC");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int, unsigned)>("run");
    REQUIRE(run);
    CHECK(run(0, 3) == 321);
    CHECK(run(1, 3) == 321);
    CHECK(run(2, 3) == 321);
    CHECK(run(1, 0) == 0);
    CHECK(run(3, 3) == 321654);
}

TEST_CASE("Union ownership cleanup: nested unions and sized owner arrays drain safely",
          "[gen][union][owner][array][nested][lifecycle][union-owner-cleanup][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_nested_owner_cleanup;
        order : int = 0;
        struct Resource {
            id : int;
            Resource(i : int) : id(i) {}
            ~Resource() { order = order * 10 + id; }
        }
        union Inner { empty : int; owned : Resource!; }
        union Outer { empty : int; nested : Inner; owners : Resource![2]; values : Inner[2]; }
        run(mode : int) : int {
            order = 0;
            try {
                item : Outer;
                if (mode == 0) {
                    source : Inner;
                    source.owned = new Resource(1);
                    item.nested = #source;
                    if (source.index() == Inner::Kind::owned) return -1;
                    source.empty = 7;
                } else if (mode == 1) {
                    source : Resource![2] { new Resource(1), new Resource(2) };
                    item.owners = #source;
                    if (source.size != 0) return -2;
                    item.owners = #item.owners;
                } else {
                    source : Inner[2];
                    source[0].owned = new Resource(1);
                    source[1].owned = new Resource(2);
                    item.values = #source;
                    if (source.size != 0) return -3;
                }
                if (mode == 3) throw Exception(804);
                if (mode == 4) item.empty = 0;
            } catch (error : Throwable&) {
                if (error.getCode() != 804) return -4;
            }
            return order;
        }
    )SRC");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int)>("run");
    REQUIRE(run);
    CHECK(run(0) == 1);
    for (int mode : {1, 2, 3, 4}) CHECK(run(mode) == 21);
}

TEST_CASE("Union ownership cleanup: transfer resets sources and by-value callees own payloads",
          "[gen][union][owner][move][lifecycle][union-owner-cleanup][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_owner_transfer;
        dropped : int = 0;
        struct Resource {
            Resource() {}
            ~Resource() { ++dropped; }
        }
        union Base { empty : int; owned : Resource!; }
        union Derived : Base { extra : long; }
        make() : Base {
            result : Base;
            result.owned = new Resource();
            return result;
        }
        consume(item : Base, fail : bool) {
            if (fail) throw Exception(805);
        }
        failLater() : int { throw Exception(806); }
        pending(item : Base, later : int) {}
        temporaryTransfer() : int {
            dropped = 0;
            {
                destination : Base;
                destination = Derived(new Resource());
                if (destination.index() != Base::Kind::owned || dropped != 0) return -1;
                destination = Base(new Resource());
                if (destination.index() != Base::Kind::owned || dropped != 1) return -2;
            }
            return dropped;
        }
        run() : int {
            dropped = 0;
            {
                source : Base;
                source.owned = new Resource();
                destination : Base = #source;
                if (source.index() == Base::Kind::owned) return -1;
                source.empty = 0;
                source.owned = new Resource();
                destination = #source;
                if (dropped != 1 || source.index() == Base::Kind::owned) return -2;
                destination = #destination;
                derived : Derived;
                derived = #destination;
                destination = #derived;
                if (derived.index() == Derived::Kind::owned) return -3;
                consume(#destination, false);
                if (dropped != 2 || destination.index() == Base::Kind::owned) return -4;
            }
            make();
            if (dropped != 3) return -5;
            consume(make(), false);
            if (dropped != 4) return -6;
            try { consume(make(), true); }
            catch (error : Throwable&) { if (error.getCode() != 805) return -7; }
            if (dropped != 5) return -8;
            try { pending(make(), failLater()); }
            catch (error : Throwable&) { if (error.getCode() != 806) return -9; }
            return dropped;
        }
    )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("run")() == 6);
    CHECK(jit->lookup_symbol<int(*)()>("temporaryTransfer")() == 2);
}

TEST_CASE("Union ownership cleanup: copyable active aggregates use copy constructors",
          "[gen][union][copy][lifecycle][union-owner-cleanup][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_payload_copy;
        copies : int = 0;
        dropped : int = 0;
        struct Resource {
            Resource() {}
            Resource(other : const Resource&) { ++copies; }
            ~Resource() { ++dropped; }
        }
        union Choice { empty : int; resource : Resource; }
        run() : int {
            copies = 0; dropped = 0;
            {
                resource : Resource;
                source : Choice;
                source.resource = resource;
                destination : Choice = source;
                destination = source;
                if (copies != 3 || dropped != 1) return -1;
            }
            return dropped;
        }
    )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("run")() == 4);
}

TEST_CASE("Union ownership cleanup: owned alternatives make lvalue unions noncopyable",
          "[gen][union][owner][copy][union-owner-cleanup][regression]") {
    SECTION("owner initialization") {
        CHECK(compile_should_fail(R"SRC(
            module union_owner_copy_rejected;
            union Choice { empty : int; owned : int!; }
            test() { source : Choice; copy : Choice = source; }
        )SRC", nullptr));
    }
    SECTION("owning callable assignment") {
        CHECK(compile_should_fail(R"SRC(
            module union_callable_copy_rejected;
            union Choice { empty : int; callback : !(); }
            test() { source : Choice; destination : Choice; destination = source; }
        )SRC", nullptr));
    }
    SECTION("nested ownership") {
        CHECK(compile_should_fail(R"SRC(
            module union_nested_copy_rejected;
            union Inner { empty : int; owned : int!; }
            union Outer { empty : int; values : Inner[2]; }
            test() { source : Outer; copy : Outer = source; }
        )SRC", nullptr));
    }
    SECTION("related union assignment") {
        CHECK(compile_should_fail(R"SRC(
            module union_related_lvalue_copy_rejected;
            union Base { empty : int; owned : int!; }
            union Derived : Base { extra : long; }
            test() { source : Derived; destination : Base; destination = source; }
        )SRC", nullptr));
    }
    SECTION("different nominal union array elements") {
        CHECK(compile_should_fail(R"SRC(
            module union_array_element_identity_rejected;
            union First { empty : int; owned : int!; }
            union Second { empty : int; owned : int!; }
            union Choice { empty : int; values : First[2]; }
            test() { source : Second[2]; destination : Choice; destination.values = #source; }
        )SRC", nullptr));
    }
}

TEST_CASE("Union ownership cleanup: sized callable arrays release environments in reverse order",
          "[gen][union][callable][array][lifecycle][union-owner-cleanup][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_callable_array_cleanup;
        order : int = 0;
        struct Resource {
            id : int;
            Resource(i : int) : id(i) {}
            ~Resource() { order = order * 10 + id; }
        }
        alias Task : !():int;
        union Choice { empty : int; tasks : Task[2]; }
        run(fail : bool) : int {
            order = 0;
            try {
                first : Resource! = new Resource(1);
                second : Resource! = new Resource(2);
                tasks : Task[2];
                tasks[0] = [first]() : int { return first.id; };
                tasks[1] = [second]() : int { return second.id; };
                item : Choice;
                item.tasks = #tasks;
                if (tasks.size != 0 || item.tasks[0]() != 1 || item.tasks[1]() != 2) return -1;
                if (fail) throw Exception(807);
            } catch (error : Throwable&) {
                if (error.getCode() != 807) return -2;
            }
            return order;
        }
    )SRC");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(bool)>("run");
    REQUIRE(run);
    CHECK(run(false) == 21);
    CHECK(run(true) == 21);
}

TEST_CASE("Union ownership cleanup: throwing destruction drains the remaining nested prefix",
          "[gen][union][owner][array][exceptions][union-owner-cleanup][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_throwing_cleanup;
        next : int = 0;
        order : int = 0;
        fail : bool = false;
        throwId : int = 2;
        struct Resource {
            id : int;
            Resource() { id = ++next; }
            Resource(i : int) : id(i) {}
            ~Resource() {
                order = order * 10 + id;
                if (id == throwId && fail) { fail = false; throw Exception(808); }
            }
        }
        union Inner { empty : int; owned : Resource!; }
        union Choice { empty : int; owners : Resource![3]; heap : Resource[3]!; nested : Inner[2]; single : Resource!; }
        run(mode : int) : int {
            next = 0; order = 0; fail = true;
            throwId = mode >= 3 ? 1 : 2;
            caught : int = 0;
            try {
                item : Choice;
                if (mode == 0) {
                    source : Resource![3] { new Resource(1), new Resource(2), new Resource(3) };
                    item.owners = #source;
                } else if (mode == 1) {
                    item.heap = new Resource[3];
                } else if (mode == 2) {
                    source : Inner[2];
                    source[0].owned = new Resource(1);
                    source[1].owned = new Resource(2);
                    item.nested = #source;
                } else {
                    item.single = new Resource(1);
                    if (mode == 3) item.single = new Resource(2);
                    else {
                        source : Choice;
                        source.single = new Resource(2);
                        item = #source;
                    }
                }
            } catch (error : Throwable&) { caught = error.getCode(); }
            return caught == 808 ? order : -1;
        }
    )SRC");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int)>("run");
    REQUIRE(run);
    CHECK(run(0) == 321);
    CHECK(run(1) == 321);
    CHECK(run(2) == 21);
    CHECK(run(3) == 12);
    CHECK(run(4) == 12);
}

TEST_CASE("Union ownership cleanup: failed array payload copies destroy their constructed prefix",
          "[gen][union][copy][array][exceptions][union-owner-cleanup][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_array_copy_cleanup;
        copies : int = 0;
        dropped : int = 0;
        failAt : int = 0;
        struct Resource {
            Resource() {}
            Resource(other : const Resource&) {
                ++copies;
                if (copies == failAt) throw Exception(809);
            }
            ~Resource() { ++dropped; }
        }
        union Choice { empty : int; values : Resource[3]; }
        run() : int {
            copies = 0; dropped = 0; failAt = 0;
            {
                values : Resource[3];
                source : Choice;
                source.values = values;
                destination : Choice;
                copies = 0; failAt = 2;
                caught : int = 0;
                try { destination = source; }
                catch (error : Throwable&) { caught = error.getCode(); }
                if (caught != 809 || copies != 2 || dropped != 1) return -1;
                if (source.index() != Choice::Kind::values
                    || destination.index() == Choice::Kind::values) return -2;
            }
            return dropped;
        }
    )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("run")() == 7);
}

TEST_CASE("Union ownership cleanup: strong aliases select nominal alternatives",
          "[gen][union][alias][owner][lifecycle][union-owner-cleanup][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_nominal_alternative_cleanup;
        typedef Token : int;
        typedef Other : int;
        union Choice { first : Token; second : Other; }
        inspectPrimitive(item : const Choice&) : int {
            if (item.index() != Choice::Kind::second) return -1;
            return (int)item.second;
        }
        primitiveDirect(value : int) : int {
            item : Choice = (Other)value;
            return inspectPrimitive(item);
        }
        primitiveTemporary(value : int) : int {
            return inspectPrimitive(Choice((Other)value));
        }
        inspectUnderlying(item : const Choice&) : int {
            if (item.index() != Choice::Kind::first) return -1;
            return (int)item.first;
        }
        underlyingDirect(value : int) : int {
            item : Choice = value;
            return inspectUnderlying(item);
        }
        underlyingTemporary(value : int) : int {
            return inspectUnderlying(Choice(value));
        }
        underlyingExplicit(value : int) : int {
            source : Other = (Other)value;
            return inspectUnderlying(Choice((int)source));
        }
        dropped : int = 0;
        struct Resource {
            value : int;
            Resource(v : int) : value(v) {}
            ~Resource() { ++dropped; }
        }
        typedef FirstOwner : Resource!;
        typedef SecondOwner : Resource!;
        union OwnedChoice { first : FirstOwner; second : SecondOwner; }
        inspectOwned(item : const OwnedChoice&) : int {
            if (item.index() != OwnedChoice::Kind::second) return -1;
            return item.second.value;
        }
        ownerAliasInitialization() : int {
            dropped = 0;
            {
                source : SecondOwner = new Resource(42);
                if (source.value != 42 || (Resource*)source == null) return -1;
                if (dropped != 0) return -2;
            }
            return dropped;
        }
        ownerDirect() : int {
            dropped = 0;
            {
                source : SecondOwner = new Resource(42);
                item : OwnedChoice = source;
                if ((Resource*)source != null || inspectOwned(item) != 42) return -1;
                if (dropped != 0) return -2;
            }
            return dropped;
        }
        ownerTemporary() : int {
            dropped = 0;
            {
                source : SecondOwner = new Resource(42);
                observed : int = inspectOwned(OwnedChoice(source));
                if (observed != 42 || (Resource*)source != null) return -1;
                if (dropped != 1) return -2;
            }
            return dropped;
        }
    )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)(int)>("primitiveDirect")(42) == 42);
    CHECK(jit->lookup_symbol<int(*)(int)>("primitiveTemporary")(42) == 42);
    CHECK(jit->lookup_symbol<int(*)(int)>("underlyingDirect")(42) == 42);
    CHECK(jit->lookup_symbol<int(*)(int)>("underlyingTemporary")(42) == 42);
    CHECK(jit->lookup_symbol<int(*)(int)>("underlyingExplicit")(42) == 42);
    CHECK(jit->lookup_symbol<int(*)()>("ownerAliasInitialization")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("ownerDirect")() == 1);
    CHECK(jit->lookup_symbol<int(*)()>("ownerTemporary")() == 1);

    CHECK(compile_should_fail(R"SRC(
        module unrelated_union_construction_rejected;
        union First { value : int; }
        union Second { value : int; }
        test() { source : First; destination : Second = #source; }
    )SRC", nullptr));
}

TEST_CASE("Union ownership cleanup: aggregate prvalues preserve construction elision",
          "[gen][union][owner][move][elision][lifecycle][union-owner-cleanup][regression]") {
    auto jit = gen_jit(R"SRC(
        module union_aggregate_prvalue_elision;
        dropped : int = 0;
        holders : int = 0;
        struct Resource {
            Resource() {}
            ~Resource() { ++dropped; }
        }
        union Choice { empty : int; owned : Resource!; }
        struct Holder {
            payload : Choice;
            Holder() { payload.owned = new Resource(); }
            ~Holder() { ++holders; }
        }
        classes : int = 0;
        class ClassHolder {
            payload : Choice;
            ClassHolder(first : int, second : int) { payload.owned = new Resource(); }
            ~ClassHolder() { ++classes; }
        }
        union Box { empty : int; holder : Holder; }
        make() : Holder { return Holder(); }
        makeClass() : ClassHolder { return ClassHolder(20, 22); }
        run() : int {
            dropped = 0; holders = 0;
            { direct : Holder = Holder(); }
            if (dropped != 1 || holders != 1) return -1;
            { nested : Holder = Holder(Holder()); }
            if (dropped != 2 || holders != 2) return -2;
            { returned : Holder = make(); }
            if (dropped != 3 || holders != 3) return -3;
            { item : Box = Holder(); }
            if (dropped != 4 || holders != 4) return -4;
            Box(Holder());
            if (holders != 5) return -5;
            return dropped;
        }
        classPrvalues() : int {
            dropped = 0; classes = 0;
            { direct : ClassHolder = ClassHolder(20, 22); }
            if (dropped != 1 || classes != 1) return -1;
            { nested : ClassHolder = ClassHolder(ClassHolder(20, 22)); }
            if (dropped != 2 || classes != 2) return -2;
            { returned : ClassHolder = makeClass(); }
            if (classes != 3) return -3;
            return dropped;
        }
    )SRC");
    REQUIRE(jit);
    CHECK(jit->lookup_symbol<int(*)()>("run")() == 5);
    CHECK(jit->lookup_symbol<int(*)()>("classPrvalues")() == 3);

    CHECK(compile_should_fail(R"SRC(
        module union_aggregate_lvalue_copy_rejected;
        union Choice { empty : int; owned : int!; }
        struct Holder { payload : Choice; }
        test() { source : Holder; copy : Holder = source; }
    )SRC", nullptr));
    CHECK(compile_should_fail(R"SRC(
        module union_class_lvalue_copy_rejected;
        union Choice { empty : int; owned : int!; }
        class Holder { payload : Choice; Holder() {} }
        test() { source : Holder; copy : Holder = source; }
    )SRC", nullptr));
}
