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
 * Tests for exception handling: throw, try-catch, throws clause, contract verification.
 *
 * Hosted throwable types derive from ::k::Throwable (auto-imported from the stdlib).
 * Bootstrap module k can also exercise struct exceptions without that hierarchy.
 */

#include <catch2/catch_all.hpp>

#include "helpers.hpp"
#include "../src/errors.hpp"
#include "../src/model/mangler.hpp"

#include <llvm/IR/Instructions.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/GlobalVariable.h>

#include <algorithm>
#include <cerrno>
#include <exception>
#include <sys/wait.h>
#include <unistd.h>

TEST_CASE("Imported exception aliases enforce call contracts",
          "[gen][exceptions][contract][import][alias][regression]") {
    TmpKdi lib(R"K(
        module alias_call_contract;
        public class Failure : public Exception {}
        public typedef FailureAlias : Failure;
        public struct Value {
            Value() throws(Failure) {}
        }
        public work() throws(Failure) {}
    )K", true);
    auto metadata = kdi::kdi_read_cbor_file(lib.kdi_path);
    auto value = std::find_if(metadata.unit.root_ns.aggregates.begin(),
        metadata.unit.root_ns.aggregates.end(),
        [](const auto& entry) { return entry.name == "Value"; });
    REQUIRE(value != metadata.unit.root_ns.aggregates.end());
    auto ctor = std::find_if(value->constructors.begin(), value->constructors.end(),
        [](const auto& entry) { return entry.params.empty(); });
    REQUIRE(ctor != value->constructors.end());
    ctor->throws_spec = std::vector<kdi::kdi_type>{
        kdi::kdi_type::make_alias("alias_call_contract::FailureAlias")};
    auto work = std::find_if(metadata.unit.root_ns.functions.begin(), metadata.unit.root_ns.functions.end(),
        [](const auto& entry) { return entry.name == "work"; });
    REQUIRE(work != metadata.unit.root_ns.functions.end());
    work->throws_spec = {kdi::kdi_type::make_alias("alias_call_contract::FailureAlias")};
    REQUIRE(kdi::kdi_write_cbor_file(metadata, lib.kdi_path));

    auto make_compiler = [&]() {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_explicit_path("alias_call_contract", lib.kdi_path);
        resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
        compiler->set_file_resolver(resolver);
        return compiler;
    };
    auto declared = make_compiler();
    REQUIRE_NOTHROW(declared->parse_source("alias_call_declared.k", R"K(
        module alias_call_declared;
        import alias_call_contract;
        use() throws(alias_call_contract::Failure) {
            alias_call_contract::work();
            value: alias_call_contract::Value;
        }
    )K", false, false));
    auto ns = declared->get_unit()->get_root_namespace()->get_child_namespace("alias_call_contract");
    REQUIRE(ns);
    auto imported_work = ns->get_function("work");
    auto imported_value = ns->get_aggregate("Value");
    auto imported_alias = ns->get_alias("FailureAlias");
    auto imported_failure = ns->get_aggregate("Failure");
    REQUIRE(imported_work);
    REQUIRE(imported_value);
    REQUIRE(imported_alias);
    REQUIRE(imported_failure);
    REQUIRE(imported_work->get_throws_spec().size() == 1);
    REQUIRE_FALSE(imported_value->constructors().empty());
    REQUIRE(imported_value->constructors()[0]->get_throws_spec().size() == 1);
    auto alias = imported_alias->get_declared_type();
    REQUIRE(std::dynamic_pointer_cast<k::model::alias_type>(alias));
    CHECK(imported_work->get_throws_spec()[0] == alias);
    CHECK(imported_value->constructors()[0]->get_throws_spec()[0] == alias);
    CHECK_FALSE(k::model::type::are_equal(alias, imported_failure->get_struct_type()));

    auto unhandled = Catch::Matchers::Predicate<k::log::compiler_error>(
        [](const auto& error) {
            return error.get_diagnostic().message.find("neither caught nor declared") != std::string::npos;
        }, "rejects an unhandled aliased exception");
    REQUIRE_THROWS_MATCHES(make_compiler()->parse_source("alias_call_rejected.k", R"K(
        module alias_call_rejected;
        import alias_call_contract;
        use() throws() { alias_call_contract::work(); }
    )K", false, false), k::log::compiler_error, unhandled);
    REQUIRE_THROWS_MATCHES(make_compiler()->parse_source("alias_ctor_rejected.k", R"K(
        module alias_ctor_rejected;
        import alias_call_contract;
        use() throws() { value: alias_call_contract::Value; }
    )K", false, false), k::log::compiler_error, unhandled);
    REQUIRE_NOTHROW(make_compiler()->parse_source("alias_call_caught.k", R"K(
        module alias_call_caught;
        import alias_call_contract;
        use() throws() {
            try {
                alias_call_contract::work();
                value: alias_call_contract::Value;
            } catch (error: alias_call_contract::Failure&) {}
        }
    )K", false, false));
}

TEST_CASE("Exception layout: imported chain and cause addresses match the final DataLayout",
          "[gen][exceptions][exception-layout][import][regression]") {
    auto comp = compile_model_with_stdlib(R"K(
        module imported_exception_layout;
        probe() : int {
            try { throw k::time::TemporalArithmeticException(907, null); }
            catch (e : Throwable&) { return e.getCode(); }
            return 0;
        }
    )K");
    REQUIRE(comp);
    auto& mod = comp->get_context_for_test()->module();
    const auto& dl = mod.getDataLayout();
    auto k_ns = comp->get_unit()->get_root_namespace()->get_child_namespace("k");
    REQUIRE(k_ns);
    auto time_ns = k_ns->get_child_namespace("time");
    REQUIRE(time_ns);
    auto thrown = time_ns->get_aggregate("TemporalArithmeticException");
    REQUIRE(thrown);
    auto chain_name = k::model::mangler::mangle_rtti(thrown->get_name()) + "_chain";
    auto* chain = mod.getNamedGlobal(chain_name);
    REQUIRE(chain);
    REQUIRE(chain->hasInitializer());
    auto* entries = llvm::dyn_cast<llvm::ConstantArray>(chain->getInitializer());
    REQUIRE(entries);

    uint64_t offset = 0;
    unsigned entry_index = 0;
    uint64_t throwable_offset = 0;
    std::shared_ptr<k::model::aggregate> throwable;
    for (auto owner = thrown; owner;) {
        INFO("subobject=" << owner->get_fq_name());
        REQUIRE(entry_index < entries->getNumOperands());
        auto* entry = llvm::dyn_cast<llvm::ConstantStruct>(entries->getOperand(entry_index++));
        REQUIRE(entry);
        CHECK(entry->getOperand(0) ==
              mod.getNamedGlobal(k::model::mangler::mangle_rtti(owner->get_name())));
        auto* actual_offset = llvm::dyn_cast<llvm::ConstantInt>(entry->getOperand(1));
        REQUIRE(actual_offset);
        CHECK(actual_offset->getZExtValue() == offset);
        if (owner->get_short_name() == "Throwable") {
            throwable = owner;
            throwable_offset = offset;
        }
        if (owner->get_bases().empty()) break;
        REQUIRE(owner->get_bases().size() == 1);
        const auto& base = owner->get_bases().front();
        REQUIRE_FALSE(base.is_virtual);
        REQUIRE(base.base);
        auto st = owner->get_struct_type();
        REQUIRE(st);
        auto field = st->get_member("__base_" + base.sanitised_name() + "__");
        REQUIRE(field);
        auto* llvm_st = llvm::dyn_cast<llvm::StructType>(st->get_llvm_type());
        REQUIRE(llvm_st);
        REQUIRE(field->index < llvm_st->getNumElements());
        offset += dl.getStructLayout(llvm_st)->getElementOffset(field->index);
        owner = base.base;
    }
    REQUIRE(throwable);
    CHECK(throwable_offset > 0);
    REQUIRE(entries->getNumOperands() == entry_index + 1);
    auto* terminator = entries->getAggregateElement(entry_index);
    REQUIRE(terminator);
    CHECK(terminator->isNullValue());

    auto st = throwable->get_struct_type();
    auto* llvm_st = llvm::dyn_cast<llvm::StructType>(st->get_llvm_type());
    REQUIRE(llvm_st);
    auto cause = st->get_member("_cause");
    auto handle = st->get_member("_cause_handle");
    REQUIRE(cause);
    REQUIRE(handle);
    const uint64_t cause_offset = throwable_offset +
        dl.getStructLayout(llvm_st)->getElementOffset(cause->index);
    const uint64_t handle_offset = throwable_offset +
        dl.getStructLayout(llvm_st)->getElementOffset(handle->index);
    unsigned cause_addresses = 0;
    unsigned handle_addresses = 0;
    for (auto& function : mod) {
        for (auto& block : function) {
            for (auto& instruction : block) {
                auto* gep = llvm::dyn_cast<llvm::GetElementPtrInst>(&instruction);
                if (!gep || (gep->getName() != "cause_ptr" && gep->getName() != "handle_ptr")) continue;
                REQUIRE(gep->getSourceElementType()->isIntegerTy(8));
                REQUIRE(gep->getNumIndices() == 1);
                auto* actual = llvm::dyn_cast<llvm::ConstantInt>(gep->getOperand(1));
                REQUIRE(actual);
                if (gep->getName() == "cause_ptr") {
                    CHECK(actual->getZExtValue() == cause_offset);
                    ++cause_addresses;
                } else {
                    CHECK(actual->getZExtValue() == handle_offset);
                    ++handle_addresses;
                }
            }
        }
    }
    CHECK(cause_addresses == 1);
    CHECK(handle_addresses == 2); // Throw-time retention and exception destructor.
}

TEST_CASE("Exception layout: multiple and shared virtual bases preserve caught fields",
          "[gen][exceptions][exception-layout][virtual][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"K(
        module physical_exception_layout;
        interface Tag {
            tag() : int;
        }
        class Shared : public Exception {
        public:
            marker : int = 73;
            Shared() : Exception(613) {}
        }
        class Left : public Shared {}
        class Right : public Shared {}
        class Diamond : public Left, public Right, public Tag {
        public:
            override tag() : int { return 41; }
        }
        class Multiple : public Tag, public Exception {
        public:
            marker : int = 83;
            Multiple() : Exception(623) {}
            override tag() : int { return marker; }
        }
        diamondExact() : int {
            try {
                error : Diamond;
                error.marker = 97;
                throw error;
            } catch (e : Diamond&) {
                return e.getCode() == 613 && e.marker == 97 &&
                    e.getCause() == null && e.tag() == 41 ? 1 : -1;
            }
            return 0;
        }
        diamondShared() : int {
            try { throw Diamond(); }
            catch (e : Shared&) {
                return e.getCode() == 613 && e.marker == 73 &&
                    e.getCause() == null ? 1 : -2;
            }
            return 0;
        }
        diamondThrowable() : int {
            try { throw Diamond(); }
            catch (e : Throwable&) {
                return e.getCode() == 613 && !e.hasCause() ? 1 : -3;
            }
            return 0;
        }
        multipleExact() : int {
            try { throw Multiple(); }
            catch (e : Multiple&) {
                return e.getCode() == 623 && e.marker == 83 &&
                    e.getCause() == null && e.tag() == 83 ? 1 : -4;
            }
            return 0;
        }
        multipleBase() : int {
            try { throw Multiple(); }
            catch (e : Exception&) {
                return e.getCode() == 623 && !e.hasCause() ? 1 : -5;
            }
            return 0;
        }
    )K", false, optimize);
    REQUIRE(jit);
    for (const auto* name : {"diamondExact", "diamondShared", "diamondThrowable",
                             "multipleExact", "multipleBase"}) {
        INFO("optimize=" << optimize << " function=" << name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        int result = -100;
        REQUIRE_NOTHROW(result = run());
        CHECK(result == 1);
    }
}

TEST_CASE("Exception layout: bootstrap struct exceptions retain a valid zero-offset base",
          "[gen][exceptions][exception-layout][bootstrap][regression]") {
    auto jit = gen_jit(R"K(
        module k;
        struct Payload {
            value : int = 47;
        }
        struct Derived : public Payload {
            extra : int = 9;
        }
        exact() : int {
            try { throw Derived(); }
            catch (e : Derived&) { return e.value + e.extra; }
            return 0;
        }
        base() : int {
            try {
                error : Derived;
                error.value = 83;
                throw error;
            } catch (e : Payload&) { return e.value; }
            return 0;
        }
    )K", false, false);
    REQUIRE(jit);
    auto exact = jit->lookup_symbol<int (*)()>("exact");
    auto base = jit->lookup_symbol<int (*)()>("base");
    REQUIRE(exact);
    REQUIRE(base);
    CHECK(exact() == 56);
    CHECK(base() == 83);
}

TEST_CASE("Exception layout: invalid model fields produce a structured codegen error",
          "[.][gen][exceptions][exception-layout][diagnostics]") {
    auto comp = compile_model_with_stdlib(R"K(
        module invalid_exception_layout;
        class LayoutError : public Exception {
        public:
            LayoutError() : Exception(991) {}
        }
        probe() : int {
            try { throw LayoutError(); }
            catch (e : Throwable&) { return e.getCode(); }
            return 0;
        }
    )K");
    REQUIRE(comp);
    auto root = comp->get_unit()->get_root_namespace();
    auto error = root->get_aggregate("LayoutError");
    REQUIRE(error);
    SECTION("Missing named base field") {
        REQUIRE(error->get_struct_type()->rename_field("__base_Exception__", "__missing_base__"));
    }
    SECTION("Invalid base field type") {
        auto st = error->get_struct_type();
        auto field = st->get_member("__base_Exception__");
        REQUIRE(field);
        auto* llvm_st = llvm::dyn_cast<llvm::StructType>(st->get_llvm_type());
        REQUIRE(llvm_st);
        std::vector<llvm::Type*> fields(llvm_st->element_begin(), llvm_st->element_end());
        fields[field->index] = llvm::PointerType::get(llvm_st->getContext(), 0);
        llvm_st->setBody(fields, llvm_st->isPacked());
    }
    SECTION("Chain offset cannot fit i32") {
        auto* llvm_st = llvm::dyn_cast<llvm::StructType>(error->get_struct_type()->get_llvm_type());
        REQUIRE(llvm_st);
        std::vector<llvm::Type*> fields(llvm_st->element_begin(), llvm_st->element_end());
        REQUIRE_FALSE(fields.empty());
        fields.front() = llvm::ArrayType::get(
            llvm::Type::getInt8Ty(llvm_st->getContext()), uint64_t{1} << 31);
        llvm_st->setBody(fields, llvm_st->isPacked());
        auto& module = comp->get_context_for_test()->module();
        const auto layout = module.getDataLayout().getStringRepresentation();
        module.setDataLayout(layout);
    }
    SECTION("Unresolved base") {
        REQUIRE_FALSE(error->get_bases_mutable().empty());
        error->get_bases_mutable().front().base.reset();
    }
    SECTION("Missing cause field") {
        auto k_ns = root->get_child_namespace("k");
        REQUIRE(k_ns);
        auto throwable = k_ns->get_aggregate("Throwable");
        REQUIRE(throwable);
        REQUIRE(throwable->get_struct_type()->rename_field("_cause", "_missing_cause"));
    }
    SECTION("Missing cause handle field") {
        auto k_ns = root->get_child_namespace("k");
        REQUIRE(k_ns);
        auto throwable = k_ns->get_aggregate("Throwable");
        REQUIRE(throwable);
        REQUIRE(throwable->get_struct_type()->rename_field("_cause_handle", "_missing_handle"));
    }
    auto functions = root->get_functions("probe");
    REQUIRE(functions.size() == 1);
    test_logger logger;
    k::model::gen::implementation_generator generator(
        logger, *comp, comp->get_context_for_test(), *comp->get_unit());
    try {
        functions.front()->accept(generator);
        FAIL("Expected an exception-layout codegen diagnostic");
    } catch (const k::model::gen::generation_error& error) {
        const auto& diagnostic = error.get_diagnostic();
        CHECK(diagnostic.code ==
              static_cast<unsigned int>(k::diag::codegen_diag::INTERNAL_ERR_EXCEPTION_LAYOUT));
        CHECK(diagnostic.level == k::log::diagnostic::severity::error);
        REQUIRE(diagnostic.args.size() == 2);
        CHECK_FALSE(diagnostic.args[0].empty());
        CHECK_FALSE(diagnostic.args[1].empty());
    }
}

TEST_CASE("Return prvalue: elision and failed construction preserve exception cleanup guards",
          "[gen][exceptions][return-prvalue][copy-arguments][constructor-members][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"K(
        module return_prvalue_exceptions;
        entered : int = 0;
        struct State {
            refs : int = 0;
            copies : int = 0;
            drops : int = 0;
            memberLive : int = 0;
            memberDrops : int = 0;
            failCtor : bool = false;
            failCopy : bool = false;
        }
        struct Member {
            state : State*;
            Member(value : State*) : state(value) { ++state->memberLive; }
            ~Member() { --state->memberLive; ++state->memberDrops; }
        }
        class Resource {
        private:
            state : State*;
            member : Member;
            Resource(value : State*) : state(value), member(value) {
                if (state->failCtor) throw Exception(924);
                ++state->refs;
            }
        public:
            Resource(other : const Resource&) : state(other.state), member(other.state) {
                ++state->copies;
                if (state->failCopy) throw Exception(925);
                ++state->refs;
            }
            ~Resource() { --state->refs; ++state->drops; }
            static make(value : State*) : Resource { return Resource(value); }
        }
        struct Carrier {
            stored : Resource;
            Carrier(value : const Resource&) : stored(value) {}
            get() : Resource { return stored; }
        }
        consume(first : Resource, last : Resource) { ++entered; }
        construction() : int {
            state : State;
            state.failCopy = true;
            {
                value : Resource = Resource::make(&state);
                if (state.refs != 1 || state.copies != 0 || state.memberLive != 1) return -1;
            }
            if (state.refs != 0 || state.drops != 1 || state.memberDrops != 1) return -2;
            state.failCtor = true;
            code : int = 0;
            try { failed : Resource = Resource::make(&state); }
            catch (e : Throwable&) { code = e.getCode(); }
            return code == 924 && state.refs == 0 && state.drops == 1 &&
                state.memberLive == 0 && state.memberDrops == 2 && state.copies == 0 ? 1 : -3;
        }
        returnedCopy() : int {
            state : State;
            {
                source : Resource = Resource::make(&state);
                {
                    carrier : Carrier(source);
                    state.failCopy = true;
                    code : int = 0;
                    try { failed : Resource = carrier.get(); }
                    catch (e : Throwable&) { code = e.getCode(); }
                    if (code != 925 || state.refs != 2 || state.copies != 2) return -4;
                    if (state.drops != 0 || state.memberLive != 2 || state.memberDrops != 1) return -5;
                }
                if (state.refs != 1 || state.drops != 1) return -6;
            }
            return state.refs == 0 && state.drops == 2 && state.memberLive == 0 &&
                state.memberDrops == 3 ? 1 : -7;
        }
        earlierArgument() : int {
            entered = 0;
            firstState : State;
            lastState : State;
            lastState.failCtor = true;
            {
                source : Resource = Resource::make(&firstState);
                code : int = 0;
                try { consume(source, Resource::make(&lastState)); }
                catch (e : Throwable&) { code = e.getCode(); }
                if (code != 924 || entered != 0 || firstState.refs != 1) return -8;
                if (firstState.copies != 1 || firstState.drops != 1 ||
                    firstState.memberLive != 1 || firstState.memberDrops != 1) return -9;
                if (lastState.refs != 0 || lastState.drops != 0 ||
                    lastState.memberLive != 0 || lastState.memberDrops != 1) return -10;
            }
            return firstState.refs == 0 && firstState.drops == 2 &&
                firstState.memberLive == 0 && firstState.memberDrops == 2 ? 1 : -11;
        }
    )K", false, optimize);
    REQUIRE(jit);
    for (const auto* name : {"construction", "returnedCopy", "earlierArgument"}) {
        INFO("optimize=" << optimize << " function=" << name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        int result = -100;
        REQUIRE_NOTHROW(result = run());
        CHECK(result == 1);
    }
}

TEST_CASE("Exception: by-value argument copies unwind before callee entry and clean earlier arguments once",
          "[gen][exceptions][copy-arguments][owner][lifecycle][regression]") {
    auto jit = gen_jit(R"SRC(
        module throwing_argument_copies;
        entered : int = 0;
        attempts : int = 0;
        copyDrops : int = 0;
        tokenDrops : int = 0;
        liveTokens : int = 0;
        caughtCode : int = 0;
        unwindPayloadDrops : int = 0;
        unwindTokenDrops : int = 0;
        unwindLiveTokens : int = 0;
        failCopy : bool = false;
        struct Token {
            Token() { ++liveTokens; }
            ~Token() { --liveTokens; ++tokenDrops; }
        }
        struct Payload {
            id : int;
            token : Token! = null;
            Payload(value : int) : id(value) { token = new Token(); }
            Payload(other : const Payload&) : id(other.id) {
                ++attempts;
                if (failCopy && id == 2) throw Exception(922);
                token = new Token();
            }
            ~Payload() { ++copyDrops; delete token; }
        }
        consumeSingle(value : Payload) { ++entered; }
        consume(owner : Token!, first : Payload, last : Payload) { ++entered; }
        reset() {
            entered = 0; attempts = 0; copyDrops = 0;
            tokenDrops = 0; liveTokens = 0; failCopy = true;
        }
        enteredCount() : int { return entered; }
        attemptCount() : int { return attempts; }
        payloadDropCount() : int { return copyDrops; }
        tokenDropCount() : int { return tokenDrops; }
        liveTokenCount() : int { return liveTokens; }
        catchCode() : int { return caughtCode; }
        unwindPayloadDropCount() : int { return unwindPayloadDrops; }
        unwindTokenDropCount() : int { return unwindTokenDrops; }
        unwindLiveTokenCount() : int { return unwindLiveTokens; }
        recordUnwind(code : int) {
            caughtCode = code;
            unwindPayloadDrops = copyDrops;
            unwindTokenDrops = tokenDrops;
            unwindLiveTokens = liveTokens;
        }
        single() : int {
            reset();
            valid : bool = true;
            {
                source : Payload(2);
                code : int = 0;
                try { consumeSingle(source); }
                catch (e : Throwable&) { code = e.getCode(); }
                recordUnwind(code);
                valid = valid && code == 922 && entered == 0 && attempts == 1;
                valid = valid && copyDrops == 0 && tokenDrops == 0 && liveTokens == 1;
            }
            return valid && copyDrops == 1 && tokenDrops == 1 && liveTokens == 0 ? 1 : 0;
        }
        earlierArguments() : int {
            reset();
            valid : bool = true;
            {
                first : Payload(1);
                last : Payload(2);
                owner : Token! = new Token();
                code : int = 0;
                try { consume(owner, first, last); }
                catch (e : Throwable&) { code = e.getCode(); }
                recordUnwind(code);
                valid = valid && code == 922 && entered == 0 && owner == null && attempts == 2;
                valid = valid && copyDrops == 1 && tokenDrops == 2 && liveTokens == 2;
                delete owner;
                valid = valid && tokenDrops == 2;
                failCopy = false;
                consume(new Token(), first, last);
                valid = valid && entered == 1 && attempts == 4 && copyDrops == 3;
                valid = valid && tokenDrops == 5 && liveTokens == 2;
            }
            return valid && copyDrops == 5 && tokenDrops == 7 && liveTokens == 0 ? 1 : 0;
        }
    )SRC");
    REQUIRE(jit);
    auto entered = jit->lookup_symbol<int (*)()>("enteredCount");
    auto attempts = jit->lookup_symbol<int (*)()>("attemptCount");
    auto payloadDrops = jit->lookup_symbol<int (*)()>("payloadDropCount");
    auto tokenDrops = jit->lookup_symbol<int (*)()>("tokenDropCount");
    auto liveTokens = jit->lookup_symbol<int (*)()>("liveTokenCount");
    auto caughtCode = jit->lookup_symbol<int (*)()>("catchCode");
    auto unwindPayloadDrops = jit->lookup_symbol<int (*)()>("unwindPayloadDropCount");
    auto unwindTokenDrops = jit->lookup_symbol<int (*)()>("unwindTokenDropCount");
    auto unwindLiveTokens = jit->lookup_symbol<int (*)()>("unwindLiveTokenCount");
    REQUIRE(entered);
    REQUIRE(attempts);
    REQUIRE(payloadDrops);
    REQUIRE(tokenDrops);
    REQUIRE(liveTokens);
    REQUIRE(caughtCode);
    REQUIRE(unwindPayloadDrops);
    REQUIRE(unwindTokenDrops);
    REQUIRE(unwindLiveTokens);
    for (const auto* name : {"single", "earlierArguments"}) {
        INFO(name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        for (int iteration = 0; iteration < 2; ++iteration) {
            INFO(iteration);
            int result = 0;
            REQUIRE_NOTHROW(result = run());
            INFO("entered=" << entered() << " attempts=" << attempts()
                 << " payloadDrops=" << payloadDrops() << " tokenDrops=" << tokenDrops()
                 << " liveTokens=" << liveTokens());
            INFO("caught=" << caughtCode() << " unwindPayloadDrops=" << unwindPayloadDrops()
                 << " unwindTokenDrops=" << unwindTokenDrops()
                 << " unwindLiveTokens=" << unwindLiveTokens());
            CHECK(result == 1);
        }
    }
}

TEST_CASE("Owner reassignment cleans the incoming value when destruction throws",
          "[gen][exceptions][owner][assignment][regression]") {
    auto jit = gen_jit(R"SRC(
        module owner_reassignment_unwind;
        oldDrops: int = 0;
        incomingDrops: int = 0;

        struct Probe {
            id: int;
            Probe(value: int): id(value) {}
            ~Probe() {
                if (id == 1) { ++oldDrops; throw FatalError(718); }
                ++incomingDrops;
            }
        }

        moved(): int {
            oldDrops = 0;
            incomingDrops = 0;
            target: Probe! = new Probe(1);
            source: Probe! = new Probe(2);
            caught: bool = false;
            try { target = source; }
            catch (e: FatalError&) { caught = e.getCode() == 718; }
            return caught && target == null && source == null &&
                oldDrops == 1 && incomingDrops == 1 ? 42 : -1;
        }

        temporary(): int {
            oldDrops = 0;
            incomingDrops = 0;
            target: Probe! = new Probe(1);
            caught: bool = false;
            try { target = new Probe(2); }
            catch (e: FatalError&) { caught = e.getCode() == 718; }
            return caught && target == null &&
                oldDrops == 1 && incomingDrops == 1 ? 42 : -1;
        }

        failedSource(): Probe! { throw FatalError(719); }

        sourceThrows(): int {
            oldDrops = 0;
            incomingDrops = 0;
            target: Probe! = new Probe(2);
            caught: bool = false;
            try { target = failedSource(); }
            catch (e: FatalError&) { caught = e.getCode() == 719; }
            if (!caught || target == null || incomingDrops != 0) return -1;
            target = null;
            return incomingDrops == 1 ? 42 : -2;
        }

        successful(): int {
            oldDrops = 0;
            incomingDrops = 0;
            target: Probe! = new Probe(2);
            source: Probe! = new Probe(3);
            target = source;
            if (source != null || target == null || incomingDrops != 1) return -1;
            target = target;
            if (target == null || incomingDrops != 1) return -2;
            target = null;
            return target == null && incomingDrops == 2 ? 42 : -3;
        }
    )SRC");
    REQUIRE(jit);
    for (const auto* name : {"moved", "temporary", "sourceThrows", "successful"}) {
        INFO(name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        int result = 0;
        REQUIRE_NOTHROW(result = run());
        CHECK(result == 42);
    }
}

TEST_CASE("Owner reassignment unwinds an upcast incoming owner",
          "[gen][exceptions][owner][assignment][upcast][regression]") {
    auto jit = gen_jit(R"SRC(
        module owner_reassignment_upcast_unwind;
        baseDrops: int = 0;
        derivedDrops: int = 0;
        class Base {
            id: int;
            Base(value: int): id(value) {}
            ~Base() {
                ++baseDrops;
                if (id == 1) throw FatalError(718);
            }
        }
        class Derived : public Base {
            Derived(): Base(2) {}
            ~Derived() { ++derivedDrops; }
        }
        test(): int {
            target: Base! = new Base(1);
            source: Derived! = new Derived();
            caught: bool = false;
            try { target = source; }
            catch (e: FatalError&) { caught = e.getCode() == 718; }
            return caught && target == null && source == null &&
                baseDrops == 2 && derivedDrops == 1 ? 42 : -1;
        }
    )SRC");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("test");
    REQUIRE(run);
    CHECK(run() == 42);
}

TEST_CASE("Exception: throwing destruction clears moved owners and reaches the local handler",
          "[gen][exceptions][owner][lambda][destructor-throw][regression]") {
    auto jit = gen_jit(R"SRC(
        module throwing_owner_cleanup;
        drops: int = 0;
        struct Probe {
            ~Probe() { ++drops; throw Exception(918); }
        }
        struct Carrier { probe: Probe; }
        struct ParameterProbe {
            fails: bool;
            ParameterProbe(): fails(false) {}
            ParameterProbe(other: const ParameterProbe&): fails(true) {}
            ~ParameterProbe() { ++drops; if (fails) throw Exception(918); }
        }
        consume(probe: ParameterProbe): int { return 0; }
        deleteOwner(): int {
            drops = 0;
            owner: Probe! = new Probe();
            code: int = 0;
            try { delete owner; }
            catch (e: Throwable&) { code = e.getCode(); }
            if (owner != null) return -1;
            delete owner;
            return code == 918 && drops == 1 ? 42 : -2;
        }
        replaceOwner(): int {
            drops = 0;
            source: Probe! = new Probe();
            owner: Probe! = source;
            if (source != null) return -1;
            code: int = 0;
            try { owner = null; }
            catch (e: Throwable&) { code = e.getCode(); }
            return owner == null && code == 918 && drops == 1 ? 42 : -2;
        }
        replaceCallable(): int {
            drops = 0;
            probe: Probe! = new Probe();
            task: !() = [probe]() {};
            moved: !() = task;
            if (probe != null || task != null) return -1;
            code: int = 0;
            try { moved = null; }
            catch (e: Throwable&) { code = e.getCode(); }
            return moved == null && code == 918 && drops == 1 ? 42 : -2;
        }
        deleteCarrier(): int {
            drops = 0;
            owner: Carrier! = new Carrier();
            code: int = 0;
            try { delete owner; }
            catch (e: Throwable&) { code = e.getCode(); }
            return owner == null && code == 918 && drops == 1 ? 42 : -1;
        }
        destroyLocal(): int {
            drops = 0;
            code: int = 0;
            try { probe: Probe; }
            catch (e: Throwable&) { code = e.getCode(); }
            return code == 918 && drops == 1 ? 42 : -1;
        }
        destroyParameter(): int {
            drops = 0;
            probe: ParameterProbe;
            code: int = 0;
            try { consume(probe); }
            catch (e: Throwable&) { code = e.getCode(); }
            return code == 918 && drops == 1 ? 42 : -1;
        }
    )SRC");
    REQUIRE(jit);
    for (const auto* name : {"deleteOwner", "replaceOwner", "replaceCallable",
                             "deleteCarrier", "destroyLocal", "destroyParameter"}) {
        INFO(name);
        auto run = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(run);
        int result = 0;
        REQUIRE_NOTHROW(result = run());
        CHECK(result == 42);
    }
}

TEST_CASE("Constructor return preserves finally and cleanup before virtual dispatch",
          "[gen][exceptions][finally][constructor-return][regression]") {
    auto jit = gen_jit(R"SRC(
        module constructor_return_cleanup;
        order : int = 0;
        wholeDrops : int = 0;
        struct Guard {
            id : int;
            Guard(value : int) : id(value) {}
            ~Guard() { order = order * 10 + id; }
        }
        class Base {
            value() : int { return 0; }
        }
        class Derived : public Base {
            member : Guard;
            Derived(mode : int) : member(1) {
                local : Guard(2);
                try {
                    if (mode == 0) return;
                } finally {
                    order = order * 10 + 3;
                }
                if (mode == 2) throw Exception(923);
            }
            override value() : int { return 42; }
            ~Derived() { ++wholeDrops; }
        }
        test(mode : int) : int {
            order = 0;
            wholeDrops = 0;
            result : int = 0;
            try {
                value : Derived(mode);
                base : Base& = value;
                result = base.value();
            } catch (e : Throwable&) {
                result = e.getCode();
            }
            if (mode == 2) {
                return result == 923 && order == 321 && wholeDrops == 0 ? 1 : 0;
            }
            return result == 42 && order == 321 && wholeDrops == 1 ? 1 : 0;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int (*)(int)>("test");
    REQUIRE(test);
    CHECK(test(0) == 1);
    CHECK(test(1) == 1);
    CHECK(test(2) == 1);
}

TEST_CASE("Exception: failed constructors unwind only completed members in reverse order",
          "[gen][exceptions][copy-arguments][constructor-members][lifecycle][regression]") {
    auto jit = gen_jit(R"SRC(
        module failed_constructor_members;
        live : int = 0;
        drops : int = 0;
        order : int = 0;
        wholeDrops : int = 0;
        failMember : bool = false;
        struct Token {
            Token() { ++live; }
            ~Token() { --live; ++drops; }
        }
        struct Member {
            id : int;
            token : Token! = null;
            Member(value : int) : id(value) {
                if (failMember && id == 2) throw Exception(923);
                token = new Token();
            }
            ~Member() { order = order * 10 + id; delete token; }
        }
        struct Payload {
            first : Member;
            second : Member;
            Payload() : first(1), second(2) {}
            Payload(other : const Payload&) : first(1), second(2) {
                throw Exception(922);
            }
            ~Payload() { ++wholeDrops; }
        }
        consume(value : Payload) { wholeDrops = -100; }
        test() : int {
            live = 0; drops = 0; order = 0; wholeDrops = 0; failMember = false;
            valid : bool = true;
            {
                source : Payload;
                code : int = 0;
                try { consume(source); }
                catch (e : Throwable&) { code = e.getCode(); }
                valid = valid && code == 922 && live == 2 && drops == 2;
                valid = valid && order == 21 && wholeDrops == 0;
            }
            valid = valid && live == 0 && drops == 4 && order == 2121 && wholeDrops == 1;
            order = 0; failMember = true;
            code : int = 0;
            try { failed : Payload; }
            catch (e : Throwable&) { code = e.getCode(); }
            return valid && code == 923 && live == 0 && drops == 5 &&
                order == 1 && wholeDrops == 1 ? 1 : 0;
        }
        liveCount() : int { return live; }
        dropCount() : int { return drops; }
        destructionOrder() : int { return order; }
        payloadDropCount() : int { return wholeDrops; }
    )SRC");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int (*)()>("test");
    auto live = jit->lookup_symbol<int (*)()>("liveCount");
    auto drops = jit->lookup_symbol<int (*)()>("dropCount");
    auto order = jit->lookup_symbol<int (*)()>("destructionOrder");
    auto wholeDrops = jit->lookup_symbol<int (*)()>("payloadDropCount");
    REQUIRE(run);
    REQUIRE(live);
    REQUIRE(drops);
    REQUIRE(order);
    REQUIRE(wholeDrops);
    int result = 0;
    REQUIRE_NOTHROW(result = run());
    INFO("live=" << live() << " drops=" << drops() << " order=" << order()
         << " wholeDrops=" << wholeDrops());
    CHECK(result == 1);
}


// ════════════════════════════════════════════════════════════════════════════
//  1. Basic try-catch syntax acceptance
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: try-catch parses without error", "[gen][exceptions]") {
    // Verify that the pipeline accepts try-catch syntax and executes the try body
    // normally when no exception is thrown.
    auto jit = gen_jit(R"(
        module gen_exceptions_01;

        try_but_no_throw() : int {
            result : int = 0;
            try {
                result = 42;
            } catch (e: Exception&) {
                result = -1;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("try_but_no_throw");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);
}

TEST_CASE("Exception: multiple catch clauses parse", "[gen][exceptions]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_02;

        class ErrA : public Exception { }
        class ErrB : public Exception { }

        multi_catch() : int {
            result : int = 0;
            try {
                result = 10;
            } catch (e: ErrA&) {
                result = -1;
            } catch (e: ErrB&) {
                result = -2;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("multi_catch");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 10);
}

TEST_CASE("Exception: throws clause on function declaration", "[gen][exceptions]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_03;

        class MyError : public Exception { }

        may_throw() : int throws(MyError) {
            return 7;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("may_throw");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 7);
}

TEST_CASE("Exception: throws clause with multiple types", "[gen][exceptions]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_04;

        class ErrorA : public Exception { }
        class ErrorB : public Exception { }

        may_throw_multi() : int throws(ErrorA, ErrorB) {
            return 99;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("may_throw_multi");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 99);
}

// ════════════════════════════════════════════════════════════════════════════
//  2. Throws spec resolution
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: throws clause type resolution — model inspection", "[gen][exceptions][resolution]") {
    // Verify that the throws spec raw names are resolved to actual types
    auto comp = compile_model_with_stdlib(R"(
        module gen_exceptions_05;

        class MyException : public Exception { }

        risky() : int throws(MyException) {
            return 1;
        }
    )");
    REQUIRE(comp != nullptr);

    // Find the function and check that throws_spec is populated
    auto root = comp->get_unit()->get_root_namespace();
    REQUIRE(root != nullptr);
    auto fn = root->get_function("risky");
    REQUIRE(fn != nullptr);
    REQUIRE(fn->has_throws_spec());
    REQUIRE(fn->get_throws_spec().size() == 1);
    // The resolved type should be the struct_type for MyException
    auto throws_type = fn->get_throws_spec()[0];
    REQUIRE(throws_type != nullptr);
    auto st = std::dynamic_pointer_cast<k::model::struct_type>(throws_type);
    REQUIRE(st != nullptr);
    REQUIRE(st->name() == "MyException");
}

TEST_CASE("Exception: throws clause unknown type fails", "[gen][exceptions][resolution]") {
    // A throws clause referencing a non-existent type should fail compilation
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_06;

        bad_throws() : int throws(NonExistentType) {
            return 0;
        }
    )"), k::log::compiler_error);
}

// ════════════════════════════════════════════════════════════════════════════
//  3. Throw statement codegen
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: throw statement compiles", "[gen][exceptions]") {
    // Verify that a throw of an Exception-derived class compiles correctly.
    auto jit = gen_jit(R"(
        module gen_exceptions_07;

        class Err : public Exception { }

        will_throw() : void throws(Err) {
            e : Err;
            throw e;
        }

        safe_path() : int {
            return 100;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("safe_path");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 100);
}

TEST_CASE("Exception: try-catch with throw in try body compiles", "[gen][exceptions]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_08;

        class Problem : public Exception { }

        guarded(flag: int) : int {
            result : int = 0;
            try {
                result = 5;
            } catch (p: Problem&) {
                result = -1;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)(int)>("guarded");
    REQUIRE(fn != nullptr);
    REQUIRE(fn(0) == 5);
}

// ════════════════════════════════════════════════════════════════════════════
//  4. Runtime throw + catch (end-to-end)
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: throw inside try-catch is caught at runtime", "[gen][exceptions][run]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_09;

        class MyErr : public Exception { }

        test_throw_catch() : int {
            result : int = 0;
            try {
                e : MyErr;
                throw e;
                result = 999;
            } catch (p: MyErr&) {
                result = 77;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_throw_catch");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 77);
}

// ════════════════════════════════════════════════════════════════════════════
//  5. Exception thrown by called function, caught by caller (invoke test)
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: throw in called function caught by caller via invoke", "[gen][exceptions][run][invoke]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_10;

        class AppError : public Exception { }

        thrower() : void {
            e : AppError;
            throw e;
        }

        test_invoke_catch() : int {
            result : int = 0;
            try {
                thrower();
                result = 999;
            } catch (p: AppError&) {
                result = 42;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_invoke_catch");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);
}

// ════════════════════════════════════════════════════════════════════════════
//  6. Type-based catch dispatch (multiple catch clauses)
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: type-based catch dispatch selects correct handler", "[gen][exceptions][run][dispatch]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_11;

        class ErrA : public Exception { }
        class ErrB : public Exception { }

        throw_b() : void {
            e : ErrB;
            throw e;
        }

        test_dispatch() : int {
            result : int = 0;
            try {
                throw_b();
                result = 999;
            } catch (a: ErrA&) {
                result = 10;
            } catch (b: ErrB&) {
                result = 20;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_dispatch");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 20);
}

TEST_CASE("Exception: first matching catch clause wins", "[gen][exceptions][run][dispatch]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_12;

        class ErrA : public Exception { }
        class ErrB : public Exception { }

        throw_a() : void {
            e : ErrA;
            throw e;
        }

        test_dispatch_first() : int {
            result : int = 0;
            try {
                throw_a();
                result = 999;
            } catch (a: ErrA&) {
                result = 100;
            } catch (b: ErrB&) {
                result = 200;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_dispatch_first");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 100);
}

TEST_CASE("Exception: unmatched type resumes unwinding to outer try-catch", "[gen][exceptions][run][dispatch]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_13;

        class ErrA : public Exception { }
        class ErrC : public Exception { }

        throw_c() : void {
            e : ErrC;
            throw e;
        }

        test_unmatched_propagation() : int {
            result : int = 0;
            try {
                try {
                    throw_c();
                    result = 999;
                } catch (a: ErrA&) {
                    result = 10;
                }
            } catch (c: ErrC&) {
                result = 30;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_unmatched_propagation");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 30);
}

// ════════════════════════════════════════════════════════════════════════════
//  7. Nested try-catch: inner catches, outer not reached
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: nested try-catch blocks", "[gen][exceptions][run][nested]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_14;

        class ErrA : public Exception { }

        test_nested() : int {
            result : int = 0;
            try {
                try {
                    e : ErrA;
                    throw e;
                } catch (p: ErrA&) {
                    result = 55;
                }
            } catch (p: ErrA&) {
                result = 999;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_nested");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 55);
}

// ════════════════════════════════════════════════════════════════════════════
//  8. Exception contract checker
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception contract: throw undeclared type in function with throws clause fails",
          "[gen][exceptions][contract]") {
    // Function declares 'throws ErrA' but throws ErrB → should fail
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_15;

        class ErrA : public Exception { }
        class ErrB : public Exception { }

        risky() : void throws(ErrA) {
            e : ErrB;
            throw e;
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception contract: throw declared type in function with throws clause passes",
          "[gen][exceptions][contract]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_16;

        class ErrA : public Exception { }

        risky() : void throws(ErrA) {
            e : ErrA;
            throw e;
        }

        safe() : int { return 42; }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("safe");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);
}

TEST_CASE("Exception contract: throw inside try-catch does not require throws clause",
          "[gen][exceptions][contract]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_17;

        class ErrA : public Exception { }
        class ErrB : public Exception { }

        guarded() : int throws(ErrA) {
            result : int = 0;
            try {
                e : ErrB;
                throw e;
            } catch (b: ErrB&) {
                result = 99;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("guarded");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 99);
}

TEST_CASE("Exception contract: call to throwing function not handled fails",
          "[gen][exceptions][contract]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_18;

        class ErrA : public Exception { }
        class ErrB : public Exception { }

        thrower() : void throws(ErrB) {
            e : ErrB;
            throw e;
        }

        caller() : void throws(ErrA) {
            thrower();
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception contract: call to throwing function propagated via throws clause passes",
          "[gen][exceptions][contract]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_19;

        class ErrB : public Exception { }

        thrower() : void throws(ErrB) {
            e : ErrB;
            throw e;
        }

        caller() : void throws(ErrB) {
            thrower();
        }

        safe() : int { return 7; }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("safe");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 7);
}

TEST_CASE("Exception contract: call to throwing function caught in try-catch passes",
          "[gen][exceptions][contract]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_20;

        class ErrA : public Exception { }
        class ErrB : public Exception { }

        thrower() : void throws(ErrB) {
            e : ErrB;
            throw e;
        }

        caller() : int throws(ErrA) {
            result : int = 0;
            try {
                thrower();
            } catch (b: ErrB&) {
                result = 55;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("caller");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 55);
}

TEST_CASE("Exception contract: function without throws clause can throw freely",
          "[gen][exceptions][contract]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_21;

        class AnyErr : public Exception { }

        unspec_thrower() : void {
            e : AnyErr;
            throw e;
        }

        safe() : int { return 123; }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("safe");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 123);
}

TEST_CASE("Exception contract: calling unspec function from throws function needs no handling",
          "[gen][exceptions][contract]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_22;

        class ErrA : public Exception { }

        unspec() : void {
        }

        caller() : void throws(ErrA) {
            unspec();
        }

        safe() : int { return 77; }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("safe");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 77);
}

// ════════════════════════════════════════════════════════════════════════════
//  9. Compile-time rejection of non-Exception types
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: throwing a non-Exception struct fails compilation",
          "[gen][exceptions][contract]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_23;

        struct NotAnException {
            code : int;
        }

        thrower() : void {
            e : NotAnException;
            throw e;
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception: throwing a non-Exception class fails compilation",
          "[gen][exceptions][contract]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_24;

        class NotAnException {
            public:
            getVal() : int { return 0; }
        }

        thrower() : void {
            e : NotAnException;
            throw e;
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception: throwing a primitive type fails compilation",
          "[gen][exceptions][contract]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_24_prim;

        thrower() : void {
            throw 42;
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception: throwing via 'throw new ...' fails compilation",
          "[gen][exceptions][contract]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_24_new;

        class MyErr : public Exception { }

        thrower() : void {
            throw new MyErr();
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception: throwing a pointer fails compilation",
          "[gen][exceptions][contract]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_24_ptr;

        class MyErr : public Exception { }

        thrower() : void {
            e : MyErr;
            p : MyErr* = &e;
            throw p;
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception: catch parameter with pointer addresser fails compilation",
          "[gen][exceptions][contract]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_24_catch_ptr;

        class MyErr : public Exception { }

        test() : void {
            try {
                throw MyErr();
            } catch (e: MyErr*) {
            }
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception: catch parameter with non-Throwable class fails compilation",
          "[gen][exceptions][contract]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_24_catch_non_throwable;

        class NotAnError { }

        test() : void {
            try {
                x : int = 1;
            } catch (e: NotAnError&) {
            }
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception: catch parameter with primitive type fails compilation",
          "[gen][exceptions][contract]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_24_catch_prim;

        test() : void {
            try {
                x : int = 1;
            } catch (e: int&) {
            }
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception: throws clause with non-Throwable class fails compilation",
          "[gen][exceptions][contract]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_24_throws_non_throwable;

        class NotAnError { }

        bad_throws() : void throws(NotAnError) {
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception: throws clause with primitive type fails compilation",
          "[gen][exceptions][contract]") {
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_24_throws_prim;

        bad_throws() : void throws(int) {
        }
    )"), k::log::compiler_error);
}

// ════════════════════════════════════════════════════════════════════════════
//  10. Throw via temporary construction (polymorphic classes)
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: throw temporary construction of Exception-derived class",
          "[gen][exceptions][run][temp-throw]") {
    // First verify that calling getCode() on a caught derived exception works
    // even with a local variable (non-temporary) throw
    auto jit = gen_jit(R"(
        module gen_exceptions_25;

        class MyErr : public Exception {
            public:
            MyErr(code: int) : Exception(code) { }
        }

        test_throw_local_getcode() : int {
            result : int = 0;
            try {
                e : MyErr(42);
                throw e;
                result = 999;
            } catch (e: MyErr&) {
                result = e.getCode();
            }
            return result;
        }

        test_throw_temp() : int {
            result : int = 0;
            try {
                throw MyErr(42);
                result = 999;
            } catch (e: MyErr&) {
                result = e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    // Test local variable throw + getCode
    auto fn_local = jit->lookup_symbol<int(*)()>("test_throw_local_getcode");
    REQUIRE(fn_local != nullptr);
    REQUIRE(fn_local() == 42);
    // Test temporary throw + getCode
    auto fn_temp = jit->lookup_symbol<int(*)()>("test_throw_temp");
    REQUIRE(fn_temp != nullptr);
    REQUIRE(fn_temp() == 42);
}

TEST_CASE("Exception: throw temporary construction of base Exception",
          "[gen][exceptions][run][temp-throw]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_26;

        test_throw_base() : int {
            result : int = 0;
            try {
                throw Exception(99);
                result = 999;
            } catch (e: Exception&) {
                result = e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_throw_base");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 99);
}

TEST_CASE("Exception: throw temporary caught by base class reference",
          "[gen][exceptions][run][temp-throw]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_27;

        class AppError : public Exception {
            public:
            AppError() : Exception(77) { }
        }

        test_throw_temp_base_catch() : int {
            result : int = 0;
            try {
                throw AppError();
                result = 999;
            } catch (e: Exception&) {
                result = e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_throw_temp_base_catch");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 77);
}

TEST_CASE("Exception: throw temporary in called function",
          "[gen][exceptions][run][temp-throw]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_28;

        class NetErr : public Exception {
            public:
            NetErr(code: int) : Exception(code) { }
        }

        thrower() : void {
            throw NetErr(55);
        }

        test_throw_temp_callee() : int {
            result : int = 0;
            try {
                thrower();
                result = 999;
            } catch (e: NetErr&) {
                result = e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_throw_temp_callee");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 55);
}

// ════════════════════════════════════════════════════════════════════════════
//  11. Constructor throws clause — contract enforcement and runtime behaviour
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception contract: constructor with throws clause — new caught in try-catch",
          "[gen][exceptions][contract][constructor]") {
    // A class whose constructor declares 'throws ErrA'.
    // Calling new inside a try-catch that catches ErrA should compile and run.
    auto jit = gen_jit(R"(
        module gen_exceptions_29;

        class ErrA : public Exception {
            public:
            ErrA(code: int) : Exception(code) { }
        }

        class Widget {
            val : int;
            public:
            Widget(v: int) throws(ErrA) {
                if (v < 0) {
                    throw ErrA(v);
                }
                val = v;
            }
            getVal() : int { return val; }
        }

        test_ctor_no_throw() : int {
            result : int = 0;
            try {
                w : Widget! = new Widget(42);
                result = w->getVal();
                delete w;
            } catch (e: ErrA&) {
                result = -1;
            }
            return result;
        }

        test_ctor_throws() : int {
            result : int = 0;
            try {
                w : Widget! = new Widget(-5);
                result = w->getVal();
                delete w;
            } catch (e: ErrA&) {
                result = e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn_ok = jit->lookup_symbol<int(*)()>("test_ctor_no_throw");
    REQUIRE(fn_ok != nullptr);
    REQUIRE(fn_ok() == 42);

    auto fn_throw = jit->lookup_symbol<int(*)()>("test_ctor_throws");
    REQUIRE(fn_throw != nullptr);
    REQUIRE(fn_throw() == -5);
}

TEST_CASE("Exception contract: constructor with throws clause — new not handled fails",
          "[gen][exceptions][contract][constructor]") {
    // A function with a throws clause that does NOT cover the constructor's exception.
    // Calling new without try-catch should produce a compile error.
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_30;

        class ErrA : public Exception { }
        class ErrB : public Exception { }

        class Widget {
            val : int;
            public:
            Widget(v: int) throws(ErrA) {
                val = v;
            }
        }

        caller() : int throws(ErrB) {
            w : Widget! = new Widget(10);
            delete w;
            return 0;
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception contract: constructor with throws clause — propagated via caller throws",
          "[gen][exceptions][contract][constructor]") {
    // A function that declares the same exception as the constructor should compile fine.
    auto jit = gen_jit(R"(
        module gen_exceptions_31;

        class ErrA : public Exception {
            public:
            ErrA(code: int) : Exception(code) { }
        }

        class Widget {
            val : int;
            public:
            Widget(v: int) throws(ErrA) {
                if (v < 0) {
                    throw ErrA(v);
                }
                val = v;
            }
            getVal() : int { return val; }
        }

        make_widget(v: int) : Widget! throws(ErrA) {
            return new Widget(v);
        }

        safe() : int { return 99; }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("safe");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 99);
}

TEST_CASE("Exception contract: struct constructor with throws clause — local var caught in try-catch",
          "[gen][exceptions][contract][constructor]") {
    // A struct whose constructor declares 'throws ErrA'.
    // Constructing a local variable inside a try-catch should compile and work.
    auto jit = gen_jit(R"(
        module gen_exceptions_32;

        class ErrA : public Exception {
            public:
            ErrA(code: int) : Exception(code) { }
        }

        struct Point {
            x : int;
            y : int;
            Point(px: int, py: int) throws(ErrA) {
                if (px < 0) {
                    throw ErrA(px);
                }
                x = px;
                y = py;
            }
        }

        test_struct_ctor_ok() : int {
            result : int = 0;
            try {
                p : Point(5, 10);
                result = p.x + p.y;
            } catch (e: ErrA&) {
                result = -1;
            }
            return result;
        }

        test_struct_ctor_throws() : int {
            result : int = 0;
            try {
                p : Point(-3, 10);
                result = p.x + p.y;
            } catch (e: ErrA&) {
                result = e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn_ok = jit->lookup_symbol<int(*)()>("test_struct_ctor_ok");
    REQUIRE(fn_ok != nullptr);
    REQUIRE(fn_ok() == 15);

    auto fn_throw = jit->lookup_symbol<int(*)()>("test_struct_ctor_throws");
    REQUIRE(fn_throw != nullptr);
    REQUIRE(fn_throw() == -3);
}

TEST_CASE("Exception contract: struct constructor with throws clause — local var not handled fails",
          "[gen][exceptions][contract][constructor]") {
    // A struct constructor with throws clause, and the caller declares a different exception.
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_33;

        class ErrA : public Exception { }
        class ErrB : public Exception { }

        struct Point {
            x : int;
            y : int;
            Point(px: int, py: int) throws(ErrA) {
                x = px;
                y = py;
            }
        }

        caller() : int throws(ErrB) {
            p : Point(5, 10);
            return p.x + p.y;
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception contract: temporary construction with throws clause — caught in try-catch",
          "[gen][exceptions][contract][constructor]") {
    // Throwing constructor via temporary construction inside try-catch should work.
    auto jit = gen_jit(R"(
        module gen_exceptions_34;

        class ErrA : public Exception {
            public:
            ErrA(code: int) : Exception(code) { }
        }

        class Gadget : public Exception {
            public:
            Gadget(v: int) throws(ErrA) {
                if (v < 0) {
                    throw ErrA(v);
                }
            }
        }

        test_temp_ctor() : int {
            result : int = 0;
            try {
                throw Gadget(10);
            } catch (g: Gadget&) {
                result = 1;
            } catch (e: ErrA&) {
                result = e.getCode();
            }
            return result;
        }

        test_temp_ctor_throws() : int {
            result : int = 0;
            try {
                throw Gadget(-7);
            } catch (g: Gadget&) {
                result = 1;
            } catch (e: ErrA&) {
                result = e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn_ok = jit->lookup_symbol<int(*)()>("test_temp_ctor");
    REQUIRE(fn_ok != nullptr);
    REQUIRE(fn_ok() == 1);

    auto fn_throw = jit->lookup_symbol<int(*)()>("test_temp_ctor_throws");
    REQUIRE(fn_throw != nullptr);
    REQUIRE(fn_throw() == -7);
}

TEST_CASE("Exception contract: constructor without throws clause — no enforcement",
          "[gen][exceptions][contract][constructor]") {
    // A constructor without a throws clause should not trigger any contract check.
    auto jit = gen_jit(R"(
        module gen_exceptions_35;

        class ErrA : public Exception { }

        class Simple {
            val : int;
            public:
            Simple(v: int) {
                val = v;
            }
            getVal() : int { return val; }
        }

        caller() : int throws(ErrA) {
            s : Simple! = new Simple(42);
            result : int = s->getVal();
            delete s;
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("caller");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);
}

// ════════════════════════════════════════════════════════════════════════════
//  12. Cross-module constructor throws — import library with throwing ctor
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception contract: cross-module constructor throws — local and new",
          "[gen][exceptions][contract][constructor][import][e2e]") {
    // Module A defines an exception and a class whose constructor throws it.
    // Module B imports A, constructs instances both locally and via new,
    // and catches the exception in both cases.
    auto result = build_exec_with_lib(
        // ── Library module ──
        R"K(
            module gen_exceptions_36;

            public:

            class InitError : public Exception {
                public:
                InitError(code: int) : Exception(code) { }
            }

            class Sensor {
                value : int;
                public:
                Sensor(v: int) throws(InitError) {
                    if (v < 0) {
                        throw InitError(v);
                    }
                    value = v;
                }
                getValue() : int { return value; }
            }
        )K",
        // ── Executable module ──
        R"K(
            module gen_exceptions_37;
            import gen_exceptions_36;

            test_local_ok() : int {
                result : int = 0;
                try {
                    s : gen_exceptions_36::Sensor(10);
                    result = s.getValue();
                } catch (e: gen_exceptions_36::InitError&) {
                    result = -1;
                }
                return result;
            }

            test_local_throws() : int {
                result : int = 0;
                try {
                    s : gen_exceptions_36::Sensor(-7);
                    result = s.getValue();
                } catch (e: gen_exceptions_36::InitError&) {
                    result = e.getCode();
                }
                return result;
            }

            test_new_ok() : int {
                result : int = 0;
                try {
                    s : gen_exceptions_36::Sensor! = new gen_exceptions_36::Sensor(20);
                    result = s->getValue();
                    delete s;
                } catch (e: gen_exceptions_36::InitError&) {
                    result = -1;
                }
                return result;
            }

            test_new_throws() : int {
                result : int = 0;
                try {
                    s : gen_exceptions_36::Sensor! = new gen_exceptions_36::Sensor(-3);
                    result = s->getValue();
                    delete s;
                } catch (e: gen_exceptions_36::InitError&) {
                    result = e.getCode();
                }
                return result;
            }

            main() : int {
                r1 : int = test_local_ok();
                if (r1 != 10) { return 1; }

                r2 : int = test_local_throws();
                if (r2 != -7) { return 2; }

                r3 : int = test_new_ok();
                if (r3 != 20) { return 3; }

                r4 : int = test_new_throws();
                if (r4 != -3) { return 4; }

                return 42;
            }
        )K"
    );

    if (!result.out.empty()) INFO("stdout: " << result.out);
    if (!result.err.empty()) INFO("stderr: " << result.err);

    REQUIRE(result.exit_code == 42);
}

// ════════════════════════════════════════════════════════════════════════════
//  13. ConstructionException — UniSlot/MultiSlot wrap constructor exceptions
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("ConstructionException: UniSlot construct catches throwing constructor",
          "[gen][exceptions][construction][intrinsic]") {
    // A class whose constructor throws when given a negative value.
    // UniSlot::construct wraps the exception as ConstructionException.
    auto jit = gen_jit(R"(
        module gen_exceptions_38;

        class InitErr : public Exception {
            public:
            InitErr(code: int) : Exception(code) { }
        }

        class Widget {
            val : int;
            public:
            Widget(v: int) throws(InitErr) {
                if (v < 0) {
                    throw InitErr(v);
                }
                val = v;
            }
            getVal() : int { return val; }
        }

        test_unislot_ok() : int {
            slot : UniSlot<Widget>;
            try {
                slot.construct<int>(42);
            } catch (e: ConstructionException&) {
                return -1;
            }
            result : int = slot.get().getVal();
            slot.destruct();
            return result;
        }

        test_unislot_throws() : int {
            slot : UniSlot<Widget>;
            try {
                slot.construct<int>(-7);
                return 999;
            } catch (e: ConstructionException&) {
                return e.getCode();
            }
            return -999;
        }
    )");
    REQUIRE(jit != nullptr);

    auto fn_ok = jit->lookup_symbol<int(*)()>("test_unislot_ok");
    REQUIRE(fn_ok != nullptr);
    REQUIRE(fn_ok() == 42);

    auto fn_throw = jit->lookup_symbol<int(*)()>("test_unislot_throws");
    REQUIRE(fn_throw != nullptr);
    REQUIRE(fn_throw() == 6);  // ConstructionException default code is 6
}

TEST_CASE("ConstructionException: MultiSlot construct catches throwing constructor",
          "[gen][exceptions][construction][intrinsic]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_39;

        class InitErr : public Exception {
            public:
            InitErr(code: int) : Exception(code) { }
        }

        class Widget {
            val : int;
            public:
            Widget(v: int) throws(InitErr) {
                if (v < 0) {
                    throw InitErr(v);
                }
                val = v;
            }
            getVal() : int { return val; }
        }

        test_multislot_ok() : int {
            slots : MultiSlot<Widget>;
            slots.allocate(4);
            try {
                slots.construct<int>(0, 10);
                slots.construct<int>(1, 20);
            } catch (e: ConstructionException&) {
                slots.deallocate();
                return -1;
            }
            result : int = slots.get(0).getVal() + slots.get(1).getVal();
            slots.destruct(0);
            slots.destruct(1);
            slots.deallocate();
            return result;
        }

        test_multislot_throws() : int {
            slots : MultiSlot<Widget>;
            slots.allocate(4);
            try {
                slots.construct<int>(0, 10);
                slots.construct<int>(1, -3);
                slots.destruct(0);
                slots.deallocate();
                return 999;
            } catch (e: ConstructionException&) {
                slots.destruct(0);
                slots.deallocate();
                return e.getCode();
            }
            return -999;
        }
    )");
    REQUIRE(jit != nullptr);

    auto fn_ok = jit->lookup_symbol<int(*)()>("test_multislot_ok");
    REQUIRE(fn_ok != nullptr);
    REQUIRE(fn_ok() == 30);

    auto fn_throw = jit->lookup_symbol<int(*)()>("test_multislot_throws");
    REQUIRE(fn_throw != nullptr);
    REQUIRE(fn_throw() == 6);  // ConstructionException default code is 6
}

TEST_CASE("ConstructionException: UniSlot construct — non-throwing constructor works normally",
          "[gen][exceptions][construction][intrinsic]") {
    // A simple struct without throws clause — construct() still declares throws
    // ConstructionException, so the caller must declare or catch it.
    auto jit = gen_jit(R"(
        module gen_exceptions_40;

        struct Point {
            x : int;
            y : int;
            Point(px: int, py: int) {
                x = px;
                y = py;
            }
        }

        test_nothrow() : int {
            slot : UniSlot<Point>;
            slot.construct<int, int>(3, 7);
            result : int = slot.get().x + slot.get().y;
            slot.destruct();
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_nothrow");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 10);
}

TEST_CASE("ConstructionException: a wrapped failure keeps the enclosing handler's exception",
          "[gen][exceptions][construction][intrinsic][rethrow][regression]") {
    // The wrapper must end the catch of the constructor's exception, not the enclosing one:
    // otherwise the later rethrow finds no current exception and terminates.
    auto res = build_and_exec(R"(
        module gen_exceptions_construction_in_handler;

        class OuterErr : public Exception {
        public:
            OuterErr() : Exception(41) {}
        }
        class InitErr : public Exception {
        public:
            InitErr() : Exception(7) {}
        }
        struct Widget {
            val : int;
            Widget(v : int) throws(InitErr) { throw InitErr(); }
        }

        construct() : int {
            slot : UniSlot<Widget>;
            try { slot.construct<int>(1); }
            catch (e : ConstructionException&) { return e.getCode(); }
            return -1;
        }

        check() : int throws(Exception) {
            try {
                try { throw OuterErr(); }
                catch (e : OuterErr&) {
                    if (construct() != 6) return 1;
                    throw;
                }
            } catch (e : OuterErr&) {
                return e.getCode();
            }
            return 2;
        }

        main() : int {
            try {
                if (check() != 41) return 3;
            } catch (e : Exception&) {
                return 4;
            }
            return 0;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 0);
}

TEST_CASE("ConstructionException: no throws declaration needed — FatalError propagates freely",
          "[gen][exceptions][construction][contract]") {
    // ConstructionException is now a FatalError, so calling UniSlot::construct
    // without declaring it in a throws clause should compile successfully.
    auto jit = gen_jit(R"(
        module gen_exceptions_41;

        class InitErr : public Exception { }

        class Widget {
            val : int;
            public:
            Widget(v: int) throws(InitErr) {
                val = v;
            }
        }

        caller() : int throws(InitErr) {
            slot : UniSlot<Widget>;
            slot.construct<int>(10);
            return 0;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("caller");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 0);
}

// =============================================================================
// FatalError runtime exceptions: NullPointerError hierarchy
// =============================================================================

TEST_CASE("NullDereferenceError: catch null dereference in try-catch",
          "[gen][exceptions][fatal][null-deref]") {
    auto res = build_and_exec(R"(
        module gen_exceptions_42;

        main() : int {
            p : int* = null;
            try {
                x : int = *p;
                return x;
            } catch(e : NullDereferenceError&) {
                return e.getCode();
            }
        }
    )");
    REQUIRE(res.exit_code == 8);
}

TEST_CASE("NullPointerError: catch base class matches dereference",
          "[gen][exceptions][fatal][null-base]") {
    auto res = build_and_exec(R"(
        module gen_exceptions_43;

        main() : int {
            p : int* = null;
            try {
                x : int = *p;
                return x;
            } catch(e : NullPointerError&) {
                return e.getCode();
            }
        }
    )");
    REQUIRE(res.exit_code == 8);
}

TEST_CASE("FatalError: catch base class matches null dereference",
          "[gen][exceptions][fatal][fatal-base]") {
    auto res = build_and_exec(R"(
        module gen_exceptions_44;

        main() : int {
            p : int* = null;
            try {
                x : int = *p;
                return x;
            } catch(e : FatalError&) {
                return e.getCode();
            }
        }
    )");
    REQUIRE(res.exit_code == 8);
}

TEST_CASE("NullAssignationError: catch null-to-link rebind in try-catch",
          "[gen][exceptions][fatal][null-assign]") {
    auto res = build_and_exec(R"(
        module gen_exceptions_45;

        main() : int {
            v : int = 42;
            lnk : int+ = v;
            p : int* = null;
            try {
                lnk = p;
                return 0;
            } catch(e : NullAssignationError&) {
                return e.getCode();
            }
        }
    )");
    REQUIRE(res.exit_code == 9);
}

TEST_CASE("NullDereferenceError: uncaught terminates process",
          "[gen][exceptions][fatal][null-terminate]") {
    auto res = build_and_exec(R"(
        module gen_exceptions_46;
        main() : int {
            p : int* = null;
            x : int = *p;
            return x;
        }
    )");
    REQUIRE(res.exit_code != 0);
}

TEST_CASE("IndexOutOfBoundsError: catch array OOB in try-catch",
          "[gen][exceptions][fatal][oob]") {
    auto res = build_and_exec(R"(
        module gen_exceptions_47;

        main() : int {
            a : int[3];
            a[0] = 10;
            a[1] = 20;
            a[2] = 30;
            try {
                x : int = a[5];
                return x;
            } catch(e : IndexOutOfBoundsError&) {
                return e.getCode();
            }
        }
    )");
    REQUIRE(res.exit_code == 11);
}

TEST_CASE("IndexOutOfBoundsError: uncaught terminates process",
          "[gen][exceptions][fatal][oob-terminate]") {
    auto res = build_and_exec(R"(
        module gen_exceptions_48;
        main() : int {
            a : int[3];
            a[0] = 1;
            a[3] = 99;
            return 0;
        }
    )");
    REQUIRE(res.exit_code != 0);
}


// ════════════════════════════════════════════════════════════════════════════
//  Rethrow — bare 'throw;' inside catch blocks
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: bare throw rethrows caught exception to outer handler", "[gen][exceptions][rethrow][run]") {
    // A bare 'throw;' inside a catch block should rethrow the current exception
    // to an enclosing try-catch handler.
    auto jit = gen_jit(R"(
        module gen_exceptions_49;

        class MyErr : public Exception {
            public:
            MyErr() : Exception(42) { }
        }

        test_rethrow() : int {
            result : int = 0;
            try {
                try {
                    throw MyErr();
                } catch (e: MyErr&) {
                    result = 1;
                    throw;
                }
            } catch (e: MyErr&) {
                result += e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_rethrow");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 43);  // 1 + 42
}

TEST_CASE("Exception: bare throw rethrows to caller", "[gen][exceptions][rethrow][run]") {
    // A bare 'throw;' inside a catch block rethrows the exception to the calling function.
    auto jit = gen_jit(R"(
        module gen_exceptions_50;

        class AppErr : public Exception {
            public:
            AppErr() : Exception(7) { }
        }

        rethrower() : void throws(AppErr) {
            try {
                throw AppErr();
            } catch (e: AppErr&) {
                throw;
            }
        }

        test_rethrow_caller() : int {
            result : int = 0;
            try {
                rethrower();
            } catch (e: AppErr&) {
                result = e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_rethrow_caller");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 7);
}

TEST_CASE("Exception: rethrow restores the caught type after nested cleanup failures",
          "[gen][exceptions][rethrow][nested][regression]") {
    auto jit = gen_jit(R"SRC(
        module rethrow_nested_cleanup;
        class Primary : public Exception {
        public:
            Primary() : Exception(41) {}
        }
        class Cleanup : public Exception {
        public:
            Cleanup() : Exception(82) {}
        }
        class Replacement : public Exception {
        public:
            Replacement() : Exception(93) {}
        }
        failCleanup() throws(Throwable) { throw Cleanup(); }
        rethrowPrimary(mode : int) throws(Throwable) {
            try {
                throw Primary();
            } catch (original : Throwable&) {
                try {
                    failCleanup();
                } catch (ignored : Cleanup&) {}
                if (mode == 1) throw Replacement();
                throw;
            }
        }
        rethrowNoArgs() throws(Throwable) {
            try {
                throw Primary();
            } catch (original : Throwable&) {
                try {
                    failCleanup();
                } catch (ignored : Cleanup&) {}
                throw;
            }
        }
        rethrowInFinally() throws(Throwable) {
            try {
                throw Primary();
            } catch (original : Throwable&) {
                try {
                    throw Cleanup();
                } catch (ignored : Cleanup&) {
                    return;
                } finally {
                    throw;
                }
            }
        }
        test(mode : int) : int {
            result : int = 0;
            try {
                rethrowPrimary(mode);
            } catch (wrong : Cleanup&) {
                result = -1;
            } catch (primary : Primary&) {
                result = primary.getCode();
            } catch (replacement : Replacement&) {
                result = replacement.getCode();
            } catch (other : Throwable&) {
                result = -2;
            }
            return result;
        }
        testFinally() : int {
            result : int = 0;
            try {
                rethrowInFinally();
            } catch (wrong : Cleanup&) {
                result = -1;
            } catch (primary : Primary&) {
                result = primary.getCode();
            } catch (other : Throwable&) {
                result = -2;
            }
            return result;
        }
        testNoArgs() : int {
            result : int = 0;
            try {
                rethrowNoArgs();
            } catch (wrong : Cleanup&) {
                result = -1;
            } catch (primary : Primary&) {
                result = primary.getCode();
            } catch (other : Throwable&) {
                result = -2;
            }
            return result;
        }
    )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int (*)(int)>("test");
    REQUIRE(test);
    CHECK(test(0) == 41);
    CHECK(test(1) == 93);
    auto test_no_args = jit->lookup_symbol<int (*)()>("testNoArgs");
    REQUIRE(test_no_args);
    CHECK(test_no_args() == 41);
    auto test_finally = jit->lookup_symbol<int (*)()>("testFinally");
    REQUIRE(test_finally);
    CHECK(test_finally() == 41);
}

TEST_CASE("Exception: bare throw outside catch block fails compilation", "[gen][exceptions][rethrow][resolution]") {
    // A bare 'throw;' that is not inside a catch block should produce a compile-time error.
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_51;

        class MyErr : public Exception { }

        bad_rethrow() : void throws(MyErr) {
            throw;
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception: bare throw outside catch in function body fails", "[gen][exceptions][rethrow][resolution]") {
    // A bare 'throw;' in a try body (not catch) should fail.
    REQUIRE_THROWS_AS(gen_jit_throws(R"(
        module gen_exceptions_52;

        class MyErr : public Exception { }

        bad_rethrow() : void throws(MyErr) {
            try {
                throw;
            } catch (e: MyErr&) {
            }
        }
    )"), k::log::compiler_error);
}

TEST_CASE("Exception: bare throw rethrows FatalError (unchecked)", "[gen][exceptions][rethrow][run]") {
    // FatalError-derived exceptions are unchecked, but rethrow should still work.
    auto jit = gen_jit(R"(
        module gen_exceptions_53;

        class CritErr : public FatalError {
            public:
            CritErr() : FatalError(99) { }
        }

        test_rethrow_fatal() : int {
            result : int = 0;
            try {
                try {
                    throw CritErr();
                } catch (e: CritErr&) {
                    throw;
                }
            } catch (e: CritErr&) {
                result = e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_rethrow_fatal");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 99);
}

TEST_CASE("Exception: bare throw with contract — caught by outer try-catch", "[gen][exceptions][rethrow][contract]") {
    // Rethrow inside a catch, with an enclosing outer try-catch that handles the type.
    // This should compile even if the function has a throws spec that does NOT include the type.
    auto jit = gen_jit(R"(
        module gen_exceptions_54;

        class ErrA : public Exception {
            public:
            ErrA() : Exception(11) { }
        }

        test_rethrow_contract() : int {
            result : int = 0;
            try {
                try {
                    throw ErrA();
                } catch (e: ErrA&) {
                    throw;
                }
            } catch (e: ErrA&) {
                result = e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_rethrow_contract");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 11);
}

TEST_CASE("Exception: bare throw with contract — declared in throws clause", "[gen][exceptions][rethrow][contract]") {
    // Rethrow inside a catch, function declares exception in throws clause — should compile.
    auto jit = gen_jit(R"(
        module gen_exceptions_55;

        class ErrB : public Exception {
            public:
            ErrB() : Exception(55) { }
        }

        rethrower_declared() : void throws(ErrB) {
            try {
                throw ErrB();
            } catch (e: ErrB&) {
                throw;
            }
        }

        test_rethrow_declared() : int {
            result : int = 0;
            try {
                rethrower_declared();
            } catch (e: ErrB&) {
                result = e.getCode();
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_rethrow_declared");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 55);
}


// ════════════════════════════════════════════════════════════════════════════
//  Finally block tests
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: finally executes on normal flow", "[gen][exceptions][finally]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_56;

        test_finally_normal() : int {
            result : int = 0;
            try {
                result = 1;
            } catch (e: Exception&) {
                result = -1;
            } finally {
                result += 10;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_finally_normal");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 11);
}

TEST_CASE("Exception: finally executes after catch", "[gen][exceptions][finally]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_57;

        class TestErr : public Exception {
            public:
            TestErr() : Exception(200) { }
        }

        thrower() : void throws(TestErr) {
            throw TestErr();
        }

        test_finally_after_catch() : int {
            result : int = 0;
            try {
                thrower();
                result = 1;
            } catch (e: TestErr&) {
                result = 5;
            } finally {
                result += 10;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_finally_after_catch");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 15);
}

TEST_CASE("Exception: try-finally without catch clauses", "[gen][exceptions][finally]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_58;

        test_try_finally_only() : int {
            result : int = 0;
            try {
                result = 42;
            } finally {
                ++result;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_try_finally_only");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 43);
}

TEST_CASE("Exception: finally executes on unmatched exception", "[gen][exceptions][finally]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_59;

        class ErrX : public Exception {
            public:
            ErrX() : Exception(300) { }
        }

        class ErrY : public Exception {
            public:
            ErrY() : Exception(301) { }
        }

        thrower_x() : void throws(ErrX) {
            throw ErrX();
        }

        test_finally_unmatched() : int {
            result : int = 0;
            try {
                try {
                    thrower_x();
                } catch (e: ErrY&) {
                    result = -1;
                } finally {
                    result += 100;
                }
            } catch (e: ErrX&) {
                result += 5;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_finally_unmatched");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 105);
}

TEST_CASE("Exception: nested try-finally both execute", "[gen][exceptions][finally]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_60;

        test_nested_finally() : int {
            result : int = 0;
            try {
                try {
                    result = 1;
                } finally {
                    result += 10;
                }
            } finally {
                result += 100;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_nested_finally");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 111);
}

TEST_CASE("Exception: finally with no exception and no catch", "[gen][exceptions][finally]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_61;

        test_finally_simple() : int {
            x : int = 10;
            try {
                x *= 2;
            } finally {
                x += 3;
            }
            return x;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_finally_simple");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 23);
}

TEST_CASE("Exception: finally does not suppress exception", "[gen][exceptions][finally]") {
    // The exception should propagate through the finally block to the outer catch.
    auto jit = gen_jit(R"(
        module gen_exceptions_62;

        class PropErr : public Exception {
            public:
            PropErr() : Exception(400) { }
        }

        thrower_prop() : void throws(PropErr) {
            throw PropErr();
        }

        test_finally_propagates() : int {
            result : int = 0;
            try {
                try {
                    thrower_prop();
                } finally {
                    result += 50;
                }
            } catch (e: PropErr&) {
                result += 7;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_finally_propagates");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 57);
}

TEST_CASE("Exception: parser rejects try without catch or finally", "[gen][exceptions][finally]") {
    // A try statement with neither catch nor finally should fail to parse.
    REQUIRE(compile_should_fail(R"(
        module gen_exceptions_63;

        bad() : int {
            try {
                x : int = 1;
            }
            return 0;
        }
    )", nullptr));
}


// ════════════════════════════════════════════════════════════════════════════
//  Finally Phase 2: return/break/continue inside try-catch-finally
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception: finally runs on return from try body", "[gen][exceptions][finally][finally-phase2]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_64;

        private:
        g_finally_ran : int = 0;

        public:
        get_finally_flag() : int {
            return g_finally_ran;
        }

        test_return_from_try() : int {
            g_finally_ran = 0;
            try {
                g_finally_ran = 100;
                return 42;
            } finally {
                ++g_finally_ran;
            }
            return -1;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_return_from_try");
    auto get_flag = jit->lookup_symbol<int(*)()>("get_finally_flag");
    REQUIRE(fn != nullptr);
    REQUIRE(get_flag != nullptr);
    REQUIRE(fn() == 42);
    REQUIRE(get_flag() == 101);
}

TEST_CASE("Exception: finally runs on return from catch body", "[gen][exceptions][finally][finally-phase2]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_65;

        class ErrP2 : public Exception {
            public:
            ErrP2() : Exception(500) { }
        }

        thrower_p2() : void throws(ErrP2) {
            throw ErrP2();
        }

        private:
        g_finally_ran2 : int = 0;

        public:
        get_finally_flag2() : int {
            return g_finally_ran2;
        }

        test_return_from_catch() : int {
            g_finally_ran2 = 0;
            try {
                thrower_p2();
            } catch (e: ErrP2&) {
                g_finally_ran2 = 200;
                return 99;
            } finally {
                ++g_finally_ran2;
            }
            return -1;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_return_from_catch");
    auto get_flag = jit->lookup_symbol<int(*)()>("get_finally_flag2");
    REQUIRE(fn != nullptr);
    REQUIRE(get_flag != nullptr);
    REQUIRE(fn() == 99);
    REQUIRE(get_flag() == 201);
}

TEST_CASE("Exception: finally runs on break from try body in loop", "[gen][exceptions][finally][finally-phase2]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_66;

        test_break_in_try() : int {
            result : int = 0;
            i : int = 0;
            while (i < 10) {
                try {
                    ++result;
                    if (i == 3) {
                        break;
                    }
                } finally {
                    result += 100;
                }
                ++i;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_break_in_try");
    REQUIRE(fn != nullptr);
    // Iterations: i=0: +1+100, i=1: +1+100, i=2: +1+100, i=3: +1+100(break)
    // = 4 + 400 = 404
    REQUIRE(fn() == 404);
}

TEST_CASE("Exception: finally runs on continue from try body in loop", "[gen][exceptions][finally][finally-phase2]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_67;

        test_continue_in_try() : int {
            result : int = 0;
            i : int = 0;
            while (i < 5) {
                ++i;
                try {
                    if (i == 3) {
                        continue;
                    }
                    ++result;
                } finally {
                    result += 10;
                }
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_continue_in_try");
    REQUIRE(fn != nullptr);
    // i=1: +1+10, i=2: +1+10, i=3: continue(+10), i=4: +1+10, i=5: +1+10
    // = 4 + 50 = 54
    REQUIRE(fn() == 54);
}

TEST_CASE("Exception: finally runs on break from catch body in loop", "[gen][exceptions][finally][finally-phase2]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_68;

        class ErrLoop : public Exception {
            public:
            ErrLoop() : Exception(501) { }
        }

        thrower_loop() : void throws(ErrLoop) {
            throw ErrLoop();
        }

        test_break_in_catch() : int {
            result : int = 0;
            i : int = 0;
            while (i < 10) {
                try {
                    thrower_loop();
                } catch (e: ErrLoop&) {
                    ++result;
                    if (i == 2) {
                        break;
                    }
                } finally {
                    result += 100;
                }
                ++i;
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_break_in_catch");
    REQUIRE(fn != nullptr);
    // i=0: catch(+1)+finally(+100), i=1: catch(+1)+finally(+100), i=2: catch(+1)+finally(+100)+break
    // = 3 + 300 = 303
    REQUIRE(fn() == 303);
}

TEST_CASE("Exception: nested finally on return", "[gen][exceptions][finally][finally-phase2]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_69;

        private:
        g_order : int = 0;

        public:
        get_order() : int {
            return g_order;
        }

        test_nested_finally_return() : int {
            g_order = 0;
            try {
                try {
                    g_order = 1;
                    return 77;
                } finally {
                    g_order = g_order * 10 + 2;
                }
            } finally {
                g_order = g_order * 10 + 3;
            }
            return -1;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_nested_finally_return");
    auto get_order_fn = jit->lookup_symbol<int(*)()>("get_order");
    REQUIRE(fn != nullptr);
    REQUIRE(get_order_fn != nullptr);
    REQUIRE(fn() == 77);
    // g_order: 1 -> inner finally: 1*10+2=12 -> outer finally: 12*10+3=123
    REQUIRE(get_order_fn() == 123);
}

TEST_CASE("Exception: finally with continue in for loop", "[gen][exceptions][finally][finally-phase2]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_70;

        test_finally_continue_for() : int {
            result : int = 0;
            for (i : int = 0; i < 4; ++i) {
                try {
                    if (i == 2) {
                        continue;
                    }
                    result += i;
                } finally {
                    result += 100;
                }
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_finally_continue_for");
    REQUIRE(fn != nullptr);
    // i=0: +0+100, i=1: +1+100, i=2: continue+100, i=3: +3+100
    // = (0+1+3) + 400 = 404
    REQUIRE(fn() == 404);
}

// ════════════════════════════════════════════════════════════════════════════
//  Exception chaining (cause)
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception chaining: getCause returns null when no cause", "[gen][exceptions][chaining]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_71;

        class MyErr : public Exception {
        public:
            MyErr() : Exception(42) {}
        }

        test_no_cause() : int {
            result : int = 0;
            try {
                e : MyErr;
                throw e;
            } catch (ex : MyErr&) {
                result = ex.getCode();
                cause : Throwable* = ex.getCause();
                if (cause == null) {
                    result += 100;
                }
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_no_cause");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 142);
}

TEST_CASE("Exception chaining: hasCause false when no cause", "[gen][exceptions][chaining]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_72;

        class MyErr : public Exception {
        public:
            MyErr() : Exception(10) {}
        }

        test_hascause() : int {
            result : int = 0;
            try {
                e : MyErr;
                throw e;
            } catch (ex : MyErr&) {
                if (ex.hasCause()) {
                    result = 1;
                } else {
                    result = 2;
                }
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_hascause");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 2);
}

TEST_CASE("Exception chaining: throw with cause preserves cause pointer", "[gen][exceptions][chaining]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_73;

        class OrigErr : public Exception {
        public:
            OrigErr() : Exception(10) {}
        }

        class WrapErr : public Exception {
        public:
            WrapErr(cause: Throwable?) : Exception(20, cause) {}
        }

        test_chain() : int {
            result : int = 0;
            try {
                try {
                    e : OrigErr;
                    throw e;
                } catch (orig : OrigErr&) {
                    throw WrapErr(orig);
                }
            } catch (wrap : WrapErr&) {
                result = wrap.getCode();
                if (wrap.hasCause()) {
                    result += 100;
                }
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_chain");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 120);
}

TEST_CASE("Exception chaining: getCause returns valid cause with correct code", "[gen][exceptions][chaining]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_74;

        class OrigErr : public Exception {
        public:
            OrigErr() : Exception(7) {}
        }

        class WrapErr : public Exception {
        public:
            WrapErr(cause: Throwable?) : Exception(99, cause) {}
        }

        test_cause_code() : int {
            result : int = 0;
            try {
                try {
                    e : OrigErr;
                    throw e;
                } catch (orig : OrigErr&) {
                    throw WrapErr(orig);
                }
            } catch (wrap : WrapErr&) {
                result = wrap.getCode();
                cause : Throwable* = wrap.getCause();
                if (cause != null) {
                    result = result + cause->getCode();
                }
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_cause_code");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 106);  // 99 + 7
}

TEST_CASE("Exception chaining: cause survives after inner catch exits", "[gen][exceptions][chaining]") {
    // Critical test: the cause (original exception) must survive even after
    // __cxa_end_catch frees it (because we retained it via __k_exception_retain).
    auto jit = gen_jit(R"(
        module gen_exceptions_75;

        class InnerErr : public Exception {
        public:
            InnerErr() : Exception(55) {}
        }

        class OuterErr : public Exception {
        public:
            OuterErr(cause: Throwable?) : Exception(66, cause) {}
        }

        risky() : void throws(InnerErr) {
            e : InnerErr;
            throw e;
        }

        wrapper() : void throws(OuterErr) {
            try {
                risky();
            } catch (inner : InnerErr&) {
                throw OuterErr(inner);
            }
        }

        test_survive() : int {
            result : int = 0;
            try {
                wrapper();
            } catch (outer : OuterErr&) {
                result = outer.getCode();
                cause : Throwable* = outer.getCause();
                if (cause != null) {
                    result = result + cause->getCode();
                }
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_survive");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 121);  // 66 + 55
}

TEST_CASE("Exception chaining: multi-level chaining (A causes B causes C)", "[gen][exceptions][chaining]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_76;

        class ErrA : public Exception {
        public:
            ErrA() : Exception(1) {}
        }

        class ErrB : public Exception {
        public:
            ErrB(cause: Throwable?) : Exception(2, cause) {}
        }

        class ErrC : public Exception {
        public:
            ErrC(cause: Throwable?) : Exception(3, cause) {}
        }

        test_multi_chain() : int {
            result : int = 0;
            try {
                try {
                    try {
                        a : ErrA;
                        throw a;
                    } catch (ea : ErrA&) {
                        throw ErrB(ea);
                    }
                } catch (eb : ErrB&) {
                    throw ErrC(eb);
                }
            } catch (ec : ErrC&) {
                result = ec.getCode();
                b : Throwable* = ec.getCause();
                if (b != null) {
                    result = result + b->getCode() * 10;
                    a : Throwable* = b->getCause();
                    if (a != null) {
                        result = result + a->getCode() * 100;
                    }
                }
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_multi_chain");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 123);  // 3 + 2*10 + 1*100
}

TEST_CASE("Exception chaining: FatalError with cause", "[gen][exceptions][chaining]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_77;

        class AppErr : public Exception {
        public:
            AppErr() : Exception(11) {}
        }

        class AppFatal : public FatalError {
        public:
            AppFatal(cause: Throwable?) : FatalError(22, cause) {}
        }

        test_fatal_chain() : int {
            result : int = 0;
            try {
                try {
                    e : AppErr;
                    throw e;
                } catch (orig : AppErr&) {
                    throw AppFatal(orig);
                }
            } catch (fatal : AppFatal&) {
                result = fatal.getCode();
                cause : Throwable* = fatal.getCause();
                if (cause != null) {
                    result = result + cause->getCode();
                }
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_fatal_chain");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 33);  // 22 + 11
}

TEST_CASE("Exception chaining: null cause via explicit null argument", "[gen][exceptions][chaining]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_78;

        class WrapErr : public Exception {
        public:
            WrapErr(cause: Throwable?) : Exception(50, cause) {}
        }

        test_null_cause() : int {
            result : int = 0;
            try {
                throw WrapErr(null);
            } catch (w : WrapErr&) {
                result = w.getCode();
                if (w.hasCause()) {
                    result += 1000;
                } else {
                    ++result;
                }
            }
            return result;
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test_null_cause");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 51);  // 50 + 1 (no cause)
}


// ════════════════════════════════════════════════════════════════════════════
//  Exception unwinding cleanup — destructors and owner cleanup
// ════════════════════════════════════════════════════════════════════════════

TEST_CASE("Exception unwinding: struct destructor called on throw",
          "[gen][exceptions][unwinding][dtor]") {
    // Verify that when an exception propagates through a scope, destructors of
    // local struct variables are called during unwinding.
    auto res = build_and_exec(R"(
        module gen_exceptions_79;

        dtor_count : int = 0;

        class Err : public Exception {
        public:
            Err() : Exception(1) {}
        }

        struct Tracked {
            _id : int;
            Tracked(id: int) : _id(id) { }
            ~Tracked() { ++dtor_count; }
        }

        thrower() {
            throw Err();
        }

        test_unwind() : int {
            a : Tracked(1);
            b : Tracked(2);
            thrower();
            return 0;
        }

        main() : int {
            try {
                test_unwind();
            } catch(e : Exception&) {
                // dtor_count should be 2 (both a and b destroyed during unwind)
            }
            return dtor_count;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 2);
}

TEST_CASE("Exception unwinding: destructor order is reverse declaration",
          "[gen][exceptions][unwinding][dtor-order]") {
    // Destructors during unwinding should run in reverse declaration order.
    // We encode the destruction order in a global variable.
    auto res = build_and_exec(R"(
        module gen_exceptions_80;

        order : int = 0;

        class Err : public Exception {
        public:
            Err() : Exception(1) {}
        }

        struct Marker {
            _id : int;
            Marker(id: int) : _id(id) { }
            ~Marker() { order = order * 10 + _id; }
        }

        thrower() {
            throw Err();
        }

        test_unwind_order() : int {
            a : Marker(1);
            b : Marker(2);
            c : Marker(3);
            thrower();
            return 0;
        }

        main() : int {
            try {
                test_unwind_order();
            } catch(e : Exception&) { }
            // Reverse order: c(3) then b(2) then a(1) → 321
            // Return modular check: 321 - 256 = 65; use direct comparison
            if (order == 321) { return 99; }
            return order;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 99);
}

TEST_CASE("Exception unwinding: owner freed on throw",
          "[gen][exceptions][unwinding][owner]") {
    // When an exception propagates through a scope with owner variables,
    // the owned memory should be freed (delete called) during unwinding.
    auto res = build_and_exec(R"(
        module gen_exceptions_81;

        free_count : int = 0;

        class Err : public Exception {
        public:
            Err() : Exception(1) {}
        }

        struct Resource {
            _v : int;
            Resource() : _v(42) { }
            ~Resource() { ++free_count; }
        }

        thrower() {
            throw Err();
        }

        test_owner_cleanup() : int {
            r : Resource! = new Resource();
            thrower();
            return 0;
        }

        main() : int {
            try {
                test_owner_cleanup();
            } catch(e : Exception&) { }
            return free_count;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 1);
}

TEST_CASE("Exception unwinding: null owner not freed",
          "[gen][exceptions][unwinding][owner-null]") {
    // An owner that is null at the time of unwinding should NOT be freed.
    auto res = build_and_exec(R"(
        module gen_exceptions_82;

        free_count : int = 0;

        class Err : public Exception {
        public:
            Err() : Exception(1) {}
        }

        struct Resource {
            _v : int;
            Resource() : _v(42) { }
            ~Resource() { ++free_count; }
        }

        thrower() {
            throw Err();
        }

        test_null_owner() : int {
            r : Resource! = null;
            thrower();
            return 0;
        }

        main() : int {
            try {
                test_null_owner();
            } catch(e : Exception&) { }
            return free_count;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 0);
}

TEST_CASE("Exception unwinding: nested scopes cleanup inner then outer",
          "[gen][exceptions][unwinding][nested]") {
    // With nested scopes, inner scope cleanup runs first, then outer scope.
    auto res = build_and_exec(R"(
        module gen_exceptions_83;

        order : int = 0;

        class Err : public Exception {
        public:
            Err() : Exception(1) {}
        }

        struct Marker {
            _id : int;
            Marker(id: int) : _id(id) { }
            ~Marker() { order = order * 10 + _id; }
        }

        thrower() {
            throw Err();
        }

        test_nested() : int {
            outer : Marker(1);
            {
                inner : Marker(2);
                thrower();
            }
            return 0;
        }

        main() : int {
            try {
                test_nested();
            } catch(e : Exception&) { }
            return order;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    // Inner(2) destroyed first, then Outer(1) → 21
    REQUIRE(res.exit_code == 21);
}

TEST_CASE("Exception unwinding: try-catch inside cleanup scope catches normally",
          "[gen][exceptions][unwinding][try-inside-scope]") {
    // A try-catch inside a block with cleanup vars should catch exceptions normally.
    // The outer scope vars should NOT be destroyed if the exception is caught.
    auto res = build_and_exec(R"(
        module gen_exceptions_84;

        dtor_count : int = 0;

        class Err : public Exception {
        public:
            Err() : Exception(7) {}
        }

        struct Guard {
            _id : int;
            Guard(id: int) : _id(id) { }
            ~Guard() { ++dtor_count; }
        }

        test_catch_inside() : int {
            g : Guard(1);
            result : int = 0;
            try {
                throw Err();
            } catch(e : Err&) {
                result = e.getCode();
            }
            return result;
        }

        main() : int {
            r : int = test_catch_inside();
            // dtor_count should be 1 (g destroyed at scope exit, not during unwind)
            // r should be 7 (caught exception code)
            return r * 10 + dtor_count;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    // r=7, dtor_count=1 → 71
    REQUIRE(res.exit_code == 71);
}

TEST_CASE("Exception unwinding: unconstructed vars not destroyed",
          "[gen][exceptions][unwinding][construction-flag]") {
    // If an exception is thrown before a variable is constructed, its destructor
    // should NOT be called during unwinding.
    auto res = build_and_exec(R"(
        module gen_exceptions_85;

        dtor_count : int = 0;

        class Err : public Exception {
        public:
            Err() : Exception(1) {}
        }

        struct Widget {
            _v : int;
            Widget(v: int) : _v(v) { }
            ~Widget() { ++dtor_count; }
        }

        thrower() {
            throw Err();
        }

        test_partial_construction() : int {
            a : Widget(1);
            thrower();
            b : Widget(2);
            return 0;
        }

        main() : int {
            try {
                test_partial_construction();
            } catch(e : Exception&) { }
            return dtor_count;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    // Only 'a' was constructed before throw → dtor_count = 1
    REQUIRE(res.exit_code == 1);
}

TEST_CASE("Exception unwinding: owner param freed on throw in function body",
          "[gen][exceptions][unwinding][owner-param]") {
    // An owner parameter should be freed if the function body throws.
    auto res = build_and_exec(R"(
        module gen_exceptions_86;

        free_count : int = 0;

        class Err : public Exception {
        public:
            Err() : Exception(1) {}
        }

        struct Resource {
            _v : int;
            Resource() : _v(99) { }
            ~Resource() { ++free_count; }
        }

        consumer(r : Resource!) : int {
            throw Err();
            delete r;
            return 0;
        }

        main() : int {
            p : Resource! = new Resource();
            try {
                consumer(p);
            } catch(e : Exception&) { }
            return free_count;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    // Resource dtor called once (during unwind of consumer's owner param)
    REQUIRE(res.exit_code == 1);
}

TEST_CASE("Exception unwinding: intermediate frame locals cleaned before outer catch",
          "[gen][exceptions][unwinding][multi-frame]") {
    auto res = build_and_exec(R"(
        module gen_exceptions_87;

        order : int = 0;

        class Err : public Exception {
        public:
            Err() : Exception(1) {}
        }

        struct Guard {
            _id : int;
            Guard(id: int) : _id(id) { }
            ~Guard() { order = order * 10 + _id; }
        }

        inner() {
            throw Err();
        }

        middle() : int {
            innerGuard : Guard(1);
            inner();
            return 0;
        }

        outer() : int {
            outerGuard : Guard(2);
            try {
                middle();
            } catch (e : Exception&) { }
            return order;
        }

        main() : int {
            return outer();
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    // The middle frame local must be destroyed before control reaches the outer catch.
    REQUIRE(res.exit_code == 1);
}

TEST_CASE("Exception unwinding: factory finally propagates to caller with live owners",
          "[gen][exceptions][unwinding][finally][owner][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"K(
        module exception_after_finally_factory;

        finallyCount : int = 0;
        insideDrops : int = 0;
        keyDrops : int = 0;
        resultDrops : int = 0;
        failedTransfers : int = 0;

        struct Guard {
            ~Guard() { ++insideDrops; }
        }
        class BaseFailure : public Exception {
            BaseFailure(code : int) : Exception(code) {}
        }
        class OperationFailure : public BaseFailure {
            OperationFailure() : BaseFailure(604) {}
        }
        class Key {
        public:
            value : int;
            Key() : value(1) {}
            ~Key() { ++keyDrops; }
        }
        class Result {
            ~Result() { ++resultDrops; }
        }

        failingArgument() : int throws(OperationFailure) {
            throw OperationFailure();
        }
        consume(owner : Key!, value : int) {
            if (value == 0) delete owner;
        }

        factory(algorithm : const String&, key : const Key&, mode : int)
                : Result! throws(BaseFailure) {
            encoded : unsigned byte[]! = algorithm.toUtf8();
            valid : bool = true;
            try {
                if (encoded.size == 0u || key.value == 0) valid = false;
                if (mode == 1) throw OperationFailure();
                if (mode == 5) consume(new Key(), failingArgument());
                {
                    guard : Guard;
                    if (mode == 2) throw OperationFailure();
                }
            } finally {
                delete encoded;
                ++finallyCount;
            }
            if (!valid) return null;
            if (mode == 3) throw OperationFailure();
            transferred : bool = false;
            try {
                result : Result! = new Result();
                transferred = true;
                return result;
            } finally {
                if (!transferred) ++failedTransfers;
            }
        }

        test(mode : int) : int {
            finallyCount = 0;
            insideDrops = 0;
            keyDrops = 0;
            resultDrops = 0;
            failedTransfers = 0;
            caught : int = 0;
            try {
                raw : unsigned byte[]! = new unsigned byte[16u];
                key : Key! = new Key();
                result : Result! = factory(String("digest"), key, mode);
                if (result == null || raw.size != 16u) return 1;
            } catch (e : OperationFailure&) {
                caught = e.getCode();
            } catch (e : BaseFailure&) {
                return 2;
            }
            if (finallyCount != 1 || failedTransfers != 0) return 3;
            if (keyDrops != (mode == 5 ? 2 : 1)) return 8;
            if (insideDrops != (mode == 1 || mode == 5 ? 0 : 1)) return 6;
            if (mode != 0) return caught == 604 && resultDrops == 0 ? 0 : 4;
            return caught == 0 && resultDrops == 1 ? 0 : 5;
        }

        testLocalCatch() : int {
            finallyCount = 0;
            insideDrops = 0;
            caught : int = 0;
            try {
                try {
                    guard : Guard;
                    throw OperationFailure();
                } finally {
                    ++finallyCount;
                }
            } catch (e : OperationFailure&) {
                caught = e.getCode();
            }
            return caught == 604 && finallyCount == 1 && insideDrops == 1 ? 0 : 7;
        }

        testLocalArgumentCatch() : int {
            finallyCount = 0;
            keyDrops = 0;
            caught : int = 0;
            try {
                try {
                    consume(new Key(), failingArgument());
                } finally {
                    ++finallyCount;
                }
            } catch (e : OperationFailure&) {
                caught = e.getCode();
            }
            return caught == 604 && finallyCount == 1 && keyDrops == 1 ? 0 : 9;
        }
    )K", false, optimize);
    REQUIRE(jit);
    INFO("optimize=" << optimize);
    auto test = jit->lookup_symbol<int (*)(int)>("test");
    auto testLocalCatch = jit->lookup_symbol<int (*)()>("testLocalCatch");
    auto testLocalArgumentCatch = jit->lookup_symbol<int (*)()>("testLocalArgumentCatch");
    REQUIRE(test);
    REQUIRE(testLocalCatch);
    REQUIRE(testLocalArgumentCatch);

    for (int mode : {1, 2, 3, 0, 4, 5, 6}) {
        INFO("mode=" << mode);
        const pid_t child = fork();
        REQUIRE(child >= 0);
        if (child == 0) {
            alarm(10);
            _exit(mode == 4 ? testLocalCatch()
                            : mode == 6 ? testLocalArgumentCatch() : test(mode));
        }
        int status = 0;
        pid_t waited;
        do {
            waited = waitpid(child, &status, 0);
        } while (waited < 0 && errno == EINTR);
        REQUIRE(waited == child);
        INFO("child status=" << status);
        REQUIRE(WIFEXITED(status));
        CHECK(WEXITSTATUS(status) == 0);
    }
}

namespace {

void check_bounded_exception_probe(int (*probe)()) {
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        alarm(10);
        _exit(probe());
    }
    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    REQUIRE(waited == child);
    INFO("child status=" << status);
    CHECK(WIFEXITED(status));
    if (WIFEXITED(status)) CHECK(WEXITSTATUS(status) == 0);
}

}

TEST_CASE("Exception unwinding: displaced pending exceptions release their objects",
          "[gen][exceptions][finally][lifetime][regression]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto comp = compile_model_with_stdlib(R"K(
        module pending_exception_lifetime;
        outerDrops: int = 0;
        primaryDrops: int = 0;
        cleanupDrops: int = 0;
        replacementDrops: int = 0;
        class Outer : public FatalError {
        public:
            Outer() : FatalError(41) {}
        }
        class Primary : public FatalError {
        public:
            Primary() : FatalError(42) {}
        }
        class Cleanup : public FatalError {
        public:
            Cleanup(cause: Throwable?) : FatalError(43, cause) {}
        }
        class Replacement : public FatalError {
        public:
            Replacement(cause: Throwable?) : FatalError(44, cause) {}
        }
        struct Guard {
            cause: Throwable?;
            Guard(value: Throwable?) : cause(value) {}
            ~Guard() { throw Cleanup(cause); }
        }
        replace(cause: Throwable?): int {
            try { throw Primary(); }
            catch (e: Primary&) {
                guard: Guard(e);
                return -1;
            } finally { throw Replacement(cause); }
            return -2;
        }
        replaceInOuter(): int {
            try {
                try { throw Outer(); }
                catch (outer: Outer&) {
                    try { replace(outer); }
                    catch (e: Replacement&) {
                        cause: Throwable* = e.getCause();
                        if (e.getCode() != 44 || cause == null || cause->getCode() != 41) return 1;
                    }
                }
            } catch (wrong: Throwable&) { return 2; }
            return 0;
        }
        propagate(): int {
            try {
                try { throw Primary(); }
                catch (e: Primary&) {
                    guard: Guard(e);
                    return 3;
                } finally {}
            } catch (e: Cleanup&) {
                cause: Throwable* = e.getCause();
                return e.getCode() == 43 && cause != null && cause->getCode() == 42 ? 0 : 4;
            }
            return 5;
        }
        handledInsideFinally(): int {
            try {
                try { throw Primary(); }
                catch (e: Primary&) {
                    guard: Guard(e);
                    return 15;
                } finally {
                    try { throw Replacement(null); }
                    catch (ignored: Replacement&) {}
                }
            } catch (e: Cleanup&) {
                cause: Throwable* = e.getCause();
                return e.getCode() == 43 && cause != null && cause->getCode() == 42 ? 0 : 16;
            }
            return 17;
        }
        suppressReturn(): int {
            try { throw Primary(); }
            catch (e: Primary&) {
                guard: Guard(e);
                return 6;
            } finally { return 0; }
            return 7;
        }
        suppressLoop(mode: int): int {
            i: int = 0;
            while (i < 1) {
                ++i;
                try { throw Primary(); }
                catch (e: Primary&) {
                    guard: Guard(e);
                    return 8;
                } finally {
                    if (mode == 0) break;
                    continue;
                }
            }
            return 0;
        }
        unmatched(): int {
            try {
                try { throw Cleanup(null); }
                finally { throw Replacement(null); }
            } catch (e: Replacement&) { return e.getCode() == 44 ? 0 : 9; }
            return 10;
        }
        rethrowOuter(): int {
            try {
                try { throw Outer(); }
                catch (outer: Outer&) {
                    try { throw Primary(); }
                    catch (e: Primary&) {
                        guard: Guard(e);
                        return 11;
                    } finally { throw; }
                }
            } catch (e: Outer&) { return e.getCode() == 41 ? 0 : 12; }
            catch (wrong: Throwable&) { return 13; }
            return 14;
        }
        breakExit(): int { return suppressLoop(0); }
        continueExit(): int { return suppressLoop(1); }
    )K");
    REQUIRE(comp);
    auto& mod = comp->get_context_for_test()->module();
    auto* i32 = llvm::Type::getInt32Ty(mod.getContext());
    struct counter_mapping { const char* exception; const char* counter; };
    for (const auto& mapping : {
             counter_mapping{"Outer", "outerDrops"}, counter_mapping{"Primary", "primaryDrops"},
             counter_mapping{"Cleanup", "cleanupDrops"}, counter_mapping{"Replacement", "replacementDrops"}}) {
        auto agg = find_aggregate(comp, mapping.exception);
        REQUIRE(agg);
        auto* dtor = mod.getFunction("__k_exc_dtor_" + k::model::mangler::mangle_rtti(agg->get_name()));
        REQUIRE(dtor);
        auto* counter = mod.getNamedGlobal(comp->get_element_mangled_name(mapping.counter));
        REQUIRE(counter);
        REQUIRE(counter->getValueType() == i32);
        llvm::IRBuilder<> builder(&dtor->getEntryBlock(), dtor->getEntryBlock().begin());
        auto* count = builder.CreateLoad(i32, counter);
        builder.CreateStore(builder.CreateAdd(count, llvm::ConstantInt::get(i32, 1)), counter);
    }
    if (optimize) comp->optimize_gen_code();
    REQUIRE(comp->verify_gen_code());
    auto jit = comp->to_jit();
    REQUIRE(jit);
    auto* outer = jit->lookup_symbol<int*>("outerDrops");
    auto* primary = jit->lookup_symbol<int*>("primaryDrops");
    auto* cleanup = jit->lookup_symbol<int*>("cleanupDrops");
    auto* replacement = jit->lookup_symbol<int*>("replacementDrops");
    REQUIRE(outer);
    REQUIRE(primary);
    REQUIRE(cleanup);
    REQUIRE(replacement);
    struct probe { const char* name; int outer; int primary; int cleanup; int replacement; };
    for (const auto& test : {
             probe{"replaceInOuter", 1, 1, 1, 1}, probe{"propagate", 0, 1, 1, 0},
             probe{"handledInsideFinally", 0, 1, 1, 1},
             probe{"suppressReturn", 0, 1, 1, 0}, probe{"breakExit", 0, 1, 1, 0},
             probe{"continueExit", 0, 1, 1, 0}, probe{"unmatched", 0, 0, 1, 1},
             probe{"rethrowOuter", 1, 1, 1, 0}}) {
        INFO(test.name);
        auto fn = jit->lookup_symbol<int (*)()>(test.name);
        REQUIRE(fn);
        const pid_t child = fork();
        REQUIRE(child >= 0);
        if (child == 0) {
            alarm(10);
            const int baseline = std::uncaught_exceptions();
            const int result = fn();
            _exit(result == 0 && std::uncaught_exceptions() == baseline &&
                  *outer == test.outer && *primary == test.primary &&
                  *cleanup == test.cleanup && *replacement == test.replacement ? 0 : 1);
        }
        int status = 0;
        pid_t waited;
        do {
            waited = waitpid(child, &status, 0);
        } while (waited < 0 && errno == EINTR);
        REQUIRE(waited == child);
        INFO("child status=" << status);
        REQUIRE(WIFEXITED(status));
        CHECK(WEXITSTATUS(status) == 0);
    }
}

TEST_CASE("Exception unwinding: catch-local cleanup crosses its catch boundary",
          "[gen][exceptions][finally][unwinding][regression]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"K(
        module catch_local_exit_cleanup;
        order: int = 0;
        noiseSeen: int = 0;
        quietDrops: int = 0;
        resultDrops: int = 0;
        failCleanup: bool = false;

        class Outer : public FatalError {
        public:
            Outer() : FatalError(41) {}
        }
        class Primary : public FatalError {
        public:
            Primary() : FatalError(42) {}
        }
        class Cleanup : public FatalError {
        public:
            Cleanup() : FatalError(43) {}
        }
        class Noise : public FatalError {
        public:
            Noise() : FatalError(44) {}
        }
        struct Guard {
            id: int;
            Guard(value: int) : id(value) {}
            ~Guard() {
                order = order * 10 + id;
                if (id == 2 && failCleanup) throw Cleanup();
            }
        }
        struct Quiet {
            Quiet() {}
            ~Quiet() { ++quietDrops; }
        }
        struct Result {
            id: int;
            Result(value: int) : id(value) {}
            ~Result() { ++resultDrops; order = order * 10 + 4; }
        }
        reset(fail: bool) {
            order = 0;
            noiseSeen = 0;
            quietDrops = 0;
            resultDrops = 0;
            failCleanup = fail;
        }
        exitCatch(mode: int): int {
            i: int = 0;
            while (i < 1) {
                ++i;
                try { throw Primary(); }
                catch (e: Primary&) {
                    first: Guard = Guard(1);
                    second: Guard = Guard(2);
                    if (mode == 0) return 17;
                    if (mode == 2) break;
                    if (mode == 3) continue;
                }
                finally {
                    try {
                        quiet: Quiet = Quiet();
                        throw Noise();
                    } catch (e: Noise&) { ++noiseSeen; }
                    order = order * 10 + 3;
                }
                return 19;
            }
            return 21;
        }
        returnResult(): Result {
            while (true) {
                if (r: Result = Result(42); true) {
                    try { throw Primary(); }
                    catch (e: Primary&) {
                        first: Guard = Guard(1);
                        second: Guard = Guard(2);
                        return r;
                    }
                    finally {
                        try {
                            quiet: Quiet = Quiet();
                            throw Noise();
                        } catch (e: Noise&) { ++noiseSeen; }
                        order = order * 10 + 3;
                    }
                    return r;
                }
            }
        }
        noFinally(fail: bool): int {
            try { throw Primary(); }
            catch (e: Primary&) {
                if (fail) {
                    second: Guard = Guard(2);
                    return 17;
                }
                return 17;
            }
            return 19;
        }
        throwFromCatch() {
            try { throw Primary(); }
            catch (e: Primary&) {
                first: Guard = Guard(1);
                second: Guard = Guard(2);
                throw Cleanup();
            }
            finally { order = order * 10 + 3; }
        }
        replacingFinally(): int {
            try { throw Primary(); }
            catch (e: Primary&) {
                first: Guard = Guard(1);
                second: Guard = Guard(2);
                return 17;
            }
            finally { order = order * 10 + 3; throw Noise(); }
            return 19;
        }
        testExit(mode: int): int {
            reset(true);
            code: int = 0;
            try { exitCatch(mode); }
            catch (wrong: Noise&) { return 1; }
            catch (e: Cleanup&) { code = e.getCode(); }
            catch (wrong: Throwable&) { return 2; }
            return code == 43 && order == 213 && noiseSeen == 1 &&
                quietDrops == 1 ? 0 : 3;
        }
        testNormal(mode: int): int {
            reset(false);
            value: int = exitCatch(mode);
            expected: int = mode == 0 ? 17 : (mode == 1 ? 19 : 21);
            return value == expected && order == 213 && noiseSeen == 1 &&
                quietDrops == 1 ? 0 : 4;
        }
        testNested(): int {
            reset(true);
            code: int = 0;
            try {
                try { throw Outer(); }
                catch (outer: Outer&) {
                    try { exitCatch(0); }
                    catch (e: Cleanup&) { if (e.getCode() != 43) return 5; }
                    throw;
                }
            } catch (e: Outer&) { code = e.getCode(); }
            catch (wrong: Throwable&) { return 6; }
            return code == 41 && order == 213 && noiseSeen == 1 &&
                quietDrops == 1 ? 0 : 7;
        }
        testNoFinally(fail: bool): int {
            reset(fail);
            code: int = 0;
            try {
                try { throw Outer(); }
                catch (outer: Outer&) {
                    try {
                        if (noFinally(fail) != 17) return 8;
                    } catch (e: Cleanup&) { code = e.getCode(); }
                    throw;
                }
            } catch (e: Outer&) {
                if (e.getCode() != 41) return 9;
            } catch (wrong: Throwable&) { return 10; }
            return code == (fail ? 43 : 0) && order == (fail ? 2 : 0) ? 0 : 11;
        }
        testResult(): int {
            reset(true);
            code: int = 0;
            try { value: Result = returnResult(); }
            catch (wrong: Noise&) { return 12; }
            catch (e: Cleanup&) { code = e.getCode(); }
            catch (wrong: Throwable&) { return 13; }
            return code == 43 && order == 2134 && resultDrops == 1 &&
                noiseSeen == 1 && quietDrops == 1 ? 0 : 14;
        }
        testNormalResult(): int {
            reset(false);
            {
                value: Result = returnResult();
                if (value.id != 42 || order != 213 || resultDrops != 0) return 19;
            }
            return order == 2134 && resultDrops == 1 &&
                noiseSeen == 1 && quietDrops == 1 ? 0 : 20;
        }
        testThrowFromCatch(): int {
            reset(false);
            code: int = 0;
            try { throwFromCatch(); }
            catch (e: Cleanup&) { code = e.getCode(); }
            catch (wrong: Throwable&) { return 15; }
            return code == 43 && order == 213 ? 0 : 16;
        }
        testReplacingFinally(): int {
            reset(true);
            code: int = 0;
            try { replacingFinally(); }
            catch (e: Noise&) { code = e.getCode(); }
            catch (wrong: Throwable&) { return 17; }
            return code == 44 && order == 213 ? 0 : 18;
        }
        failingReturn(): int { return testExit(0); }
        failingFallthrough(): int { return testExit(1); }
        failingBreak(): int { return testExit(2); }
        failingContinue(): int { return testExit(3); }
        normalReturn(): int { return testNormal(0); }
        normalFallthrough(): int { return testNormal(1); }
        normalBreak(): int { return testNormal(2); }
        normalContinue(): int { return testNormal(3); }
        noFinallyReturn(): int { return testNoFinally(false); }
        noFinallyThrowingCleanup(): int { return testNoFinally(true); }
    )K", false, optimize);
    REQUIRE(jit);
    for (const auto* name : {"failingReturn", "failingFallthrough", "failingBreak",
                             "failingContinue", "normalReturn", "normalFallthrough",
                             "normalBreak", "normalContinue", "testNested",
                             "noFinallyReturn", "noFinallyThrowingCleanup", "testResult", "testNormalResult",
                             "testThrowFromCatch", "testReplacingFinally"}) {
        INFO(name);
        auto test = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(test);
        check_bounded_exception_probe(test);
    }
}

TEST_CASE("Exception unwinding: nested finally cleans intervening scopes before catch",
          "[gen][exceptions][finally][unwinding][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"K(
        module finally_intervening_scopes;
        order : int = 0;
        swallowed : int = 0;
        scramble : bool = false;

        class Original : public Exception {
            Original() : Exception(41) {}
        }
        class Noise : public Exception {
            Noise() : Exception(82) {}
        }

        struct Guard {
            id : int;
            Guard(value : int) : id(value) {}
            ~Guard() {
                if (id == 2 && scramble) {
                    try { throw Noise(); }
                    catch (ignored : Noise&) { ++swallowed; }
                }
                order = order * 10 + id;
            }
        }

        test(mode : int) : int {
            order = 0;
            swallowed = 0;
            scramble = mode != 0;
            {
                outside : Guard(9);
                try {
                    outer : Guard(1);
                    {
                        middle : Guard! = new Guard(2);
                        try {
                            inner : Guard(3);
                            throw Original();
                        } finally {
                            order = order * 10 + 4;
                        }
                    }
                } catch (wrong : Noise&) {
                    return 4;
                } catch (e : Original&) {
                    if (e.getCode() != 41 || order != 3421) return 1;
                }
                if (order != 3421) return 2;
            }
            return order == 34219 && swallowed == mode ? 0 : 3;
        }
        plain() : int { return test(0); }
        nestedCleanupException() : int { return test(1); }
        failArgument() : int throws(Original) { throw Original(); }
        consume(value : Guard!, number : int) {}
        argumentCleanupException() : int {
            order = 0;
            swallowed = 0;
            scramble = true;
            try {
                try {
                    consume(new Guard(2), failArgument());
                } finally {
                    order = order * 10 + 4;
                }
            } catch (wrong : Noise&) {
                return 5;
            } catch (e : Original&) {
                if (e.getCode() != 41) return 6;
            }
            return order == 24 && swallowed == 1 ? 0 : 7;
        }
    )K", false, optimize);
    REQUIRE(jit);
    INFO("optimize=" << optimize);
    for (const auto* name : {"plain", "nestedCleanupException", "argumentCleanupException"}) {
        INFO(name);
        auto test = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(test);
        check_bounded_exception_probe(test);
    }
}

TEST_CASE("Exception unwinding: finally preserves pending type or propagates replacement",
          "[gen][exceptions][finally][metadata][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"K(
        module finally_pending_exception_metadata;
        cleanups : int = 0;

        class Primary : public Exception {
            Primary() : Exception(41) {}
        }
        class Secondary : public Exception {
            Secondary() : Exception(82) {}
        }
        class Replacement : public Exception {
            Replacement() : Exception(93) {}
        }

        fail(mode : int) throws(Exception) {
            try {
                throw Primary();
            } finally {
                try {
                    throw Secondary();
                } catch (ignored : Secondary&) {
                    ++cleanups;
                }
                if (mode != 0) throw Replacement();
            }
        }
        test(mode : int) : int {
            cleanups = 0;
            code : int = 0;
            try {
                fail(mode);
            } catch (wrong : Secondary&) {
                code = 82;
            } catch (original : Primary&) {
                code = original.getCode();
            } catch (replacement : Replacement&) {
                code = replacement.getCode();
            } catch (other : Exception&) {
                code = -1;
            }
            if (cleanups != 1) return 1;
            return code == (mode == 0 ? 41 : 93) ? 0 : 2;
        }
        original() : int { return test(0); }
        replacement() : int { return test(1); }
        nestedFail() throws(Exception) {
            try {
                try { throw Primary(); }
                finally { ++cleanups; }
            } finally { ++cleanups; }
        }
        nestedFinally() : int {
            cleanups = 0;
            code : int = 0;
            try { nestedFail(); }
            catch (e : Primary&) { code = e.getCode(); }
            catch (e : Exception&) { code = -1; }
            return cleanups == 2 && code == 41 ? 0 : 3;
        }
    )K", false, optimize);
    REQUIRE(jit);
    INFO("optimize=" << optimize);
    for (const auto* name : {"original", "replacement", "nestedFinally"}) {
        INFO(name);
        auto test = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(test);
        check_bounded_exception_probe(test);
    }
}

TEST_CASE("Exception unwinding: constructor finally cleans completed members",
          "[gen][exceptions][finally][constructor-members][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(R"K(
        module finally_failed_constructor_members;
        order : int = 0;
        memberDrops : int = 0;
        wholeDrops : int = 0;
        parameterDrops : int = 0;
        parameterExceptions : int = 0;
        disturbParameter : bool = false;

        class Failure : public Exception {
            Failure() : Exception(923) {}
        }
        class Noise : public Exception {
            Noise() : Exception(82) {}
        }
        struct Parameter {
            ~Parameter() {
                if (disturbParameter) {
                    try { throw Noise(); }
                    catch (ignored : Noise&) { ++parameterExceptions; }
                }
                ++parameterDrops;
            }
        }
        struct Member {
            id : int;
            Member(value : int) : id(value) {}
            ~Member() {
                ++memberDrops;
                order = order * 10 + id;
            }
        }
        struct Holder {
            first : Member;
            second : Member;
            Holder(fail : bool, parameter : Parameter!) : first(1), second(2) {
                try {
                    if (fail) throw Failure();
                } finally {
                    order = order * 10 + 3;
                }
            }
            ~Holder() { ++wholeDrops; }
        }

        failed(mode : int) : int {
            order = 0;
            memberDrops = 0;
            wholeDrops = 0;
            parameterDrops = 0;
            parameterExceptions = 0;
            disturbParameter = mode != 0;
            code : int = 0;
            try {
                value : Holder(true, new Parameter());
            } catch (wrong : Noise&) {
                return 4;
            } catch (e : Failure&) {
                code = e.getCode();
            }
            return code == 923 && order == 321 &&
                memberDrops == 2 && wholeDrops == 0 && parameterDrops == 1 &&
                parameterExceptions == mode ? 0 : 1;
        }
        failedPlain() : int { return failed(0); }
        failedNestedParameterException() : int { return failed(1); }
        success() : int {
            order = 0;
            memberDrops = 0;
            wholeDrops = 0;
            parameterDrops = 0;
            parameterExceptions = 0;
            disturbParameter = false;
            {
                value : Holder(false, new Parameter());
                if (order != 3 || memberDrops != 0 || wholeDrops != 0 ||
                    parameterDrops != 1) return 2;
            }
            return order == 321 && memberDrops == 2 && wholeDrops == 1 &&
                parameterDrops == 1 ? 0 : 3;
        }
    )K", false, optimize);
    REQUIRE(jit);
    INFO("optimize=" << optimize);
    for (const auto* name : {"failedPlain", "failedNestedParameterException", "success"}) {
        INFO(name);
        auto test = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(test);
        check_bounded_exception_probe(test);
    }
}

TEST_CASE("Exception unwinding: a throwing destructor does not skip the remaining argument copies",
          "[gen][exceptions][unwinding][copy-arguments][destructor-throw][regression]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"K(
        module throwing_cleanup_unwind;
        order : int = 0;
        copyDrops : int = 0;
        failCleanup : bool = false;
        class Cleanup : public Exception {
        public:
            Cleanup() : Exception(82) {}
        }
        struct Part {
            id : int;
            Part() : id(0) {}
            Part(value : int) : id(value) {}
            Part(other : const Part&) : id(other.id + 10) {
                if (other.id == 3) throw Exception(931);
            }
            ~Part() {
                if (id > 10) {
                    ++copyDrops;
                    order = order * 100 + id;
                    if (id == 12 && failCleanup) throw Cleanup();
                }
            }
        }
        consume3(a : Part, b : Part, c : Part) {}
        struct Stem { root : Part; }
        struct Holder : Stem { m1 : Part; m2 : Part; }
        struct ArrayHolder : Stem { items : Part[3]; }
        propagate() {
            x1 : Part(1); x2 : Part(2); x3 : Part(3);
            consume3(x1, x2, x3);
        }
        propagated(fail : bool) : int {
            order = 0; copyDrops = 0; failCleanup = fail;
            code : int = 0;
            try { propagate(); }
            catch (e : Throwable&) { code = e.getCode(); }
            return code == (fail ? 82 : 931) && order == 1211 && copyDrops == 2 ? 0 : 1;
        }
        local(fail : bool) : int {
            order = 0; copyDrops = 0; failCleanup = fail;
            code : int = 0;
            {
                x1 : Part(1); x2 : Part(2); x3 : Part(3);
                try { consume3(x1, x2, x3); }
                catch (e : Throwable&) { code = e.getCode(); }
            }
            return code == (fail ? 82 : 931) && order == 1211 && copyDrops == 2 ? 0 : 1;
        }
        propagatedPlain() : int { return propagated(false); }
        propagatedFault() : int { return propagated(true); }
        localPlain() : int { return local(false); }
        localFault() : int { return local(true); }
        copyFields(fail : bool, useArray : bool) : int {
            order = 0; copyDrops = 0; failCleanup = fail;
            valid : bool = true;
            {
                h : Holder;
                a : ArrayHolder;
                h.root.id = 1; h.m1.id = 2; h.m2.id = 3;
                a.root.id = 1; a.items[0].id = 2; a.items[1].id = 3; a.items[2].id = 4;
                code : int = 0;
                replacement : bool = false;
                try {
                    if (useArray) { c : ArrayHolder = a; }
                    else { c : Holder = h; }
                }
                catch (e : Cleanup&) { code = e.getCode(); replacement = true; }
                catch (e : Throwable&) { code = e.getCode(); }
                valid = code == (fail ? 82 : 931) && replacement == fail
                    && order == 1211 && copyDrops == 2;
            }
            return valid ? 0 : 1;
        }
        memberwisePlain() : int { return copyFields(false, false); }
        memberwiseFault() : int { return copyFields(true, false); }
        arrayMemberPlain() : int { return copyFields(false, true); }
        arrayMemberFault() : int { return copyFields(true, true); }
    )K", false, optimize);
    REQUIRE(jit);
    INFO("optimize=" << optimize);
    for (const auto* name : {"propagatedPlain", "propagatedFault", "localPlain", "localFault",
                             "memberwisePlain", "memberwiseFault", "arrayMemberPlain",
                             "arrayMemberFault"}) {
        INFO(name);
        auto probe = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(probe);
        check_bounded_exception_probe(probe);
    }
}

TEST_CASE("Exception unwinding: a throwing temporary destructor still destroys earlier temporaries",
          "[gen][exceptions][unwinding][temporaries][destructor-throw][regression]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"K(
        module temporary_destructor_throw;
        order : int = 0;
        armed : bool = false;
        class ProbeError : public Exception {
        public:
            ProbeError(code : int) : Exception(code) {}
        }
        struct Tracked {
            id : int;
            Tracked(v : int) : id(v) {}
            ~Tracked() { order = order * 10 + id; }
        }
        struct Boom {
            code : int;
            Boom(c : int) : code(c) {}
            ~Boom() {
                order = order * 10 + 9;
                if (armed) { armed = false; throw ProbeError(code); }
            }
        }
        makeTracked(v : int) : Tracked { return Tracked(v); }
        makeBoom(c : int) : Boom { return Boom(c); }
        triple(a : const Tracked&, b : const Tracked&, c : const Boom&) { armed = true; }
        propagate() { guard : Tracked(7); triple(makeTracked(1), Tracked(2), makeBoom(5)); }
        local() : int {
            order = 0; armed = false;
            code : int = 0;
            try { triple(makeTracked(1), Tracked(2), makeBoom(5)); }
            catch (e : ProbeError&) { code = e.getCode(); }
            return code == 5 && order == 921 && !armed ? 0 : 1;
        }
        propagated() : int {
            order = 0; armed = false;
            code : int = 0;
            try { propagate(); }
            catch (e : ProbeError&) { code = e.getCode(); }
            return code == 5 && order == 9217 && !armed ? 0 : 1;
        }
    )K", false, optimize);
    REQUIRE(jit);
    for (const auto* name : {"local", "propagated"}) {
        INFO(name);
        auto probe = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(probe);
        check_bounded_exception_probe(probe);
    }
}

TEST_CASE("Exception unwinding: a throwing array temporary element still destroys its remaining prefix",
          "[gen][exceptions][unwinding][temporaries][array][destructor-throw][regression]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit(R"K(
        module array_temporary_destructor_throw;
        order : int = 0;
        armed : bool = false;
        class ProbeError : public Exception {
        public:
            ProbeError(code : int) : Exception(code) {}
        }
        struct Tracked {
            n : int;
            Tracked(v : int) : n(v) {}
            ~Tracked() {
                order = order * 10 + n;
                if (armed && n == 2) { armed = false; throw ProbeError(5); }
            }
        }
        consume(a : Tracked[3]&) { armed = true; }
        consumeBoth(first : const Tracked&, a : Tracked[3]&) { armed = true; }
        lone() : int {
            order = 0; armed = false;
            code : int = 0;
            try { consume(Tracked[]{Tracked(1), Tracked(2), Tracked(3)}); }
            catch (e : ProbeError&) { code = e.getCode(); }
            return code == 5 && order == 321 && !armed ? 0 : 1;
        }
        withEarlier() : int {
            order = 0; armed = false;
            code : int = 0;
            try { consumeBoth(Tracked(9), Tracked[]{Tracked(1), Tracked(2), Tracked(3)}); }
            catch (e : ProbeError&) { code = e.getCode(); }
            return code == 5 && order == 3219 && !armed ? 0 : 1;
        }
    )K", false, optimize);
    REQUIRE(jit);
    for (const auto* name : {"lone", "withEarlier"}) {
        INFO(name);
        auto probe = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(probe);
        check_bounded_exception_probe(probe);
    }
}

TEST_CASE("Exception unwinding: sized array elements destroyed on throw",
          "[gen][exceptions][unwinding][array]") {
    auto res = build_and_exec(R"(
        module gen_exceptions_88;

        dtor_count : int = 0;

        class Err : public Exception {
        public:
            Err() : Exception(1) {}
        }

        struct Widget {
            _v : int;
            Widget(v: int) : _v(v) { }
            ~Widget() { ++dtor_count; }
        }

        thrower() {
            throw Err();
        }

        test_array_unwind() : int {
            arr : Widget(42)[3];
            thrower();
            return 0;
        }

        main() : int {
            try {
                test_array_unwind();
            } catch (e : Exception&) { }
            return dtor_count;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 3);
}

TEST_CASE("Exception unwinding: early return in block with destructible vars",
          "[gen][exceptions][unwinding][early-return]") {
    // When a function returns early from a block containing destructible variables,
    // the cleanup lpad must still be emitted correctly (no duplicate terminator).
    auto res = build_and_exec(R"(
        module gen_exceptions_89;

        dtor_count : int = 0;

        class Err : public Exception {
        public:
            Err() : Exception(1) {}
        }

        struct Tracked {
            _v : int;
            Tracked() : _v(0) {}
            ~Tracked() { ++dtor_count; }
        }

        early_return(flag : int) : int {
            t : Tracked;
            if (flag == 1) {
                return 10;
            }
            return 20;
        }

        main() : int {
            r1 : int = early_return(1);
            r2 : int = early_return(0);
            // Both paths should call destructor once each
            return dtor_count;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    // Destructor called twice (once per call)
    REQUIRE(res.exit_code == 2);
}

// =============================================================================
// Regression: exceptions escaping a virtual call
//
// emit_virtual_dispatch_call() used to emit a plain `call` for the indirect
// vtable dispatch, so the call site was absent from the enclosing function's
// LSDA call-site table. An exception thrown by the overriding implementation
// therefore bypassed every enclosing `try` and terminated the process instead
// of being caught. Only calls through *imported* aggregates went through
// create_call_or_invoke and were unaffected, which is why the bug stayed
// hidden for locally-defined interfaces and classes.
// =============================================================================

TEST_CASE("Exception: throw through a virtual call on a local interface is catchable",
          "[gen][exceptions][virtual]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_90;

        interface Task {
            perform() : int;
        }

        class Failing : public Task {
        public:
            override perform() : int throws(Exception) {
                throw Exception(7);
            }
        }

        run_task(t: Task*) : int {
            try {
                return t->perform();
            } catch (e : Exception&) {
                return e.getCode();
            }
        }

        test() : int {
            f : Failing! = new Failing();
            return run_task(f);
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 7);
}

TEST_CASE("Exception: throw through a virtual call on a local class is catchable",
          "[gen][exceptions][virtual]") {
    auto jit = gen_jit(R"(
        module gen_exceptions_91;

        class Base {
        public:
            Base() {}
            perform() : int { return 1; }
        }
        class Derived : public Base {
        public:
            Derived() {}
            override perform() : int throws(Exception) {
                throw Exception(9);
            }
        }

        run_task(b: Base*) : int {
            try {
                return b->perform();
            } catch (e : Exception&) {
                return e.getCode();
            }
        }

        test() : int {
            d : Derived! = new Derived();
            return run_task(d);
        }
    )");
    REQUIRE(jit != nullptr);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 9);
}

TEST_CASE("Exception: virtual call unwinding runs destructors of live locals",
          "[gen][exceptions][virtual][unwinding]") {
    // The unwind edge added to the virtual call must reach the cleanup landing
    // pad, so destructible locals alive at the call site are destroyed exactly
    // once while the exception propagates.
    auto res = build_and_exec(R"(
        module gen_exceptions_92;

        dtor_count : int = 0;

        struct Tracked {
            _v : int;
            Tracked() : _v(0) {}
            ~Tracked() { ++dtor_count; }
        }

        interface Task {
            perform() : int;
        }

        class Failing : public Task {
        public:
            override perform() : int throws(Exception) {
                throw Exception(3);
            }
        }

        run_task(t: Task*) : int {
            guard : Tracked;
            return t->perform();
        }

        main() : int {
            f : Failing! = new Failing();
            try {
                run_task(f);
                return 100;
            } catch (e : Exception&) {
                return dtor_count + e.getCode();
            }
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 4);
}

TEST_CASE("exceptions: a landing pad reached before an owner declaration must not free it",
          "[gen][exceptions][owner][unwinding]") {
    // Regression: local owner slots were only null-initialised at their
    // declaration point. A cleanup landing pad reached *before* that point
    // still walked the whole scope, so it read the uninitialised alloca —
    // typically stale stack data such as a live `this` pointer — and freed it,
    // corrupting unrelated memory. The slot must be neutral from function
    // entry, so unwinding before the declaration frees nothing.
    auto res = build_and_exec(R"(
        module gen_exceptions_93;

        freed : int = 0;

        struct Payload {
            _v : int;
            Payload() : _v(0) {}
            ~Payload() { ++freed; }
        }

        class Holder {
            _tag : int;
        public:
            Holder() : _tag(42) {}
            const tag() : int { return _tag; }

            // The throw happens before `p` exists; unwinding must not treat the
            // still-uninitialised owner slot as a live allocation.
            work(fail: bool) : int throws(Exception) {
                if (fail) {
                    throw Exception(7);
                }
                p : Payload! = new Payload();
                delete p;
                return 1;
            }
        }

        main() : int {
            h : Holder! = new Holder();
            code : int = 0;
            try {
                h->work(true);
            } catch (e : Exception&) {
                code = e.getCode();
            }
            // The holder must still be intact and destroyable.
            if (h->tag() != 42) {
                return 90;
            }
            delete h;
            return code + freed;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 7);
}

TEST_CASE("exceptions: a throwing owned-array initializer must not free the uninitialised owner",
          "[gen][exceptions][owner][unwinding]") {
    auto res = build_and_exec(R"(
        module gen_exceptions_94;

        make(fail: bool) : byte[]! throws(Exception) {
            if (fail) {
                throw Exception(5);
            }
            return new byte[4u];
        }

        main() : int {
            code : int = 0;
            try {
                data : byte[]! = make(true);
                return 90;
            } catch (e : Exception&) {
                code = e.getCode();
            }
            return code;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 5);
}

TEST_CASE("exceptions: a conditional throw's temporaries are not destroyed on the other path",
          "[gen][exceptions][temporaries][destructor][regression]") {
    // Regression: the thrown prvalue and the temporaries of its operand were registered as
    // expression temporaries, but a throw never reaches the full-expression boundary. They stayed
    // pending and were destroyed at the next statement boundary, i.e. on the path where the throw
    // did not execute and the temporaries were never constructed (uninitialised stack slots).
    auto res = build_and_exec(R"(
        module gen_exceptions_conditional_throw_temporaries;

        errDrops : int = 0;
        markerDrops : int = 0;

        struct Marker {
            _id : int;
            Marker(id : int) : _id(id) {}
            ~Marker() { ++markerDrops; }
            const id() : int { return _id; }
        }

        class Err : public Exception {
        public:
            Err(m : const Marker&) : Exception(m.id()) {}
            ~Err() { ++errDrops; }
        }

        check(fail : bool) : int throws(Exception) {
            if (fail) {
                throw Err(Marker(7));
            }
            after : int = 1;
            return after;
        }

        main() : int {
            plain : int = 0;
            try { plain = check(false); }
            catch (e : Exception&) { return 4; }
            if (plain != 1) return 5;
            // The throw was not executed: nothing was constructed, nothing may be destroyed.
            if (markerDrops != 0) return 10;
            if (errDrops != 0) return 11;

            code : int = 0;
            dropsInCatch : int = -1;
            try {
                check(true);
            } catch (e : Exception&) {
                code = e.getCode();
                // The thrown object owns its value until the catch ends: it must not be destroyed yet.
                dropsInCatch = errDrops;
            }
            if (code != 7) return 20;
            if (dropsInCatch != 0) return 21;
            // The operand temporary is destroyed exactly once, at the throw.
            if (markerDrops != 1) return 30;
            return 0;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 0);
}

TEST_CASE("exceptions: a throwing operand destructor destroys the thrown value exactly once",
          "[gen][exceptions][temporaries][destructor][regression]") {
    // The operand temporary is destroyed before the exception object is allocated. If that
    // destructor throws, the not-yet-thrown value must be destroyed by the unwinding (once) and
    // the secondary exception must be the one observed.
    auto res = build_and_exec(R"(
        module gen_exceptions_throwing_operand_destructor;

        errDrops : int = 0;
        markerDrops : int = 0;

        struct Marker {
            _id : int;
            Marker(id : int) : _id(id) {}
            ~Marker() {
                ++markerDrops;
                if (_id == 8) throw FatalError(99);
            }
            const id() : int { return _id; }
        }

        class Err : public Exception {
        public:
            Err(m : const Marker&) : Exception(m.id()) {}
            ~Err() { ++errDrops; }
        }

        check(id : int) : int throws(Exception) {
            throw Err(Marker(id));
        }

        main() : int {
            code : int = 0;
            try {
                check(8);
            } catch (e : FatalError&) {
                code = e.getCode();
            } catch (e : Exception&) {
                code = -1;
            }
            if (code != 99) return 10;
            if (markerDrops != 1) return 20;
            if (errDrops != 1) return 30;
            return 0;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 0);
}

namespace {

const char* const generated_copy_leaf = R"K(
    class MyErr : public Exception { public: MyErr(code: int) : Exception(code) {} }
    struct Leaf {
        n : int;
        Leaf() { n = 1; }
        Leaf(other: const Leaf&) throws(MyErr) { if (other.n == 7) { throw MyErr(1); } n = other.n; }
        ~Leaf() {}
    }
)K";

void require_uncaught_generated_copy(const std::string& module_name, const std::string& body) {
    const std::string src = "module " + module_name + ";\n" + generated_copy_leaf + body;
    REQUIRE_THROWS_MATCHES(gen_jit_throws(src), k::log::compiler_error,
        Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
            return error.get_diagnostic().code
                == static_cast<unsigned int>(k::diag::exception_diag::ERR_UNCAUGHT_EXCEPTION);
        }, "reports the uncaught exception of the generated copy"));
}

} // namespace

TEST_CASE("Exception contract: generated copy constructors expose the copied leaf throws clause",
          "[gen][exceptions][contract][constructor][copy]") {
    SECTION("copy of a holder") {
        require_uncaught_generated_copy("gen_exceptions_gcopy_1", R"K(
            struct Outer { l : Leaf; Outer() {} }
            run() : int { a : Outer; ro : const Outer& = a; b : Outer = ro; return b.l.n; }
        )K");
    }
    SECTION("generated copy assignment") {
        require_uncaught_generated_copy("gen_exceptions_gcopy_2", R"K(
            struct Outer { l : Leaf; Outer() {} }
            run() : int { a : Outer; b : Outer; b = a; return b.l.n; }
        )K");
    }
    SECTION("nested holders and array members, leaf first") {
        require_uncaught_generated_copy("gen_exceptions_gcopy_3", R"K(
            struct Mid { items : Leaf[2]; Mid() {} }
            struct Outer { m : Mid; Outer() {} }
            run() : int { a : Outer; b : Outer = a; return 0; }
        )K");
    }
    SECTION("base class sub-object") {
        require_uncaught_generated_copy("gen_exceptions_gcopy_4", R"K(
            struct Derived : Leaf { Derived() {} }
            run() : int { a : Derived; b : Derived = a; return 0; }
        )K");
    }
    SECTION("by-value argument") {
        require_uncaught_generated_copy("gen_exceptions_gcopy_6", R"K(
            struct Outer { l : Leaf; Outer() {} }
            consume(value: Outer) {}
            run() : int { a : Outer; consume(a); return 0; }
        )K");
    }
    SECTION("temporary construction") {
        require_uncaught_generated_copy("gen_exceptions_gcopy_7", R"K(
            struct Outer { l : Leaf; Outer() {} }
            consume(value: const Outer&) {}
            run() : int { a : Outer; consume(Outer(a)); return 0; }
        )K");
    }
    SECTION("heap construction") {
        require_uncaught_generated_copy("gen_exceptions_gcopy_8", R"K(
            struct Outer { l : Leaf; Outer() {} }
            run() : int { a : Outer; b : Outer! = new Outer(a); return 0; }
        )K");
    }
    SECTION("non-elided named return") {
        require_uncaught_generated_copy("gen_exceptions_gcopy_9", R"K(
            struct Outer { l : Leaf; Outer() {} }
            source: Outer;
            run() : Outer { return source; }
        )K");
    }
}

TEST_CASE("Exception contract: generated copy constructors propagate through handlers and clauses",
          "[gen][exceptions][contract][constructor][copy]") {
    const std::string module_prefix = "module gen_exceptions_gcopy_ok;\n";
    const std::string holders = R"K(
        struct Outer { l : Leaf; Outer() {} }
    )K";
    SECTION("caught copy unwinds to the handler at runtime") {
        auto res = build_and_exec(module_prefix + generated_copy_leaf + holders + R"K(
            main() : int {
                a : Outer; a.l.n = 7;
                ro : const Outer& = a;
                try { b : Outer = ro; return 1; } catch (e : MyErr&) { return 99; }
            }
        )K");
        REQUIRE(res.exit_code == 99);
    }
    SECTION("covering throws clause on copy and assignment") {
        auto res = build_and_exec(module_prefix + generated_copy_leaf + holders + R"K(
            copies() : int throws(MyErr) {
                a : Outer; b : Outer = a; c : Outer; c = b;
                return c.l.n;
            }
            main() : int { try { return copies(); } catch (e : MyErr&) { return 99; } }
        )K");
        REQUIRE(res.exit_code == 1);
    }
    SECTION("the generated copy follows the const leaf copy and its throws clause") {
        // The implicit struct copy takes a const source whenever every leaf can
        // copy from one, so the throwing const leaf copy is the selected callee
        // even though a non-throwing mutable overload is declared first.
        auto res = build_and_exec(module_prefix + R"K(
            class MyErr : public Exception { public: MyErr(code: int) : Exception(code) {} }
            struct Mixed {
                n : int;
                Mixed() { n = 1; }
                Mixed(other: Mixed&) { n = other.n + 1; }
                Mixed(other: const Mixed&) throws(MyErr) { throw MyErr(1); }
                ~Mixed() {}
            }
            struct Outer { l : Mixed; Outer() {} }
            main() : int {
                a : Outer;
                try { b : Outer = a; return b.l.n; } catch (e : MyErr&) { return 99; }
            }
        )K");
        REQUIRE(res.exit_code == 99);
    }
    SECTION("a template instance and a nested aggregate follow the selected const leaf copy") {
        auto res = build_and_exec(module_prefix + R"K(
            class MyErr : public Exception { public: MyErr(code: int) : Exception(code) {} }
            struct Mixed {
                n : int;
                Mixed() { n = 1; }
                Mixed(other: Mixed&) { n = other.n + 1; }
                Mixed(other: const Mixed&) throws(MyErr) { throw MyErr(1); }
                ~Mixed() {}
            }
            template<typename T> struct Tpl { l : Mixed; v : T; Tpl() {} }
            struct Holder { t : Tpl<int>; Holder() {} }
            main() : int {
                a : Holder;
                try { b : Holder = a; return b.t.l.n; } catch (e : MyErr&) { return 99; }
            }
        )K");
        REQUIRE(res.exit_code == 99);
    }
}

TEST_CASE("Exception contract: explicit defaulted copy keeps its declared throws clause",
          "[gen][exceptions][contract][constructor][copy]") {
    const std::string prefix = std::string("module gen_exceptions_gcopy_def;\n") + generated_copy_leaf;
    REQUIRE_NOTHROW(gen_jit_throws(prefix + R"K(
        struct Outer { l : Leaf; Outer() {} Outer(other: const Outer&) throws(MyErr) -> default; }
        run() : int throws(MyErr) { a : Outer; b : Outer = a; return b.l.n; }
    )K"));
    REQUIRE_THROWS_MATCHES(gen_jit_throws(prefix + R"K(
        class OtherErr : public Exception { public: OtherErr(code: int) : Exception(code) {} }
        struct Outer { l : Leaf; Outer() {} Outer(other: const Outer&) throws(OtherErr) -> default; }
    )K"), k::log::compiler_error,
        Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
            return error.get_diagnostic().code
                == static_cast<unsigned int>(k::diag::exception_diag::ERR_UNCAUGHT_EXCEPTION);
        }, "rejects an under-declared defaulted copy clause"));
    REQUIRE_THROWS_MATCHES(gen_jit_throws(prefix + R"K(
        struct Outer { l : Leaf; Outer() {} Outer(other: const Outer&) throws() -> default; }
    )K"), k::log::compiler_error,
        Catch::Matchers::Predicate<k::log::compiler_error>([](const auto& error) {
            return error.get_diagnostic().code
                == static_cast<unsigned int>(k::diag::exception_diag::ERR_UNCAUGHT_EXCEPTION);
        }, "rejects an explicitly empty defaulted copy clause"));
}

TEST_CASE("Exception contract: unused generated assignment follows its emitted copy overload",
          "[gen][exceptions][contract][constructor][copy]") {
    auto comp = compile_model_with_stdlib(std::string("module gen_exceptions_gcopy_overloads;\n")
        + generated_copy_leaf + R"K(
        class OtherErr : public Exception {}
        struct Outer {
            l: Leaf;
            Outer() {}
            Outer(other: Outer&) throws(MyErr) -> default;
            Outer(other: const Outer&) throws(MyErr, OtherErr) -> default;
        }
    )K");
    auto outer = find_aggregate(comp, "Outer");
    REQUIRE(outer);
    auto copies = outer->constructors();
    std::erase_if(copies, [](const auto& ctor) { return !ctor->is_copy_constructor(); });
    REQUIRE(copies.size() == 2);
    CHECK(copies.front()->get_throws_spec().size() == 1);
    CHECK(copies.back()->get_throws_spec().size() == 2);
    auto assignments = outer->get_functions("__operator_aS_");
    REQUIRE(assignments.size() == 1);
    // The generated assignment copies from a const source, so it follows the
    // const-source copy overload, not the first declared one.
    const auto& contract = assignments.front()->get_throws_spec();
    REQUIRE(contract.size() == 2);
    CHECK(k::model::type::are_equal(k::model::type::canonical(contract.front()),
          find_aggregate(comp, "MyErr")->get_struct_type()));
    CHECK(k::model::type::are_equal(k::model::type::canonical(contract.back()),
          find_aggregate(comp, "OtherErr")->get_struct_type()));
}

TEST_CASE("Exception contract: unused generated copy exposes the selected const leaf throws",
          "[gen][exceptions][contract][constructor][copy][ranked-copy]") {
    auto comp = compile_model_with_stdlib(R"K(
        module gen_exceptions_gcopy_selected;
        class MyErr : public Exception { public: MyErr(code: int) : Exception(code) {} }
        struct Mixed {
            n : int;
            Mixed() { n = 1; }
            Mixed(other: Mixed&) { n = other.n; }
            Mixed(other: const Mixed&) throws(MyErr) { throw MyErr(1); }
            ~Mixed() {}
        }
        struct Outer { l : Mixed; Outer() {} }
    )K");
    auto outer = find_aggregate(comp, "Outer");
    REQUIRE(outer);
    auto copies = outer->constructors();
    std::erase_if(copies, [](const auto& ctor) { return !ctor->is_copy_constructor(); });
    REQUIRE(copies.size() == 1);
    REQUIRE(copies.front()->get_throws_spec().size() == 1);
    CHECK(k::model::type::are_equal(k::model::type::canonical(copies.front()->get_throws_spec().front()),
          find_aggregate(comp, "MyErr")->get_struct_type()));
    auto assignments = outer->get_functions("__operator_aS_");
    REQUIRE(assignments.size() == 1);
    CHECK(assignments.front()->get_throws_spec().size() == 1);
}

TEST_CASE("Exception unwinding: unmatched catch with owner cleanup crosses function boundaries",
          "[gen][exceptions][unwinding][unmatched-cross-function]") {
    // A direct throw inside a try whose only catch does not match, in a callee holding
    // an owner and a destructible local, must unwind to a caller's matching catch.
    // The matched variant is the control. Both run repeatedly to expose intermittent faults.
    auto res = build_and_exec(R"(
        module gen_exceptions_unmatched_cross;

        drops : int = 0;

        class ErrA : public Exception { public: ErrA() : Exception(1) {} }
        class ErrB : public Exception { public: ErrB() : Exception(2) {} }

        class Box {
        public:
            Box() {}
            ~Box() { drops = drops + 1; }
        }

        struct Marker {
            Marker() {}
            ~Marker() { drops = drops + 1; }
        }

        unmatched(): Box! throws(ErrB) {
            box: Box! = new Box();
            marker: Marker;
            try {
                throw ErrB();
            } catch (e: ErrA&) {
                return null;
            }
            return box;
        }

        matched(): Box! throws(ErrB) {
            box: Box! = new Box();
            marker: Marker;
            try {
                throw ErrA();
            } catch (e: ErrA&) {
                throw ErrB();
            }
            return box;
        }

        main() : int {
            caughtUnmatched: int = 0;
            caughtMatched: int = 0;
            i: int = 0;
            while (i < 2000) {
                try { unmatched(); } catch (e: ErrB&) { caughtUnmatched = caughtUnmatched + 1; }
                try { matched(); } catch (e: ErrB&) { caughtMatched = caughtMatched + 1; }
                i = i + 1;
            }
            if (caughtUnmatched != 2000) return 1;
            if (caughtMatched != 2000) return 2;
            if (drops != 8000) return 3;
            return 42;
        }
    )");
    if (!res.out.empty()) INFO("stdout: " << res.out);
    if (!res.err.empty()) INFO("stderr: " << res.err);
    REQUIRE(res.exit_code == 42);
}

namespace {

// Part owns no resource, so a repeated destruction only skews the counters.
// Each scenario leaves the scope of both operands before returning.
constexpr const char* memberwise_assignment_source = R"K(
    module memberwise_assignment_lifetime;
    live : int = 0;
    drops : int = 0;
    dropSum : int = 0;
    attempts : int = 0;
    failId : int = 0;
    failDropId : int = -1;
    code : int = 0;
    liveAfterAssign : int = 0;
    dropsAtFirstCopy : int = 0;
    copied : int = 0;
    order : long = 0;
    struct Part {
        id : int;
        Part() : id(0) { ++live; }
        Part(other : const Part&) : id(other.id) {
            if (attempts == 0) dropsAtFirstCopy = drops;
            ++attempts;
            if (other.id == failId) throw Exception(931);
            ++live;
        }
        ~Part() {
            --live;
            ++drops;
            dropSum = dropSum + id;
            order = order * 10 + id;
            if (id == failDropId) throw Exception(932);
        }
    }
    struct Stem { root : Part; }
    struct Holder : Stem { a : Part; b : Part; c : Part; }
    struct Box { held : Holder; }

    stamp(h : Holder&, first : int) {
        h.root.id = first;
        h.a.id = first + 1;
        h.b.id = first + 2;
        h.c.id = first + 3;
    }
    observe(h : const Holder&) {
        liveAfterAssign = live;
        copied = h.root.id * 1000 + h.a.id * 100 + h.b.id * 10 + h.c.id;
    }
    reset(fail : int) {
        live = 0; drops = 0; dropSum = 0; attempts = 0; failId = fail; failDropId = -1;
        code = 0; liveAfterAssign = 0; dropsAtFirstCopy = -1; copied = 0; order = 0;
    }

    localCase() {
        source : Holder;
        target : Holder;
        stamp(source, 1);
        stamp(target, 5);
        try { target = source; }
        catch (e : Throwable&) { code = e.getCode(); failDropId = -1; }
        if (code == 0) observe(target);
    }
    fieldCase() {
        source : Holder;
        target : Box;
        stamp(source, 1);
        stamp(target.held, 5);
        try { target.held = source; }
        catch (e : Throwable&) { code = e.getCode(); failDropId = -1; }
        if (code == 0) observe(target.held);
    }
    arrayCase() {
        source : Holder;
        target : Holder[1];
        stamp(source, 1);
        stamp(target[0], 5);
        try { target[0] = source; }
        catch (e : Throwable&) { code = e.getCode(); failDropId = -1; }
        if (code == 0) observe(target[0]);
    }
    referenceCase() {
        source : Holder;
        target : Holder;
        view : Holder& = target;
        stamp(source, 1);
        stamp(target, 5);
        try { view = source; }
        catch (e : Throwable&) { code = e.getCode(); failDropId = -1; }
        if (code == 0) observe(target);
    }
    ownerCase() {
        source : Holder;
        target : Holder! = new Holder();
        stamp(source, 1);
        stamp(*target, 5);
        try { *target = source; }
        catch (e : Throwable&) { code = e.getCode(); failDropId = -1; }
        if (code == 0) observe(*target);
    }
    selfCase() {
        target : Holder;
        stamp(target, 1);
        view : Holder& = target;
        target = view;
        observe(target);
    }

    runLocal(fail : int) { reset(fail); localCase(); }
    runField(fail : int) { reset(fail); fieldCase(); }
    runArray(fail : int) { reset(fail); arrayCase(); }
    runReference(fail : int) { reset(fail); referenceCase(); }
    runOwner(fail : int) { reset(fail); ownerCase(); }
    runSelf() { reset(-1); selfCase(); }
    runLocalDropFailure() { reset(-1); failDropId = 7; localCase(); }
    runFieldDropFailure() { reset(-1); failDropId = 7; fieldCase(); }
    runArrayDropFailure() { reset(-1); failDropId = 7; arrayCase(); }
    runReferenceDropFailure() { reset(-1); failDropId = 7; referenceCase(); }
    runOwnerDropFailure() { reset(-1); failDropId = 7; ownerCase(); }

    getLive() : int { return live; }
    getDrops() : int { return drops; }
    getDropSum() : int { return dropSum; }
    getAttempts() : int { return attempts; }
    getCode() : int { return code; }
    getLiveAfterAssign() : int { return liveAfterAssign; }
    getDropsAtFirstCopy() : int { return dropsAtFirstCopy; }
    getCopied() : int { return copied; }
    getOrder() : long { return order; }
)K";

} // namespace

TEST_CASE("Generated memberwise assignment destroys the old target before copying",
          "[gen][exceptions][assign][lifecycle][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(memberwise_assignment_source, false, optimize);
    REQUIRE(jit);
    auto get = [&](const char* name) {
        auto getter = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(getter);
        return getter();
    };
    for (const auto* name : {"runLocal", "runField", "runArray", "runReference", "runOwner"}) {
        INFO("optimize=" << optimize << " scenario=" << name);
        auto run = jit->lookup_symbol<void (*)(int)>(name);
        REQUIRE(run);
        REQUIRE_NOTHROW(run(-1));
        CHECK(get("getCode") == 0);
        CHECK(get("getAttempts") == 4);
        CHECK(get("getDropsAtFirstCopy") == 4);
        CHECK(get("getLiveAfterAssign") == 8);
        CHECK(get("getCopied") == 1234);
        CHECK(get("getDrops") == 12);
        CHECK(get("getLive") == 0);
        auto order = jit->lookup_symbol<int64_t (*)()>("getOrder");
        REQUIRE(order);
        // Old target, then the replaced target, then the source; members in reverse order.
        CHECK(order() == int64_t{876543214321});
    }
    auto self = jit->lookup_symbol<void (*)()>("runSelf");
    REQUIRE(self);
    REQUIRE_NOTHROW(self());
    CHECK(get("getAttempts") == 0);
    CHECK(get("getCopied") == 1234);
    CHECK(get("getDrops") == 4);
    CHECK(get("getDropSum") == 10);
    CHECK(get("getLive") == 0);
}

TEST_CASE("Failed generated memberwise assignment destroys every part exactly once",
          "[.known-bug][gen][exceptions][assign][lifecycle][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(memberwise_assignment_source, false, optimize);
    REQUIRE(jit);
    auto get = [&](const char* name) {
        auto getter = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(getter);
        return getter();
    };
    for (const auto* name : {"runLocal", "runField", "runArray", "runReference", "runOwner"}) {
        auto run = jit->lookup_symbol<void (*)(int)>(name);
        REQUIRE(run);
        for (int fail = 1; fail <= 4; ++fail) {
            INFO("optimize=" << optimize << " scenario=" << name << " failId=" << fail);
            REQUIRE_NOTHROW(run(fail));
            CHECK(get("getCode") == 931);
            CHECK(get("getAttempts") == fail);
            // Eight original objects and the successfully copied prefix.
            CHECK(get("getDrops") == 8 + fail - 1);
            CHECK(get("getDropSum") == 36 + fail * (fail - 1) / 2);
            CHECK(get("getLive") == 0);
        }
    }
}

TEST_CASE("Throwing destination destruction does not repeat generated assignment cleanup",
          "[.known-bug][gen][exceptions][assign][lifecycle][regression]") {
    const bool optimize = GENERATE(false, true);
    auto jit = gen_jit(memberwise_assignment_source, false, optimize);
    REQUIRE(jit);
    auto get = [&](const char* name) {
        auto getter = jit->lookup_symbol<int (*)()>(name);
        REQUIRE(getter);
        return getter();
    };
    for (const auto* name : {"runLocalDropFailure", "runFieldDropFailure", "runArrayDropFailure",
                             "runReferenceDropFailure", "runOwnerDropFailure"}) {
        INFO("optimize=" << optimize << " scenario=" << name);
        auto run = jit->lookup_symbol<void (*)()>(name);
        REQUIRE(run);
        REQUIRE_NOTHROW(run());
        CHECK(get("getCode") == 932);
        CHECK(get("getAttempts") == 0);
        CHECK(get("getDrops") == 8);
        CHECK(get("getDropSum") == 36);
        CHECK(get("getLive") == 0);
    }
}
