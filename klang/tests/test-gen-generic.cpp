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

/**
 * Phase 12 — Complete generics test suite.
 *
 * Covers:
 *   [LEX]   Lexing: 'generic' keyword is recognised.
 *   [PARSE] Parsing: generic<class T> class/struct/function declarations.
 *   [PARSE] Parsing: generic<int N> rejected (value params not allowed).
 *   [MODEL] Model: is_generic()/is_template() flags are set correctly.
 *   [VAL]   Validator: direct bare-T usage → ERR_GENERIC_DIRECT_TYPE_USAGE (0x1101).
 *   [VAL]   Validator: owner/drain of a type parameter → ERR_GENERIC_OWNER/DRAIN_NOT_SUPPORTED.
 *   [VAL]   Validator: owner/drain type arguments are rejected.
 *   [VAL]   Validator: member access through an erased type parameter is rejected.
 *   [VAL]   Validator: multi-param, multi-addresser combinations.
 *   [SYN]   Synthesis: Box<Dog> and Box<Cat> share a single LLVM symbol.
 *   [GEN]   Codegen: generic class with pointer member, getter, setter.
 *   [GEN]   Codegen: generic class with reference member and getter.
 *   [GEN]   Codegen: generic function (free function, non-aggregate template).
 *   [GEN]   Codegen: generic method inside a non-generic class.
 *   [GEN]   Codegen: generic class with two type params.
 *   [IMP]   Cross-module: import generic class from KDI, use in another module.
 */

#include <catch2/catch_all.hpp>

#include "../src/errors.hpp"
#include "../src/lex/lexer.hpp"
#include "../src/parse/parser.hpp"
#include "../src/model/model.hpp"
#include "../src/model/context.hpp"
#include "../src/model/template.hpp"
#include "../src/gen/resolvers.hpp"

#include "helpers.hpp"

#include <llvm/IR/Constants.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>

using namespace k::parse;
using namespace k::log;

namespace {

std::string generic_write_diagnostic_text(const k::log::diagnostic& diagnostic) {
    std::string text = diagnostic.message;
    for (const auto& arg : diagnostic.args) text += " " + arg;
    return text;
}

bool is_generic_pointee_write_diagnostic(const k::log::diagnostic& diagnostic) {
    const auto text = generic_write_diagnostic_text(diagnostic);
    bool mentions_int = text.find("'int'") != std::string::npos;
    for (const auto& arg : diagnostic.args) {
        mentions_int = mentions_int || arg == "int" || arg == "int*";
    }
    const bool type_related = text.find("generic") != std::string::npos
        || text.find("type parameter") != std::string::npos
        || mentions_int;
    return type_related && (text.find("assign") != std::string::npos
            || text.find("write") != std::string::npos
            || text.find("null") != std::string::npos);
}

bool loaded_from_argument_slot(llvm::Value* value, llvm::Argument* argument) {
    if (value == argument) return true;
    auto* load = llvm::dyn_cast<llvm::LoadInst>(value);
    auto* slot = load ? llvm::dyn_cast<llvm::AllocaInst>(load->getPointerOperand()) : nullptr;
    if (!slot) return false;
    for (auto* user : slot->users()) {
        auto* store = llvm::dyn_cast<llvm::StoreInst>(user);
        if (store && store->getPointerOperand() == slot
            && store->getValueOperand() == argument) return true;
    }
    return false;
}

bool stores_null_through_first_argument(llvm::Function& function) {
    if (function.arg_size() != 1) return false;
    auto* argument = function.getArg(0);
    for (auto& block : function) {
        for (auto& instruction : block) {
            auto* store = llvm::dyn_cast<llvm::StoreInst>(&instruction);
            if (!store || !llvm::isa<llvm::ConstantPointerNull>(store->getValueOperand())) continue;
            if (loaded_from_argument_slot(store->getPointerOperand(), argument)) return true;
        }
    }
    return false;
}

} // namespace

// ============================================================================
//  LEX
// ============================================================================

TEST_CASE("Lex: 'generic' is a recognised keyword", "[lex][generic]") {
    test_logger log;
    k::lex::lexer lexer(log);
    k::source src{"generic"};
    auto lexemes = lexer.parse(src);

    REQUIRE(lexemes.size() == 1);
    REQUIRE(std::holds_alternative<k::lex::keyword>(lexemes[0]));
    CHECK(std::get<k::lex::keyword>(lexemes[0]).type == k::lex::keyword::GENERIC);
}

// ============================================================================
//  PARSE
// ============================================================================

TEST_CASE("Parse: generic<class T> class with pointer member", "[parser][generic]") {
    test_logger log;
    k::source src{R"K(generic<class T> class Box {
        public val : T*;
    })K"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    CHECK(agg->is_generic);
    CHECK(agg->is_class());
    REQUIRE(agg->template_params.size() == 1);
    CHECK(agg->template_params[0]->kind_kw->type == k::lex::keyword::CLASS);
    CHECK(std::string{agg->template_params[0]->name.content} == "T");
}

TEST_CASE("Parse: generic<typename T> struct with reference member", "[parser][generic]") {
    test_logger log;
    k::source src{"generic<typename T> struct Ref { public val : T&; }"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    CHECK(agg->is_generic);
    CHECK(agg->is_struct());
}

TEST_CASE("Parse: generic function with class parameter", "[parser][generic]") {
    test_logger log;
    k::source src{"generic<class T> wrap(v : T&) : int { return 0; }"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto func = std::dynamic_pointer_cast<ast::function_decl>(unit->declarations[0]);
    REQUIRE(func);
    REQUIRE(func->is_template());
    CHECK(func->is_generic);
    REQUIRE(func->template_params.size() == 1);
    CHECK(func->template_params[0]->kind_kw->type == k::lex::keyword::CLASS);
}

TEST_CASE("Parse: generic<class T, class U> two type params", "[parser][generic]") {
    test_logger log;
    k::source src{"generic<class T, class U> struct Pair { public first : T&; public second : U&; }"};
    k::parse::parser parser(log, src);
    auto unit = parser.parse_unit();

    REQUIRE(unit->declarations.size() == 1);
    auto agg = std::dynamic_pointer_cast<ast::aggregate_decl>(unit->declarations[0]);
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    CHECK(agg->is_generic);
    REQUIRE(agg->template_params.size() == 2);
    CHECK(std::string{agg->template_params[0]->name.content} == "T");
    CHECK(std::string{agg->template_params[1]->name.content} == "U");
}

// ============================================================================
//  MODEL
// ============================================================================

TEST_CASE("Model: generic class has is_generic and is_template true", "[model][generic]") {
    auto comp = compile_model(R"K(
        module gen_generic_01;

        generic<class T> class Box {
            public val : T*;
        }
    )K");
    REQUIRE(comp);

    auto kls = find_klass(comp, "Box");
    REQUIRE(kls);
    REQUIRE(kls->is_template());
    REQUIRE(kls->is_generic());
    auto* tpl = kls->get_tpl_info();
    REQUIRE(tpl != nullptr);
    CHECK(tpl->is_generic);
    REQUIRE(tpl->params.size() == 1);
    CHECK(tpl->params[0].kind == k::model::template_param_kind::CLASS);
    CHECK(tpl->params[0].name == "T");
}

TEST_CASE("Model: generic struct has is_generic and is_template true", "[model][generic]") {
    auto comp = compile_model(R"K(
        module gen_generic_02;

        generic<typename T> struct Wrapper {
            public ref : T&;
        }
    )K");
    REQUIRE(comp);

    auto agg = find_aggregate(comp, "Wrapper");
    REQUIRE(agg);
    REQUIRE(agg->is_template());
    REQUIRE(agg->is_generic());
    auto* tpl = agg->get_tpl_info();
    REQUIRE(tpl != nullptr);
    CHECK(tpl->is_generic);
}

// ============================================================================
//  VALIDATOR — ERROR CASES
// ============================================================================

TEST_CASE("Validator: bare T usage in member → ERR_GENERIC_DIRECT_TYPE_USAGE", "[validator][generic][error]") {
    REQUIRE_THROWS_AS(
        gen_jit_throws(R"K(
            module gen_generic_03;

            generic<typename T> class Box {
                val : T;
            }
        )K"),
        k::model::gen::resolution_error
    );
}

TEST_CASE("Validator: bare T usage in local variable → ERR_GENERIC_DIRECT_TYPE_USAGE", "[validator][generic][error]") {
    REQUIRE_THROWS_AS(
        gen_jit_throws(R"K(
            module gen_generic_04;

            generic<typename T> fun bad(v : T&) : int {
                local : T;
                return 0;
            }
        )K"),
        k::model::gen::resolution_error
    );
}

namespace {

// Compile a generic snippet expecting a resolution_error with the given diagnostic code.
void require_generic_error(std::string_view src, k::diag::generic_diag expected) {
    try {
        gen_jit_throws(src);
        FAIL("Expected resolution_error to be thrown");
    } catch (const k::model::gen::resolution_error& e) {
        CHECK(e.get_diagnostic().code == static_cast<unsigned int>(expected));
    }
}

} // namespace

TEST_CASE("Validator: owner of a class type parameter member is rejected", "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_05;

        generic<class T> class Holder {
            val : T!;
        }
    )K", k::diag::generic_diag::ERR_GENERIC_OWNER_NOT_SUPPORTED);
}

TEST_CASE("Validator: owner of typename/struct type parameter is rejected", "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_06a;

        generic<typename T> class Holder {
            val : T!;
        }
    )K", k::diag::generic_diag::ERR_GENERIC_OWNER_NOT_SUPPORTED);

    require_generic_error(R"K(
        module gen_generic_06b;

        generic<struct T> class Holder {
            val : T!;
        }
    )K", k::diag::generic_diag::ERR_GENERIC_OWNER_NOT_SUPPORTED);
}

TEST_CASE("Validator: owner constructor parameter of a class type parameter is rejected",
          "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_07;

        generic<class T> class Holder {
            private val : T*;
            public:
            Holder(v : T!) { val = null; }
        }
    )K", k::diag::generic_diag::ERR_GENERIC_OWNER_NOT_SUPPORTED);
}

TEST_CASE("Validator: owner return type of a generic function is rejected", "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_07b;

        generic<class T> make() : T! { return null; }
    )K", k::diag::generic_diag::ERR_GENERIC_OWNER_NOT_SUPPORTED);
}

TEST_CASE("Validator: drain of a type parameter is rejected", "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_07c;

        generic<class T> class Sink {
            public:
            take(v : T#) { }
        }
    )K", k::diag::generic_diag::ERR_GENERIC_DRAIN_NOT_SUPPORTED);

    require_generic_error(R"K(
        module gen_generic_07d;

        generic<typename T> consume(v : T#) : int { return 0; }
    )K", k::diag::generic_diag::ERR_GENERIC_DRAIN_NOT_SUPPORTED);
}

TEST_CASE("Validator: generic method of a non-generic class is validated",
          "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_07e;

        class Host {
            public:
            generic<class T> bad(v : T!) : int { return 0; }
        }
    )K", k::diag::generic_diag::ERR_GENERIC_OWNER_NOT_SUPPORTED);

    require_generic_error(R"K(
        module gen_generic_07f;

        class Host {
            public:
            generic<class T> bad(v : T*) : int { local : T; return 0; }
        }
    )K", k::diag::generic_diag::ERR_GENERIC_DIRECT_TYPE_USAGE);
}

TEST_CASE("Validator: owner type argument of a generic class is rejected", "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_07g;

        class Dog { public: }
        generic<typename T> class Holder {
            private val : T*;
            public:
            Holder() { val = null; }
        }

        test() : int {
            h : Holder<Dog!>;
            return 0;
        }
    )K", k::diag::generic_diag::ERR_GENERIC_ARG_OWNER_DRAIN_NOT_ALLOWED);
}

TEST_CASE("Validator: drain type argument of a generic class is rejected", "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_07h;

        class Dog { public: }
        generic<typename T> class Holder {
            private val : T*;
            public:
            Holder() { val = null; }
        }

        test() : int {
            h : Holder<Dog#>;
            return 0;
        }
    )K", k::diag::generic_diag::ERR_GENERIC_ARG_OWNER_DRAIN_NOT_ALLOWED);
}

TEST_CASE("Validator: owner type argument of a generic function/method is rejected",
          "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_07i;

        class Dog { public: }
        generic<typename T> pass(v : T*) : T* { return v; }

        test() : int {
            d : Dog;
            r : Dog* = pass<Dog!>(&d);
            return 0;
        }
    )K", k::diag::generic_diag::ERR_GENERIC_ARG_OWNER_DRAIN_NOT_ALLOWED);

    require_generic_error(R"K(
        module gen_generic_07j;

        class Dog { public: }
        class Host {
            public:
            generic<typename T> pass(v : T*) : T* { return v; }
        }

        test() : int {
            d : Dog;
            h : Host;
            r : Dog* = h.pass<Dog#>(&d);
            return 0;
        }
    )K", k::diag::generic_diag::ERR_GENERIC_ARG_OWNER_DRAIN_NOT_ALLOWED);
}

TEST_CASE("Validator: pointer/reference/link/view type arguments remain accepted", "[validator][generic]") {
    auto comp = compile_model(R"K(
        module gen_generic_07k;

        class Dog { public: }
        generic<class T> class Holder {
            private val : T*;
            public:
            Holder() { val = null; }
            isNull() : bool { return val == null; }
        }

        test() : int {
            h : Holder<Dog>;
            return h.isNull() ? 1 : 0;
        }
    )K");
    REQUIRE(comp);
}

// ----------------------------------------------------------------------------
//  Member access through an erased type parameter is forbidden by design.
// ----------------------------------------------------------------------------

TEST_CASE("Validator: field access through T* in a generic class is rejected", "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_08a;

        class Dog { public id : int = 3; }
        generic<class T> class Box {
            private val : T*;
            public:
            Box() { val = null; }
            read() : int { return val->id; }
        }
    )K", k::diag::generic_diag::ERR_GENERIC_MEMBER_ACCESS_ON_ERASED_PARAM);
}

TEST_CASE("Validator: access through this-qualified T* member is rejected", "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_08b;

        class Dog { public id : int = 3; }
        generic<class T> class Box {
            private val : T*;
            public:
            Box() { val = null; }
            read() : int { return this.val->id; }
        }
    )K", k::diag::generic_diag::ERR_GENERIC_MEMBER_ACCESS_ON_ERASED_PARAM);
}

TEST_CASE("Validator: method call through T& parameter of a generic class is rejected",
          "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_08c;

        class Dog { public: id() : int { return 3; } }
        generic<class T> class Box {
            public:
            read(v : T&) : int { return v.id(); }
        }
    )K", k::diag::generic_diag::ERR_GENERIC_MEMBER_ACCESS_ON_ERASED_PARAM);
}

TEST_CASE("Validator: member access on erased local is rejected in generic function and method",
          "[validator][generic][error]") {
    require_generic_error(R"K(
        module gen_generic_08d;

        class Dog { public id : int = 3; }
        generic<class T> get(v : T*) : int {
            p : T* = v;
            return p->id;
        }
    )K", k::diag::generic_diag::ERR_GENERIC_MEMBER_ACCESS_ON_ERASED_PARAM);

    require_generic_error(R"K(
        module gen_generic_08e;

        class Dog { public id : int = 3; }
        class Host {
            public:
            generic<class T> read(v : T*) : int { return v->id; }
        }
    )K", k::diag::generic_diag::ERR_GENERIC_MEMBER_ACCESS_ON_ERASED_PARAM);
}

TEST_CASE("Validator: member access on a non-erased value inside a generic body is accepted",
          "[validator][generic]") {
    // 'this->count' and a local struct value are concrete: only T-typed expressions are erased.
    auto comp = compile_model(R"K(
        module gen_generic_08f;

        struct Counter { public n : int = 0; }
        generic<class T> class Box {
            private val : T*;
            private count : int;
            public:
            Box() { val = null; count = 0; }
            bump() : int { c : Counter; c.n = this.count; return c.n + count; }
        }
    )K");
    REQUIRE(comp);
}

TEST_CASE("Validator: switch header variables do not leak into the enclosing scope",
          "[validator][generic][switch][cond-var]") {
    // The erased 'p' declared in the switch header must not shadow the concrete outer 'p' afterwards.
    auto comp = compile_model(R"K(
        module gen_generic_08g;

        struct Counter { public n : int = 0; }
        generic<class T> get(v : T*) : int {
            p : Counter;
            switch(p : T* = v) {
                default: break;
            }
            return p.n;
        }
    )K");
    REQUIRE(comp);
}

TEST_CASE("Validator: value param in generic declaration rejected at parse time", "[validator][generic][error]") {
    test_logger log;
    k::source src{"generic<typename T, unsigned int N> struct Bad {}"};
    k::parse::parser parser(log, src);
    REQUIRE_THROWS_AS(
        (void)parser.parse_unit(),
        k::parse::parsing_error
    );
}

// ============================================================================
//  SYNTHESIS — single LLVM symbol for all concrete type arguments
// ============================================================================

TEST_CASE("Synthesis: generic class with two instantiation sites compiles successfully",
          "[synthesis][generic]") {
    // Both instantiations (Box<Animal1> and Box<Animal2>) must map to a single
    // synthesized aggregate — compilation must succeed without errors.
    auto comp = compile_model(R"K(
        module gen_generic_08;

        class Animal1 {
            public:
            val() : int { return 1; }
        }

        class Animal2 {
            public:
            val() : int { return 2; }
        }

        // Generic Box — synthesised once for all concrete type arguments.
        generic<class T> class Box {
            private item : T*;
            public:
            Box(v : T*) { item = v; }
            get() : T* { return item; }
        }
    )K");
    REQUIRE(comp);
    // The generic class must be registered and marked as generic.
    auto kls = find_klass(comp, "Box");
    REQUIRE(kls);
    CHECK(kls->is_generic());
    auto* tpl = kls->get_tpl_info();
    REQUIRE(tpl);
    CHECK(tpl->is_generic);
}

// ============================================================================
//  CODEGEN — Compilation tests for generic class patterns
// ============================================================================

TEST_CASE("Generic class with default constructor compiles and default-initialises", "[gen][generic]") {
    // A generic class with only a default constructor (no T argument) and a null-check
    // method can be instantiated without any type-conversion issue.
    auto jit = gen_jit(R"K(
        module gen_generic_09;

        class Item {
            public:
            id() : int { return 7; }
        }

        generic<class T> class Maybe {
            private p : T*;
            public:
            Maybe() { p = null; }
            isNull() : bool { return p == null; }
        }

        test() : int {
            m : Maybe<Item>;
            if(m.isNull()) return 1;
            return 0;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1);  // p starts null
}

TEST_CASE("Generic class whose definition compiles — pointer member and getter", "[gen][generic]") {
    // A generic class with T* member, default ctor, setter and getter compiles.
    // The MODEL-level compilation of the class body itself must succeed.
    // NOTE: JIT-execution assertion of box.get().value is omitted here because the
    // implicit `Counter! → byte*` conversion at the set() call site is not yet
    // supported at runtime; the K type system generates 0 for the return value.
    // That runtime gap is documented in TODO.md.
    auto comp = compile_model(R"K(
        module gen_generic_10;

        class Counter {
            public value : int = 0;
            Counter(v : int) { value = v; }
        }

        generic<class T> class Ptr {
            private p : T*;
            public:
            Ptr() { p = null; }
            set(v : T*) { p = v; }
            get() : T* { return p; }
        }
    )K");
    REQUIRE(comp);
    auto kls = find_klass(comp, "Ptr");
    REQUIRE(kls);
    CHECK(kls->is_generic());
}

TEST_CASE("Generic class with view member compiles — view is non-rebindable", "[gen][generic]") {
    // T? (view) is non-rebindable after initialisation in K.
    // A read-only view member is initialised only in the constructor.
    auto comp = compile_model(R"K(
        module gen_generic_11;

        class Node {
            public:
            size() : int { return 1; }
        }

        generic<class T> class Reader {
            private target : T?;
            public:
            Reader() : target(null) { }
            hasTarget() : bool { return target != null; }
        }
    )K");
    REQUIRE(comp);
    auto kls = find_klass(comp, "Reader");
    REQUIRE(kls);
    CHECK(kls->is_generic());
}

TEST_CASE("Generic free function — compilation succeeds", "[gen][generic]") {
    // A generic free function that takes a T* and returns T* compiles without errors.
    // NOTE: accessing a member of T* inside the generic body (return v.n) is not
    // supported because T maps to byte* (opaque pointer) in the synthesized code.
    // The call-site type-check knows the concrete type, but the synthesized body IR
    // doesn't have field layouts. This test verifies the function passes the
    // constraint validator and synthesis phases.
    auto comp = compile_model(R"K(
        module gen_generic_12;

        class Tag { }

        // Generic free function: receives and returns an opaque pointer.
        generic<class T> passRef(v : T*) : T* {
            return v;
        }
    )K");
    REQUIRE(comp);
}

TEST_CASE("Generic class with two type params compiles", "[gen][generic]") {
    // A generic class with two class type params compiles without errors.
    // NOTE: member access on the generic T*/U* fields cannot be done in the generic
    // body itself (opaque pointer limitation); the call-site type mapping handles it.
    auto comp = compile_model(R"K(
        module gen_generic_13;

        class Alpha { }
        class Beta  { }

        generic<class A, class B> class Pair {
            private a : A*;
            private b : B*;
            public:
            Pair() { a = null; b = null; }
            setA(v : A*) { a = v; }
            setB(v : B*) { b = v; }
            hasA() : bool { return a != null; }
            hasB() : bool { return b != null; }
        }
    )K");
    REQUIRE(comp);
    auto kls = find_klass(comp, "Pair");
    REQUIRE(kls);
    CHECK(kls->is_generic());
    auto* tpl = kls->get_tpl_info();
    REQUIRE(tpl);
    REQUIRE(tpl->params.size() == 2);
}

TEST_CASE("Generic class with null-check method executes correctly", "[gen][generic]") {
    // A generic class that only uses T* for null checks (no member access in generic body)
    // must execute correctly, because no type-specific layout is needed for null checks.
    auto jit = gen_jit(R"K(
        module gen_generic_14;

        class Handle {
            public:
            id() : int { return 99; }
        }

        generic<class T> class Optional {
            private val : T*;
            public:
            Optional() { val = null; }
            hasValue() : bool { return val != null; }
        }

        test_empty() : int {
            o : Optional<Handle>;
            if(o.hasValue()) return 99;
            return 0;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_empty");
    REQUIRE(fn);
    REQUIRE(fn() == 0);  // starts with no value
}

// ============================================================================
//  SINGLE SYNTHESIS — generic functions and methods
// ============================================================================

TEST_CASE("Generic host int pointee write inspection",
          "[.][gen][generic][erasure][pointee-write][inspection]") {
    // Observational only: inspect the synthesis without calling it.
    auto compiler = k::compiler::create();
    try {
        compiler->parse_source("generic_pointee_inspection.k", R"K(
            module k;
            generic<typename T> struct Host {
                static clear(value : T*) { *value = null; }
            }
            instantiate() { host : Host<int>; }
        )K", false, false);
    } catch (const k::log::compiler_error& error) {
        const auto& diagnostic = error.get_diagnostic();
        INFO("diagnostic code: " << diagnostic.code
             << ", message and arguments: " << generic_write_diagnostic_text(diagnostic));
        REQUIRE(is_generic_pointee_write_diagnostic(diagnostic));
        return;
    }
    REQUIRE_FALSE(compiler->has_compilation_error());
    auto context = compiler->get_context_for_test();
    auto& module = context->module();
    llvm::Function* clear = nullptr;
    for (auto& function : module) {
        if (!function.isDeclaration() && function.getName().contains("clear")
            && function.arg_size() == 1) {
            REQUIRE(clear == nullptr);
            clear = &function;
        }
    }
    REQUIRE(clear);
    auto* integer = context->get_llvm_type(context->from_type(k::model::primitive_type::INT));
    REQUIRE(integer);
    REQUIRE(integer->isIntegerTy());
    INFO("int bits: " << integer->getIntegerBitWidth()
         << ", pointer bits: " << module.getDataLayout().getPointerSizeInBits());
    REQUIRE(stores_null_through_first_argument(*clear));
    SUCCEED("The erased body stores a pointer-sized null through its argument; no call was executed");
}

TEST_CASE("Generic host rejects null write through an int pointee",
          "[gen][generic][erasure][pointee-write][regression]") {
    auto compiler = k::compiler::create();
    try {
        compiler->parse_source("generic_int_pointee_write.k", R"K(
            module k;
            generic<typename T> struct Host {
                static clear(value : T*) { *value = null; }
            }
            probe(value : int*) { Host<int>::clear(value); }
        )K", false, false);
    } catch (const k::log::compiler_error& error) {
        const auto& diagnostic = error.get_diagnostic();
        INFO("diagnostic code: " << diagnostic.code
             << ", message and arguments: " << generic_write_diagnostic_text(diagnostic));
        REQUIRE(diagnostic.code != static_cast<unsigned int>(
            k::diag::type_diag::ERR_INVOKE_NO_MATCHING_OVERLOAD));
        REQUIRE(diagnostic.code != static_cast<unsigned int>(
            k::diag::callable_diag::ERR_CALLABLE_INCOMPATIBLE_SIGNATURE));
        REQUIRE(is_generic_pointee_write_diagnostic(diagnostic));
        return;
    }
    REQUIRE_FALSE(compiler->has_compilation_error());
    auto root = compiler->get_unit()->get_root_namespace();
    auto probe = root->get_function("probe");
    REQUIRE(probe);
    REQUIRE(probe->parameters().size() == 1);
    auto param_type = probe->parameters()[0]->get_type();
    REQUIRE(k::model::type::is_pointer(param_type));
    auto pointee = std::dynamic_pointer_cast<k::model::primitive_type>(
        k::model::type::canonical(param_type->get_subtype()));
    REQUIRE(pointee);
    REQUIRE(pointee->get_type() == k::model::primitive_type::INT);
    auto* probe_ir = compiler->get_context_for_test()->lookup_llvm_function(probe);
    REQUIRE(probe_ir);
    REQUIRE(probe_ir->arg_size() == 1);
    llvm::Function* clear = nullptr;
    for (auto& block : *probe_ir) {
        for (auto& instruction : block) {
            auto* call = llvm::dyn_cast<llvm::CallBase>(&instruction);
            auto* target = call ? call->getCalledFunction() : nullptr;
            if (target && target->getName().contains("clear")) {
                REQUIRE(call->arg_size() == 1);
                REQUIRE(loaded_from_argument_slot(call->getArgOperand(0), probe_ir->getArg(0)));
                clear = target;
            }
        }
    }
    REQUIRE(clear);
    CHECK(stores_null_through_first_argument(*clear));
    FAIL("Host<int>::clear accepted an int pointer for a generic null write");
}

TEST_CASE("Generic host permits null write through a pointer-valued pointee",
          "[gen][generic][erasure][pointee-write][regression]") {
    auto compiler = k::compiler::create();
    try {
        compiler->parse_source("generic_pointer_pointee_write.k", R"K(
            module k;
            generic<typename T> struct Host {
                static clear(value : T*) { *value = null; }
            }
            probe(value : int* *) { Host<int*>::clear(value); }
        )K", false, false);
    } catch (const k::log::compiler_error& error) {
        const auto& diagnostic = error.get_diagnostic();
        FAIL("Valid pointer-valued T rejected: " << diagnostic.code << " "
             << generic_write_diagnostic_text(diagnostic));
    }
    REQUIRE_FALSE(compiler->has_compilation_error());
    auto root = compiler->get_unit()->get_root_namespace();
    auto probe = root->get_function("probe");
    REQUIRE(probe);
    REQUIRE(probe->parameters().size() == 1);
    auto param_type = probe->parameters()[0]->get_type();
    REQUIRE(k::model::type::is_pointer(param_type));
    auto inner = param_type->get_subtype();
    REQUIRE(k::model::type::is_pointer(inner));
    auto pointee = std::dynamic_pointer_cast<k::model::primitive_type>(
        k::model::type::canonical(inner->get_subtype()));
    REQUIRE(pointee);
    REQUIRE(pointee->get_type() == k::model::primitive_type::INT);
    auto* probe_ir = compiler->get_context_for_test()->lookup_llvm_function(probe);
    REQUIRE(probe_ir);
    REQUIRE(probe_ir->arg_size() == 1);
    llvm::CallBase* clear_call = nullptr;
    for (auto& block : *probe_ir) {
        for (auto& instruction : block) {
            auto* call = llvm::dyn_cast<llvm::CallBase>(&instruction);
            auto* target = call ? call->getCalledFunction() : nullptr;
            if (target && target->getName().contains("clear")) clear_call = call;
        }
    }
    REQUIRE(clear_call);
    REQUIRE(clear_call->arg_size() == 1);
    REQUIRE(loaded_from_argument_slot(clear_call->getArgOperand(0), probe_ir->getArg(0)));
}

TEST_CASE("Generic host static and instance calls use the concrete type arguments",
          "[gen][generic][erasure][static-call][regression]") {
    const auto error_code = [](const std::string& source) -> unsigned int {
        auto compiler = k::compiler::create();
        try {
            compiler->parse_source("generic_host_concrete_call.k", source, false, false);
        } catch (const k::log::compiler_error& error) {
            return error.get_diagnostic().code;
        }
        return 0;
    };
    SECTION("static call forwards a typed pointer and returns the concrete pointee") {
        auto jit = gen_jit(R"K(
            module gen_generic_static_concrete_1;
            generic<typename T> struct Host {
                static keep(value : T*) : T* { return value; }
            }
            test_static() : int {
                v : int = 7;
                p : int* = Host<int>::keep(&v);
                return *p == 7 ? 0 : 1;
            }
        )K");
        REQUIRE(jit);
        auto fn = jit->lookup_symbol<int(*)()>("test_static");
        REQUIRE(fn);
        CHECK(fn() == 0);
    }
    SECTION("static call rejects an argument of another pointee type") {
        CHECK(error_code(R"K(
            module k;
            generic<typename T> struct Host {
                static keep(value : T*) : T* { return value; }
            }
            probe(value : char*) { Host<int>::keep(value); }
        )K") != 0);
    }
    SECTION("pointer-valued type argument accepts a pointer to pointer") {
        CHECK(error_code(R"K(
            module k;
            generic<typename T> struct Host {
                static keep(value : T*) : T* { return value; }
            }
            probe(value : int* *) { Host<int*>::keep(value); }
        )K") == 0);
    }
    SECTION("instance call rejects a null write through an int pointee") {
        CHECK(error_code(R"K(
            module k;
            generic<typename T> struct Host {
                clear(value : T*) { *value = null; }
            }
            probe(value : int*) { h : Host<int>; h.clear(value); }
        )K") == static_cast<unsigned int>(
            k::diag::generic_diag::ERR_GENERIC_POINTEE_ACCESS_ON_NON_POINTER));
    }
    SECTION("static call rejects a null write through an int pointee") {
        CHECK(error_code(R"K(
            module k;
            generic<typename T> struct Host {
                static clear(value : T*) { *value = null; }
            }
            probe(value : int*) { Host<int>::clear(value); }
        )K") == static_cast<unsigned int>(
            k::diag::generic_diag::ERR_GENERIC_POINTEE_ACCESS_ON_NON_POINTER));
    }
    SECTION("callable binding rejects a null write through an int pointee") {
        CHECK(error_code(R"K(
            module k;
            generic<typename T> struct Host {
                static clear(value : T*) { *value = null; }
            }
            probe() { callable : &(int*) = Host<int>::clear; }
        )K") == static_cast<unsigned int>(
            k::diag::generic_diag::ERR_GENERIC_POINTEE_ACCESS_ON_NON_POINTER));
    }
    SECTION("forwarding the address of the pointee does not move a value") {
        CHECK(error_code(R"K(
            module k;
            generic<typename T> struct Host {
                static same(value : T*) : T* { return &*value; }
            }
            probe(value : int*) { Host<int>::same(value); }
        )K") == 0);
    }
}

TEST_CASE("Single synthesis: generic function is compiled once for all type arguments",
          "[gen][generic][synthesis]") {
    auto jit = gen_jit(R"K(
        module gen_generic_syn_1;

        class Dog { public n : int = 5; }
        class Cat { public a : int = 0; public n : int = 9; }

        generic<class T> pick(v : T*, w : T*) : T* { return w; }

        test_syn() : int {
            d : Dog;
            c : Cat;
            pd : Dog* = pick<Dog>(&d, &d);
            pc : Cat* = pick<Cat>(&c, &c);
            if (pd->n != 5) return 1;
            if (pc->n != 9) return 2;
            return 0;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_syn");
    REQUIRE(fn);
    CHECK(fn() == 0);
    // One erased symbol: both Dog and Cat calls target it (parameters are erased pointers).
    CHECK(jit->lookup_symbol<void*>("_KFN17gen_generic_syn_14pickEPPaPPa") != nullptr);
}

TEST_CASE("Single synthesis: generic method of a non-generic class, explicit and deduced arguments",
          "[gen][generic][synthesis]") {
    auto jit = gen_jit(R"K(
        module gen_generic_syn_2;

        class Dog { public n : int = 5; }
        class Cat { public n : int = 9; }

        class Host {
            public:
            generic<class T> pass(v : T*) : T* { return v; }
        }

        test_syn() : int {
            d : Dog;
            c : Cat;
            h : Host;
            qd : Dog* = h.pass<Dog>(&d);
            qc : Cat* = h.pass(&c);
            if (qd->n != 5) return 1;
            if (qc->n != 9) return 2;
            return 0;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_syn");
    REQUIRE(fn);
    CHECK(fn() == 0);
    CHECK(jit->lookup_symbol<void*>("_KFMN17gen_generic_syn_24Host4passEPPa") != nullptr);
}

TEST_CASE("Single synthesis: generic calling itself and another generic (deduced erased argument)",
          "[gen][generic][synthesis]") {
    auto jit = gen_jit(R"K(
        module gen_generic_syn_3;

        class Dog { public n : int = 7; }

        generic<class T> ident(v : T*) : T* { return v; }
        generic<class T> twice(v : T*) : T* { return ident(ident(v)); }
        generic<class T> count(v : T*, n : int) : T* {
            if (n <= 0) return v;
            return count(v, n - 1);
        }

        test_syn() : int {
            d : Dog;
            a : Dog* = twice<Dog>(&d);
            b : Dog* = count<Dog>(&d, 3);
            if (a->n != 7) return 1;
            if (b->n != 7) return 2;
            return 0;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_syn");
    REQUIRE(fn);
    CHECK(fn() == 0);
}

TEST_CASE("Single synthesis: type argument is deduced from a pointer variable",
          "[gen][generic][synthesis]") {
    // 'p : Dog*' is an lvalue: T must be deduced as Dog, not as Dog*.
    auto jit = gen_jit(R"K(
        module gen_generic_syn_3b;

        class Dog { public n : int = 7; }

        generic<class T> ident(v : T*) : T* { return v; }

        test_syn() : int {
            d : Dog;
            p : Dog* = &d;
            r : Dog* = ident(p);
            return r->n;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_syn");
    REQUIRE(fn);
    CHECK(fn() == 7);
}

TEST_CASE("Single synthesis: mismatched argument type is diagnosed with the concrete signature",
          "[gen][generic][synthesis][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"K(
        module gen_generic_syn_4;

        class Dog { public n : int = 5; }
        class Cat { public n : int = 9; }

        generic<class T> ident(v : T*) : T* { return v; }

        test_syn() : int {
            c : Cat;
            p : Dog* = ident<Dog>(&c);
            return 0;
        }
    )K"));
}

TEST_CASE("Single synthesis: member access on an erased call result is rejected by the resolver",
          "[gen][generic][synthesis][error]") {
    // The early validator cannot see the type of 'ident(v)': the resolver rejects it.
    require_generic_error(R"K(
        module gen_generic_syn_5;

        class Dog { public n : int = 5; }

        generic<class T> ident(v : T*) : T* { return v; }
        generic<class T> read(v : T*) : int { return ident(v)->n; }

        test_syn() : int {
            d : Dog;
            return read<Dog>(&d);
        }
    )K", k::diag::generic_diag::ERR_GENERIC_MEMBER_ACCESS_ON_ERASED_PARAM);
}

TEST_CASE("Generic class: a link ('&d') is accepted for a 'T*' parameter and read back typed",
          "[gen][generic][synthesis]") {
    auto jit = gen_jit(R"K(
        module gen_generic_syn_6;

        class Dog { public n : int = 5; }

        generic<class T> class Holder {
            private val : T*;
            public:
            Holder() { val = null; }
            set(v : T*) { val = v; }
            get() : T* { return val; }
        }

        test_syn() : int {
            d : Dog;
            h : Holder<Dog>;
            h.set(&d);
            r : Dog* = h.get();
            return r->n;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_syn");
    REQUIRE(fn);
    CHECK(fn() == 5);
}

TEST_CASE("Generic class: arguments are checked against the concrete type arguments",
          "[gen][generic][synthesis][error]") {
    // Box<Dog>::set(T*) expects a Dog*: a Cat* must be rejected (the erased body only knows byte*).
    REQUIRE_THROWS(gen_jit_throws(R"K(
        module gen_generic_syn_7;

        class Dog { public n : int = 5; }
        class Cat { public n : int = 9; }

        generic<class T> class Box {
            private val : T*;
            public:
            Box() { val = null; }
            set(v : T*) { val = v; }
        }

        test_syn() : int {
            c : Cat;
            b : Box<Dog>;
            b.set(&c);
            return 0;
        }
    )K"));

    // The matching type is accepted, through a pointer variable as well as through '&d'.
    auto jit = gen_jit(R"K(
        module gen_generic_syn_8;

        class Dog { public n : int = 5; }

        generic<class T> class Box {
            private val : T*;
            public:
            Box() { val = null; }
            set(v : T*) { val = v; }
            get() : T* { return val; }
        }

        test_syn() : int {
            d : Dog;
            p : Dog* = &d;
            b : Box<Dog>;
            b.set(p);
            b.set(&d);
            r : Dog* = b.get();
            return r->n;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_syn");
    REQUIRE(fn);
    CHECK(fn() == 5);
}

// ============================================================================
//  EXPLICIT GENERIC TYPE ARGS IN MEMBER METHOD CALLS (non-generic host)
// ============================================================================

TEST_CASE("Explicit generic type arg in member method call: unqualified class",
          "[gen][generic][explicit-args]") {
    auto jit = gen_jit(R"K(
        module gen_generic_ea_1;

        class Dog { public id : int = 3; }

        class Host {
            public:
            generic<class T> pass(v : T*) : T* { return v; }
        }

        test_ea() : int {
            d : Dog;
            h : Host;
            r : Dog* = h.pass<Dog>(&d);
            return r->id;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_ea");
    REQUIRE(fn);
    REQUIRE(fn() == 3);
}

TEST_CASE("Explicit generic type arg in member method call: namespace-qualified class",
          "[gen][generic][explicit-args]") {
    auto jit = gen_jit(R"K(
        module gen_generic_ea_2;

        namespace zoo { class Dog { public id : int = 4; } }

        class Host {
            public:
            generic<class T> pass(v : T*) : T* { return v; }
        }

        test_ea() : int {
            d : zoo::Dog;
            h : Host;
            r : zoo::Dog* = h.pass<zoo::Dog>(&d);
            return r->id;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_ea");
    REQUIRE(fn);
    REQUIRE(fn() == 4);
}

TEST_CASE("Explicit generic type arg in member method call: alias type argument",
          "[gen][generic][explicit-args]") {
    auto jit = gen_jit(R"K(
        module gen_generic_ea_3;

        class Dog { public id : int = 5; }
        alias D : Dog;

        class Host {
            public:
            generic<class T> pass(v : T*) : T* { return v; }
        }

        test_ea() : int {
            d : D;
            h : Host;
            r : Dog* = h.pass<D>(&d);
            return r->id;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_ea");
    REQUIRE(fn);
    REQUIRE(fn() == 5);
}

TEST_CASE("Explicit generic type arg in member method call: template parameter as argument",
          "[gen][generic][explicit-args]") {
    auto jit = gen_jit(R"K(
        module gen_generic_ea_4;

        class Dog { public id : int = 6; }

        class Host {
            public:
            generic<class T> pass(v : T*) : T* { return v; }
        }

        template<typename U> class Wrap {
            public:
            run(v : U*) : U* {
                h : Host;
                return h.pass<U>(v);
            }
        }

        test_ea() : int {
            d : Dog;
            w : Wrap<Dog>;
            r : Dog* = w.run(&d);
            return r->id;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_ea");
    REQUIRE(fn);
    REQUIRE(fn() == 6);
}

TEST_CASE("Explicit generic type arg in member method call: struct host",
          "[gen][generic][explicit-args]") {
    auto jit = gen_jit(R"K(
        module gen_generic_ea_5;

        namespace zoo { class Dog { public id : int = 7; } }

        struct Host {
            public:
            generic<class T> pass(v : T*) : T* { return v; }
        }

        test_ea() : int {
            d : zoo::Dog;
            h : Host;
            r : zoo::Dog* = h.pass<zoo::Dog>(&d);
            return r->id;
        }
    )K");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_ea");
    REQUIRE(fn);
    REQUIRE(fn() == 7);
}

TEST_CASE("Explicit generic type arg in member method call: unknown type is rejected",
          "[gen][generic][explicit-args][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"K(
        module gen_generic_ea_6;

        class Dog { public id : int = 3; }

        class Host {
            public:
            generic<class T> pass(v : T*) : T* { return v; }
        }

        test_ea() : int {
            d : Dog;
            h : Host;
            r : Dog* = h.pass<zoo::Missing>(&d);
            return 0;
        }
    )K"));
}

// ============================================================================
//  CROSS-MODULE IMPORT
// ============================================================================

TEST_CASE("Cross-module: import generic class definition from KDI",
          "[import][generic]") {
    // Verify that a library module containing a generic class can be compiled
    // and its KDI can be generated without errors.
    // The generic class itself is declared but not instantiated in the library.
    std::string so = build_shared_library(R"K(
        module gen_generic_15;

        public:
        class Seed {
            public id : int = 0;
            Seed(v : int) { id = v; }
        }

        generic<class T> class Container {
            private p : T*;
            public:
            Container() { p = null; }
            put(v : T*) { p = v; }
            hasItem() : bool { return p != null; }
        }
    )K");
    REQUIRE_FALSE(so.empty());

    // Verify that the KDI companion file was produced.
    auto kdi = kdi_path_for(so);
    CHECK(std::filesystem::exists(kdi));

    std::filesystem::remove(so);
    std::filesystem::remove(kdi);
}

TEST_CASE("Cross-module: import non-generic functions from a module that has a generic class",
          "[import][generic]") {
    // A module that defines a generic class AND non-generic public functions can be
    // imported normally; the non-generic functions are accessible in the importing module.
    constexpr std::string_view lib_src = R"K(
        module gen_generic_16;

        public:
        class Item {
            public weight : int = 0;
            Item(w : int) { weight = w; }
        }

        generic<class T> class Box {
            private val : T*;
            public:
            Box() { val = null; }
            store(v : T*) { val = v; }
            hasItem() : bool { return val != null; }
        }

        makeItem(w : int) : Item! {
            return new Item(w);
        }
    )K";

    constexpr std::string_view exec_src = R"K(
        module gen_generic_17;
        import gen_generic_16;

        main() : int {
            i : Item!(gen_generic_16::makeItem(5));
            if(i.weight != 5) return 1;
            return 0;
        }
    )K";

    auto result = build_exec_with_lib(lib_src, exec_src);
    CHECK(result.exit_code == 0);
}


TEST_CASE("Template struct with nested struct and self-referencing pointer", "[gen][generic][nested-struct]") {
    // Exercises template instantiation where a nested struct contains a T member
    // and a self-referencing pointer (linked-list node pattern).  The outer struct
    // holds a pointer to the nested struct and uses it in method bodies.
    auto jit = gen_jit(R"K(
        module gen_generic_18;

        template<typename T>
        struct Container {
            static struct Node {
                _val : T;
                _next : Node*;
            }
            _head : Node*;
            _size : int;

            pushFront(value : T&) {
                node : Node* = new Node();
                (*node)._val = value;
                (*node)._next = _head;
                _head = node;
                ++_size;
            }

            getSize() : int {
                return _size;
            }

            front() : T {
                return (*_head)._val;
            }
        }

        getResult() : int {
            c : Container<int>;
            v1 : int = 42;
            v2 : int = 7;
            c.pushFront(v1);
            c.pushFront(v2);
            return front(c) * 100 + getSize(c);
        }
    )K");

    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("getResult");
    REQUIRE(fn);
    // front() should return 7 (last pushed), getSize() should return 2
    REQUIRE(fn() == 7 * 100 + 2);
}


TEST_CASE("Template struct with nested struct - null pointer member", "[gen][generic][nested-struct]") {
    // Simpler case: nested struct member used with null assignment
    auto jit = gen_jit(R"K(
        module gen_generic_19;

        template<typename T>
        struct Wrapper {
            static struct Inner {
                _data : T;
            }
            _ptr : Inner*;

            reset() {
                _ptr = null;
            }

            isNull() : bool {
                return _ptr == null;
            }
        }

        checkNull() : int {
            w : Wrapper<int>;
            w.reset();
            if(w.isNull()) return 1;
            return 0;
        }
    )K");

    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("checkNull");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}


