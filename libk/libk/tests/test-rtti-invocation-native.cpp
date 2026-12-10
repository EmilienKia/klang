/*
 * Production private planner/frame regressions, independent of public C policy.
 * Copyright 2026 Emilien Kia
 * SPDX-License-Identifier: Apache-2.0
 */
#include <catch2/catch_all.hpp>
#include "rtti_invocation.h"
#include "runtime_ffi_internal.h"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
struct Text {
    std::vector<uint32_t> data;
    explicit Text(const std::string& text) : data(text.size() + 2) {
        data[0] = static_cast<uint32_t>(text.size() + 1);
        for (size_t i = 0; i < text.size(); ++i) data[i + 1] = (unsigned char)text[i];
    }
    const KInvocationText* get() const {
        return reinterpret_cast<const KInvocationText*>(data.data());
    }
};
struct Pointers {
    uint32_t count = 0, padding = 0;
    const void* values[8]{};
    const KInvocationPointers* get() const {
        return reinterpret_cast<const KInvocationPointers*>(this);
    }
};
struct Recipe {
    Text target{"x86_64-pc-linux-gnu"};
    Text layout{"e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128"};
    Text attributes{""};
    KInvocationNativeValue result{}, argument{};
    Pointers arguments;
    KInvocationNativeSignature signature{};
    Recipe(unsigned bits = 32) {
        result.kind = 1;
        result.bits = bits;
        result.size = (bits + 7) / 8;
        result.alignment = result.size;
        result.logical = -3;
        result.attributes = attributes.get();
        argument = result;
        argument.logical = 0;
        arguments.count = 1;
        arguments.values[0] = &argument;
        signature = {1, 0, target.get(), layout.get(), &result, arguments.get(),
                     -1, -1, result.size, result.alignment, 2, -1};
    }
    Recipe(const Recipe&) = delete;
    void pointer() {
        argument.kind = result.kind = 3;
        argument.bits = result.bits = 64;
        argument.size = result.size = 8;
        argument.alignment = result.alignment = 8;
        signature.result_size = signature.result_alignment = 8;
    }
    const KCallPlan* prepare(KInvocationStatusValue& status) {
        return k_invocation_prepare_native(&signature, &status);
    }
};
using Frame = std::unique_ptr<KInvocationFrame, decltype(&k_invocation_frame_release)>;
Frame frame(const KCallPlan* plan, void* destination, uint64_t size, uint64_t alignment) {
    KInvocationStatusValue status{};
    Frame result(k_invocation_frame_create(plan, destination, size, alignment, &status),
                 &k_invocation_frame_release);
    REQUIRE(status.code == K_INVOCATION_OK);
    REQUIRE(result);
    return result;
}
template<typename T>
const void* entry(T function) {
    return reinterpret_cast<const void*>(function);
}
extern "C" uint32_t identity(uint32_t value) { return value; }
extern "C" uint32_t increment(uint32_t value) { return value + 1; }
extern "C" uint8_t narrow(uint8_t value) { return value ^ 0x80u; }
extern "C" void* pointer_identity(void* pointer) { return pointer; }
extern "C" void fill_result(void* pointer) { std::memset(pointer, 0x6d, 17); }
extern "C" void nothing() {}
const KCallPlan* nested_plan;
std::atomic<bool> nested_ok{true};
extern "C" uint32_t reenter(uint32_t value) {
    KInvocationStatusValue status{};
    KInvocationFrame* call = k_invocation_frame_create(nested_plan, nullptr, 4, 4, &status);
    if (!call) { nested_ok = false; return 0; }
    uint32_t result = 0;
    bool ok = k_invocation_frame_write(call, 0, &value, 4) == 0
        && k_invocation_frame_execute(call, entry(&increment)) == 0;
    if (ok) std::memcpy(&result, k_invocation_frame_result_address(call), 4);
    k_invocation_frame_release(call);
    if (!ok) nested_ok = false;
    return result + 1;
}
}

TEST_CASE("K invocation native: structural identity owns all cache data",
          "[rtti-invocation-native][cache]") {
    KInvocationStatusValue status{};
    const KCallPlan* saved;
    {
        Recipe first;
        saved = first.prepare(status);
        REQUIRE(saved);
        CHECK(status.code == 0);
        Recipe second;
        CHECK(second.prepare(status) == saved);
        second.argument.semantic = &second;
        second.result.semantic = &first;
        CHECK(second.prepare(status) == saved);
        second.argument.flags = 8;
        CHECK(second.prepare(status) != saved);
        first.target.data.assign(2, 0);
        first.layout.data.assign(2, 0);
        first.argument.bits = 64;
    }
    Recipe again;
    CHECK(again.prepare(status) == saved);
    auto call = frame(saved, nullptr, 4, 4);
    uint32_t value = 917;
    REQUIRE(k_invocation_frame_write(call.get(), 0, &value, 4) == 0);
    REQUIRE(k_invocation_frame_execute(call.get(), entry(&identity)) == 0);
    uint32_t result;
    std::memcpy(&result, k_invocation_frame_result_address(call.get()), 4);
    CHECK(result == value);
    Recipe free_pointer;
    free_pointer.pointer();
    const auto* physical = free_pointer.prepare(status);
    REQUIRE(physical);
    free_pointer.argument.logical = -2;
    free_pointer.signature.receiver_index = 0;
    free_pointer.signature.body_receiver_index = 0;
    CHECK(free_pointer.prepare(status) == physical);
}

TEST_CASE("K invocation native: malformed graphs and mappings fail closed",
          "[rtti-invocation-native][metadata]") {
    KInvocationStatusValue status{};
    auto rejects = [&](Recipe& recipe, int code) {
        CHECK(recipe.prepare(status) == nullptr);
        CHECK(status.code == code);
    };
    SECTION("revision, convention, flags, strings and target") {
        Recipe recipe;
        recipe.signature.revision = 2;
        rejects(recipe, K_INVOCATION_ABI);
        recipe.signature.revision = 1;
        recipe.signature.convention = 1;
        rejects(recipe, K_INVOCATION_ABI);
        recipe.signature.convention = 0;
        recipe.signature.flags |= 4;
        rejects(recipe, K_INVOCATION_ABI);
        recipe.signature.flags = 2;
        recipe.target.data[1] = 'a';
        rejects(recipe, K_INVOCATION_ABI);
        recipe.target.data[0] = UINT32_MAX;
        rejects(recipe, K_INVOCATION_METADATA);
    }
    SECTION("logical and hidden indices") {
        Recipe recipe;
        recipe.argument.logical = -1;
        rejects(recipe, K_INVOCATION_METADATA);
        recipe.argument.logical = 1;
        rejects(recipe, K_INVOCATION_METADATA);
        recipe.argument.logical = 0;
        recipe.signature.body_receiver_index = 0;
        rejects(recipe, K_INVOCATION_METADATA);
        recipe.signature.body_receiver_index = -1;
        recipe.arguments.count = 65537;
        rejects(recipe, K_INVOCATION_METADATA);
        recipe.arguments.count = 2;
        recipe.arguments.values[1] = &recipe.argument;
        rejects(recipe, K_INVOCATION_METADATA);
    }
    SECTION("layout, flags and unsupported native widths") {
        Recipe recipe;
        recipe.argument.alignment = 3;
        rejects(recipe, K_INVOCATION_METADATA);
        recipe.argument.alignment = 4;
        recipe.argument.flags = 12;
        rejects(recipe, K_INVOCATION_METADATA);
        recipe.argument.flags = 16;
        rejects(recipe, K_INVOCATION_ABI);
        recipe.argument.flags = 256;
        rejects(recipe, K_INVOCATION_METADATA);
        Recipe wide(128);
        wide.argument.alignment = wide.result.alignment = 16;
        wide.signature.result_alignment = 16;
        rejects(wide, K_INVOCATION_INCOMPLETE_S4);
    }
    SECTION("unknown attributes never become a successful numeric recipe") {
        Recipe recipe;
        Text unknown{"unknown_native_attribute"};
        recipe.argument.attributes = unknown.get();
        rejects(recipe, K_INVOCATION_ABI);
        Text unsupported{"inreg"};
        recipe.argument.attributes = unsupported.get();
        rejects(recipe, K_INVOCATION_ABI);
        Text mismatched{"signext"};
        recipe.argument.attributes = mismatched.get();
        rejects(recipe, K_INVOCATION_ABI);
        Text known{"noundef"};
        recipe.argument.attributes = known.get();
        CHECK(recipe.prepare(status) != nullptr);
    }
    SECTION("recursive direct result graph") {
        Recipe recipe;
        Pointers fields;
        fields.count = 1;
        fields.values[0] = &recipe.result;
        recipe.result.kind = 4;
        recipe.result.bits = 0;
        recipe.result.fields = fields.get();
        recipe.result.logical = -4;
        rejects(recipe, K_INVOCATION_METADATA);
        recipe.result.logical = -3;
        rejects(recipe, K_INVOCATION_METADATA);
    }
}

TEST_CASE("K invocation native: aligned pointer cells and narrow return canaries",
          "[rtti-invocation-native][alignment][bounds]") {
    KInvocationStatusValue status{};
    Recipe recipe(8);
    const auto* plan = recipe.prepare(status);
    REQUIRE(plan);
    std::array<uint8_t, 17> canary;
    canary.fill(0xa7);
    auto call = frame(plan, &canary[8], 1, 1);
    uint8_t value = 13;
    REQUIRE(k_invocation_frame_write(call.get(), 0, &value, 1) == 0);
    REQUIRE(k_invocation_frame_execute(call.get(), entry(&narrow)) == 0);
    for (unsigned i = 0; i < canary.size(); ++i)
        CHECK(canary[i] == (i == 8 ? (13 ^ 0x80) : 0xa7));
    Recipe pointer;
    pointer.pointer();
    plan = pointer.prepare(status);
    REQUIRE(plan);
    auto pointer_call = frame(plan, nullptr, 8, 8);
    REQUIRE(k_invocation_frame_write_pointer(pointer_call.get(), 0, &value) == 0);
    REQUIRE(k_invocation_frame_execute(pointer_call.get(), entry(&pointer_identity)) == 0);
    void* returned;
    std::memcpy(&returned, k_invocation_frame_result_address(pointer_call.get()), sizeof(returned));
    CHECK(returned == &value);
    Recipe sret;
    sret.pointer();
    sret.result = {};
    sret.result.logical = -3;
    sret.result.attributes = sret.attributes.get();
    sret.argument.logical = -1;
    sret.argument.flags = 1;
    sret.argument.pointee_size = sret.signature.result_size = 17;
    sret.argument.pointee_alignment = sret.signature.result_alignment = 128;
    sret.signature.result_index = 0;
    plan = sret.prepare(status);
    REQUIRE(plan);
    auto result_call = frame(plan, nullptr, 17, 128);
    void* result = k_invocation_frame_result_address(result_call.get());
    CHECK(reinterpret_cast<uintptr_t>(result) % 128 == 0);
    REQUIRE(k_invocation_frame_write_pointer(result_call.get(), 0, result) == 0);
    REQUIRE(k_invocation_frame_execute(result_call.get(), entry(&fill_result)) == 0);
    for (unsigned i = 0; i < 17; ++i) CHECK(static_cast<uint8_t*>(result)[i] == 0x6d);
    CHECK(k_invocation_frame_create(plan, nullptr, UINT64_MAX, 128, &status) == nullptr);
    CHECK(status.code == K_INVOCATION_ALLOCATION);
    CHECK(k_invocation_frame_create(plan, &canary[1], 17, 128, &status) == nullptr);
    CHECK(status.code == K_INVOCATION_FRAME);
}

TEST_CASE("K invocation native: initialization and allocation failures release exactly",
          "[rtti-invocation-native][allocation]") {
    KInvocationStatusValue status{};
    const uint64_t before = k_invocation_live_frames();
    Recipe recipe;
    const auto* plan = recipe.prepare(status);
    REQUIRE(plan);
    {
        auto call = frame(plan, nullptr, 4, 4);
        CHECK(k_invocation_frame_execute(call.get(), entry(&identity)) == K_INVOCATION_FRAME);
        CHECK(k_invocation_frame_write(call.get(), 1, &before, 4) == K_INVOCATION_FRAME);
        CHECK(k_invocation_frame_write(call.get(), 0, nullptr, 4) == K_INVOCATION_FRAME);
        uint32_t value = 3;
        CHECK(k_invocation_frame_write(call.get(), 0, &value, 8) == K_INVOCATION_FRAME);
    }
    CHECK(k_invocation_live_frames() == before);
    for (int64_t allocation = 0; allocation < 5; ++allocation) {
        k_invocation_fail_allocation_after(allocation);
        const auto* refused = recipe.prepare(status);
        k_invocation_fail_allocation_after(-1);
        CHECK(refused == nullptr);
        CHECK(status.code == K_INVOCATION_ALLOCATION);
        CHECK(k_invocation_live_frames() == before);
    }
    for (int64_t allocation = 0; allocation < 2; ++allocation) {
        k_invocation_fail_allocation_after(allocation);
        auto* refused = k_invocation_frame_create(plan, nullptr, 4, 4, &status);
        k_invocation_fail_allocation_after(-1);
        CHECK(refused == nullptr);
        CHECK(status.code == K_INVOCATION_ALLOCATION);
        CHECK(k_invocation_live_frames() == before);
    }
    Recipe zero;
    zero.signature.arguments = nullptr;
    zero.result = {};
    zero.result.logical = -3;
    zero.result.attributes = zero.attributes.get();
    zero.signature.result_size = zero.signature.result_alignment = 0;
    const auto* empty = zero.prepare(status);
    REQUIRE(empty);
    auto call = frame(empty, nullptr, 0, 1);
    CHECK(k_invocation_frame_execute(call.get(), entry(&nothing)) == 0);
    CHECK(k_invocation_frame_execute(call.get(), entry(&nothing)) == K_INVOCATION_FRAME);
}

TEST_CASE("K invocation native: concurrent publication and reentrant execution",
          "[rtti-invocation-native][concurrency]") {
    std::array<const KCallPlan*, 2> published{};
    std::atomic<bool> correct{true};
    std::array<std::thread, 2> workers;
    for (unsigned worker = 0; worker < workers.size(); ++worker) {
        workers[worker] = std::thread([&, worker] {
            Recipe recipe;
            KInvocationStatusValue status{};
            published[worker] = recipe.prepare(status);
            if (!published[worker]) { correct = false; return; }
            for (uint32_t i = 0; i < 100; ++i) {
                auto* call = k_invocation_frame_create(published[worker], nullptr, 4, 4, &status);
                uint32_t value = 1000 * worker + i, result = 0;
                if (!call) { correct = false; return; }
                bool ok = k_invocation_frame_write(call, 0, &value, 4) == 0
                    && k_invocation_frame_execute(call, entry(&increment)) == 0;
                if (ok) std::memcpy(&result, k_invocation_frame_result_address(call), 4);
                k_invocation_frame_release(call);
                if (!ok || result != value + 1) correct = false;
            }
        });
    }
    for (auto& worker : workers) worker.join();
    CHECK(correct.load());
    REQUIRE(published[0]);
    CHECK(published[0] == published[1]);
    nested_plan = published[0];
    auto call = frame(nested_plan, nullptr, 4, 4);
    uint32_t value = 40, result = 0;
    REQUIRE(k_invocation_frame_write(call.get(), 0, &value, 4) == 0);
    REQUIRE(k_invocation_frame_execute(call.get(), entry(&reenter)) == 0);
    std::memcpy(&result, k_invocation_frame_result_address(call.get()), 4);
    CHECK(result == 42);
    CHECK(nested_ok.load());
}

TEST_CASE("K invocation native: ABI mirrors and shared transport primitives",
          "[rtti-invocation-native][mirror]") {
#if defined(__linux__) && defined(__x86_64__) && defined(__ELF__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    CHECK(sizeof(KInvocationNativeValue) == 88);
    CHECK(offsetof(KInvocationNativeValue, semantic) == 24);
    CHECK(offsetof(KInvocationNativeValue, logical) == 32);
    CHECK(offsetof(KInvocationNativeValue, attributes) == 56);
    CHECK(offsetof(KInvocationNativeValue, fields) == 72);
    CHECK(sizeof(KInvocationNativeSignature) == 72);
    CHECK(offsetof(KInvocationNativeSignature, result_index) == 40);
    CHECK(offsetof(KInvocationNativeSignature, body_receiver_index) == 68);
    CHECK(offsetof(KInvocationPointers, values) == 8);
    CHECK(offsetof(KInvocationText, characters) == 4);
    CHECK(offsetof(KInvocationNominal, type_info_vptr) == 2 * sizeof(void *));
    CHECK(offsetof(KInvocationNominal, cast_map) == 11 * sizeof(void *));
    CHECK(offsetof(KInvocationNominal, semantic) == 14 * sizeof(void *));
#endif
    CHECK(__k_invocation_dynamic_type(nullptr) == nullptr);
    const void* null_vtable = nullptr;
    CHECK(__k_invocation_dynamic_type(&null_vtable) == nullptr);
    const void* null_slot[]{nullptr};
    const void* null_slot_object = null_slot;
    CHECK(__k_invocation_dynamic_type(&null_slot_object) == nullptr);
    CHECK(k_ffi_integer_type(1, false) == &ffi_type_uint8);
    CHECK(k_ffi_integer_type(32, true) == &ffi_type_sint32);
    CHECK(k_ffi_integer_type(32, false) == &ffi_type_uint32);
    CHECK(k_ffi_float_type(32) == &ffi_type_float);
    CHECK(k_ffi_float_type(64) == &ffi_type_double);
    CHECK(k_ffi_pointer_type() == &ffi_type_pointer);
    CHECK(k_ffi_integer_type(128, false) == nullptr);
    CHECK(k_ffi_integer_type(9, false) == nullptr);
    alignas(8) std::array<unsigned char, 32> storage{};
    void* pointer = storage.data() + 17;
    std::memcpy(storage.data() + 1, &pointer, sizeof(pointer));
    CHECK(__k_invocation_load_pointer(storage.data() + 1) == pointer);
    CHECK(__k_invocation_project_step(storage.data() + 17, -16, 1) == pointer);
    CHECK(__k_invocation_project_step(reinterpret_cast<void*>(UINTPTR_MAX - 3), 8, 0) == nullptr);
    CHECK(__k_invocation_project_step(reinterpret_cast<void*>(1), -2, 0) == nullptr);
    struct CastEntry { const void* type; intptr_t offset; const void* table; };
    struct CastMap { uint64_t count; CastEntry entries[4]; } casts{};
    KInvocationNominal dynamic{}, source_nominal{}, target_nominal{};
    const void* first_table[]{&dynamic};
    const void* second_table[]{&dynamic};
    const void* target_table[]{&dynamic};
    struct Object { const void* first; const void* second; const void* target; };
    Object object{first_table, second_table, target_table};
    casts = {3, {{&source_nominal, offsetof(Object, first), first_table},
                 {&source_nominal, offsetof(Object, second), second_table},
                 {&target_nominal, offsetof(Object, target), target_table}, {}}};
    dynamic.cast_map = &casts;
    dynamic.semantic = &object;
    CHECK(__k_invocation_dynamic_type(&object.second) == &object);
    CHECK(__k_invocation_cast_nominal(&object.second, &source_nominal.type_info_vptr,
        &target_nominal.type_info_vptr) == &object.target);
    casts.entries[3] = {&target_nominal, offsetof(Object, first), first_table};
    casts.count = 4;
    CHECK(__k_invocation_cast_nominal(&object.second, &source_nominal.type_info_vptr,
        &target_nominal.type_info_vptr) == nullptr);
}
