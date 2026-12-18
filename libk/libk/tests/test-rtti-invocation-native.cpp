/*
 * Production private planner/frame regressions, independent of public C policy.
 * Copyright 2026 Emilien Kia
 * SPDX-License-Identifier: Apache-2.0
 */
#include <catch2/catch_all.hpp>
#include "rtti_invocation.h"
#include "runtime_ffi_internal.h"
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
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
int destroy_count = 0;
void* destroy_root = nullptr;
bool destroy_throws = false;
// An actual D1 may return its receiver; both shapes go through the same plan engine.
extern "C" void* view_destroy_pointer(void* root) {
    ++destroy_count;
    destroy_root = root;
    if (destroy_throws) throw std::runtime_error("actual D1 failed");
    return root;
}
extern "C" void view_destroy_void(void* root) {
    ++destroy_count;
    destroy_root = root;
}
extern "C" void fill_result(void* pointer) { std::memset(pointer, 0x6d, 17); }
extern "C" void nothing() {}
__extension__ typedef unsigned __int128 u128;

uint64_t mix64(uint64_t h, uint64_t v) {
    v ^= h;
    return ((v << 7) | (v >> 57)) + 0x9e3779b97f4a7c15ull;
}
uint64_t mix128(uint64_t h, u128 w) {
    return mix64(mix64(h, static_cast<uint64_t>(w)), static_cast<uint64_t>(w >> 64));
}
extern "C" uint64_t pad0(u128 w, uint64_t t) { return mix64(mix128(1, w), t); }
extern "C" uint64_t pad4(uint64_t a, uint64_t b, uint64_t c, uint64_t d, u128 w, uint64_t t) {
    return mix64(mix128(mix64(mix64(mix64(mix64(1, a), b), c), d), w), t);
}
// Explicit padding makes these native fixtures match the proved LLVM K lowering.
extern "C" uint64_t pad5(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e,
                         uint64_t shadow, u128 w, uint64_t t) {
    uint64_t h = mix64(mix64(mix64(mix64(mix64(1, a), b), c), d), e);
    return mix64(mix128(mix64(h, shadow), w), t);
}
extern "C" uint64_t pad6(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e,
                         uint64_t f, u128 w, uint64_t t) {
    uint64_t h = mix64(mix64(mix64(mix64(mix64(1, a), b), c), d), e);
    return mix64(mix128(mix64(h, f), w), t);
}
extern "C" uint64_t pad_two(uint64_t a, uint64_t b, uint64_t c, u128 w1, uint64_t shadow,
                            u128 w2, uint64_t t) {
    return mix64(mix128(mix64(mix128(mix64(mix64(mix64(1, a), b), c), w1), shadow), w2), t);
}
extern "C" uint64_t pad_sse(double x, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e,
                            uint64_t shadow, u128 w, uint64_t t) {
    uint64_t bits;
    std::memcpy(&bits, &x, sizeof bits);
    uint64_t h = mix64(mix64(mix64(mix64(mix64(mix64(1, bits), a), b), c), d), e);
    return mix64(mix128(mix64(h, shadow), w), t);
}
extern "C" u128 wide_return(uint64_t a, u128 w) { return w + a; }
struct Pair16 { void* first; void* second; };
extern "C" Pair16 pair_return(void* a, uint64_t b) { return {a, reinterpret_cast<void*>(b)}; }

struct Lanes {
    Text target{"x86_64-pc-linux-gnu"};
    Text layout{"e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"};
    Text attributes{""};
    std::array<KInvocationNativeValue, 8> values{};
    KInvocationNativeValue result{};
    Pointers arguments;
    KInvocationNativeSignature signature{};

    KInvocationNativeValue make(char kind, int logical) {
        KInvocationNativeValue value{};
        value.kind = kind == 'd' ? 2 : 1;
        value.bits = kind == 'w' ? 128 : 64;
        value.size = value.alignment = value.bits / 8;
        value.logical = logical;
        value.attributes = attributes.get();
        return value;
    }
    Lanes(const std::string& kinds, char returned) {
        REQUIRE(kinds.size() <= values.size());
        for (size_t i = 0; i < kinds.size(); ++i) {
            values[i] = make(kinds[i], static_cast<int>(i));
            arguments.values[i] = &values[i];
        }
        arguments.count = static_cast<uint32_t>(kinds.size());
        result = make(returned, -3);
        signature = {1, 0, target.get(), layout.get(), &result, arguments.get(),
                     -1, -1, result.size, result.alignment, 2, -1};
    }
    Lanes(const Lanes&) = delete;
    const KCallPlan* prepare(KInvocationStatusValue& status) {
        return k_invocation_prepare_native(&signature, &status);
    }
};

struct Value { char kind; uint64_t integer; double real; u128 wide; };

uint64_t call_row(const char* kinds, const void* callee, const std::vector<Value>& values) {
    KInvocationStatusValue status{};
    Lanes lanes(kinds, 'p');
    const auto* plan = lanes.prepare(status);
    REQUIRE(plan);
    auto call = frame(plan, nullptr, 8, 8);
    for (uint32_t i = 0; i < values.size(); ++i) {
        const void* bytes = values[i].kind == 'w' ? static_cast<const void*>(&values[i].wide)
            : values[i].kind == 'd' ? static_cast<const void*>(&values[i].real)
            : static_cast<const void*>(&values[i].integer);
        REQUIRE(k_invocation_frame_write(call.get(), i, bytes, values[i].kind == 'w' ? 16 : 8) == 0);
    }
    REQUIRE(k_invocation_frame_execute(call.get(), callee) == 0);
    uint64_t result;
    std::memcpy(&result, k_invocation_frame_result_address(call.get()), sizeof result);
    return result;
}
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
        CHECK(wide.prepare(status) != nullptr);
        wide.argument.alignment = 8;
        rejects(wide, K_INVOCATION_ABI);
        wide.argument.alignment = 16;
        wide.argument.flags = 4;
        rejects(wide, K_INVOCATION_ABI);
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

TEST_CASE("K invocation native: owner cells are staged, verified and cleared at commit",
          "[rtti-invocation-native][owner]") {
    KInvocationStatusValue status{};
    auto ownerRecipe = [](Recipe& recipe) {
        recipe.pointer();
        recipe.argument.flags = 64;
        recipe.signature.flags = 3;
    };
    Recipe owner;
    ownerRecipe(owner);
    const auto* plan = owner.prepare(status);
    REQUIRE(plan);
    Recipe plain;
    plain.pointer();
    CHECK(plain.prepare(status) != plan);

    SECTION("callee-owner flags must agree and stay exclusive") {
        Recipe missing;
        missing.pointer();
        missing.signature.flags = 3;
        CHECK(missing.prepare(status) == nullptr);
        CHECK(status.code == K_INVOCATION_METADATA);
        Recipe unflagged;
        unflagged.pointer();
        unflagged.argument.flags = 64;
        CHECK(unflagged.prepare(status) == nullptr);
        CHECK(status.code == K_INVOCATION_METADATA);
        Recipe both;
        ownerRecipe(both);
        both.argument.flags = 64 | 128;
        CHECK(both.prepare(status) == nullptr);
        CHECK(status.code == K_INVOCATION_METADATA);
        Recipe scalar;
        scalar.signature.flags = 3;
        scalar.argument.flags = 64;
        CHECK(scalar.prepare(status) == nullptr);
        CHECK(status.code == K_INVOCATION_METADATA);
        Recipe receiver;
        ownerRecipe(receiver);
        receiver.argument.logical = -2;
        receiver.signature.receiver_index = 0;
        CHECK(receiver.prepare(status) == nullptr);
        CHECK(status.code == K_INVOCATION_METADATA);
        Recipe indirectResult;
        ownerRecipe(indirectResult);
        indirectResult.result = {};
        indirectResult.result.logical = -3;
        indirectResult.result.attributes = indirectResult.attributes.get();
        indirectResult.argument.logical = -1;
        indirectResult.argument.flags = 1 | 64;
        indirectResult.argument.pointee_size = indirectResult.signature.result_size = 8;
        indirectResult.argument.pointee_alignment = indirectResult.signature.result_alignment = 8;
        indirectResult.signature.result_index = 0;
        CHECK(indirectResult.prepare(status) == nullptr);
        CHECK(status.code == K_INVOCATION_METADATA);
        Recipe flaggedResult;
        ownerRecipe(flaggedResult);
        flaggedResult.result.flags = 64;
        CHECK(flaggedResult.prepare(status) == nullptr);
        CHECK(status.code == K_INVOCATION_METADATA);
    }

    SECTION("generic writes cannot forge an owner cell") {
        int value = 7;
        auto call = frame(plan, nullptr, 8, 8);
        CHECK(k_invocation_frame_write_pointer(call.get(), 0, &value) == K_INVOCATION_FRAME);
        CHECK(k_invocation_frame_write(call.get(), 0, &value, 8) == K_INVOCATION_FRAME);
        CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_FRAME);
    }

    SECTION("commit clears the source immediately before native entry") {
        int object = 7;
        void* source = &object;
        auto call = frame(plan, nullptr, 8, 8);
        REQUIRE(k_invocation_frame_write_owner(call.get(), 0, &source, &object, &object) == 0);
        CHECK(k_invocation_frame_write_owner(call.get(), 0, &source, &object, &object) == K_INVOCATION_FRAME);
        CHECK(source == &object);
        REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
        CHECK(source == nullptr);
        void* returned;
        std::memcpy(&returned, k_invocation_frame_result_address(call.get()), sizeof(returned));
        CHECK(returned == &object);
        CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_FRAME);
    }

    SECTION("a null owner is a valid staged source") {
        void* source = nullptr;
        auto call = frame(plan, nullptr, 8, 8);
        REQUIRE(k_invocation_frame_write_owner(call.get(), 0, &source, nullptr, nullptr) == 0);
        REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
        void* returned = &source;
        std::memcpy(&returned, k_invocation_frame_result_address(call.get()), sizeof(returned));
        CHECK(returned == nullptr);
    }

    SECTION("a changed source is refused with nothing consumed or entered") {
        int first = 1, second = 2;
        void* source = &first;
        auto call = frame(plan, nullptr, 8, 8);
        REQUIRE(k_invocation_frame_write_owner(call.get(), 0, &source, &first, &first) == 0);
        source = &second;
        CHECK(k_invocation_frame_failed_index(call.get()) == -1);
        CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_SOURCE_CHANGED);
        CHECK(k_invocation_frame_failed_index(call.get()) == 0);
        CHECK(source == &second);
        source = &first;
        REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
        CHECK(source == nullptr);
    }

    SECTION("two cells must come from distinct slots and are all verified before any clear") {
        Recipe pair;
        ownerRecipe(pair);
        KInvocationNativeValue second = pair.argument;
        second.logical = 1;
        pair.arguments.count = 2;
        pair.arguments.values[1] = &second;
        const auto* pair_plan = pair.prepare(status);
        REQUIRE(pair_plan);
        int first = 1, other = 2;
        void* left = &first;
        void* right = &other;
        auto call = frame(pair_plan, nullptr, 8, 8);
        REQUIRE(k_invocation_frame_write_owner(call.get(), 0, &left, &first, &first) == 0);
        CHECK(k_invocation_frame_write_owner(call.get(), 1, &left, &first, &first) == K_INVOCATION_FRAME);
        REQUIRE(k_invocation_frame_write_owner(call.get(), 1, &right, &other, &other) == 0);
        right = nullptr;
        CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_SOURCE_CHANGED);
        CHECK(k_invocation_frame_failed_index(call.get()) == 1);
        CHECK(left == &first);
    }
}

TEST_CASE("K invocation native: projected owner release records are armed at commit and consumed once",
          "[rtti-invocation-native][owner][view]") {
    KInvocationStatusValue status{};
    const uint64_t frames = k_invocation_live_frames();
    Recipe owner;
    owner.pointer();
    owner.argument.flags = 64;
    owner.signature.flags = 3;
    const auto* plan = owner.prepare(status);
    REQUIRE(plan);
    Recipe returning;
    returning.pointer();
    const auto* pointer_destroy = returning.prepare(status);
    REQUIRE(pointer_destroy);
    Recipe nothing_returned;
    nothing_returned.pointer();
    nothing_returned.result = {};
    nothing_returned.result.logical = -3;
    nothing_returned.result.attributes = nothing_returned.attributes.get();
    nothing_returned.signature.result_size = nothing_returned.signature.result_alignment = 0;
    const auto* void_destroy = nothing_returned.prepare(status);
    REQUIRE(void_destroy);
    destroy_count = 0;
    destroy_root = nullptr;
    destroy_throws = false;
    REQUIRE(k_invocation_view_records() == 0);
    REQUIRE(k_invocation_view_mask() == 0);

    auto prepared = [&](const KCallPlan* destroy_plan, void* root) {
        bool value = destroy_plan == pointer_destroy;
        Frame destroy = frame(destroy_plan, nullptr, value ? 8 : 0, value ? 8 : 1);
        REQUIRE(k_invocation_frame_write_pointer(destroy.get(), 0, root) == 0);
        return destroy;
    };
    auto bit = [](const void* view) {
        return UINT64_C(1) << ((reinterpret_cast<uintptr_t>(view) >> 4) & 63);
    };
    char* root = static_cast<char*>(std::malloc(64));
    char* view = root + 4;

    SECTION("staging publishes nothing and a refused call arms nothing") {
        void* source = root;
        {
            auto call = frame(plan, nullptr, 8, 8);
            auto destroy = prepared(pointer_destroy, root);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &source, root, view,
                destroy.get(), entry(&view_destroy_pointer), 0) == 0);
            destroy.release();
            CHECK(k_invocation_view_records() == 0);
            CHECK(k_invocation_view_mask() == 0);
            CHECK(source == root);
            source = view;
            CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_SOURCE_CHANGED);
            CHECK(k_invocation_view_records() == 0);
            CHECK(k_invocation_view_mask() == 0);
        }
        CHECK(k_invocation_live_frames() == frames);
        CHECK(destroy_count == 0);
        std::free(root);
    }

    SECTION("commit arms the record before the slot is cleared and a native release takes it once") {
        void* source = root;
        {
            auto call = frame(plan, nullptr, 8, 8);
            auto destroy = prepared(pointer_destroy, root);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &source, root, view,
                destroy.get(), entry(&view_destroy_pointer), 0) == 0);
            destroy.release();
            REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
        }
        CHECK(source == nullptr);
        CHECK(k_invocation_view_records() == 1);
        CHECK(k_invocation_view_mask() == bit(view));
        // The record outlives the frame, so the owner may escape and be released later.
        CHECK(k_invocation_live_frames() == frames + 1);
        CHECK(__k_rtti_view_take(view + 1) == nullptr);
        void* node = __k_rtti_view_take(view);
        REQUIRE(node);
        CHECK(__k_rtti_view_take(view) == nullptr);
        CHECK(k_invocation_view_records() == 0);
        CHECK(k_invocation_view_mask() == 0);
        __k_rtti_view_run(node);
        CHECK(destroy_count == 1);
        CHECK(destroy_root == root);
        __k_rtti_view_finish(node);
        CHECK(k_invocation_live_frames() == frames);
    }

    SECTION("a throwing actual destructor still consumes the record exactly once") {
        void* source = root;
        auto call = frame(plan, nullptr, 8, 8);
        auto destroy = prepared(void_destroy, root);
        REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &source, root, view,
            destroy.get(), entry(&view_destroy_void), 0) == 0);
        destroy.release();
        REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
        void* node = __k_rtti_view_take(view);
        REQUIRE(node);
        __k_rtti_view_run(node);
        CHECK(destroy_count == 1);
        __k_rtti_view_finish(node);
        CHECK(k_invocation_view_records() == 0);
        // The same shape through a throwing pointer-returning D1.
        char* second = static_cast<char*>(std::malloc(64));
        void* other = second;
        auto again = frame(plan, nullptr, 8, 8);
        auto thrower = prepared(pointer_destroy, second);
        REQUIRE(k_invocation_frame_write_owner_view(again.get(), 0, &other, second, second + 8,
            thrower.get(), entry(&view_destroy_pointer), 0) == 0);
        thrower.release();
        REQUIRE(k_invocation_frame_execute(again.get(), entry(&pointer_identity)) == 0);
        node = __k_rtti_view_take(second + 8);
        REQUIRE(node);
        destroy_throws = true;
        CHECK_THROWS_AS(__k_rtti_view_run(node), std::runtime_error);
        destroy_throws = false;
        __k_rtti_view_finish(node);
        CHECK(destroy_count == 2);
        CHECK(k_invocation_view_records() == 0);
        CHECK(k_invocation_view_mask() == 0);
    }

    SECTION("a free-only complete type records only the root") {
        void* source = root;
        auto call = frame(plan, nullptr, 8, 8);
        REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &source, root, view,
            nullptr, nullptr, 0) == 0);
        REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
        void* node = __k_rtti_view_take(view);
        REQUIRE(node);
        __k_rtti_view_run(node);
        __k_rtti_view_finish(node);
        CHECK(destroy_count == 0);
    }

    SECTION("allocation failure stages nothing and leaves the destroy frame with the caller") {
        void* source = root;
        auto call = frame(plan, nullptr, 8, 8);
        auto destroy = prepared(pointer_destroy, root);
        k_invocation_fail_allocation_after(0);
        const int32_t refused = k_invocation_frame_write_owner_view(call.get(), 0, &source, root,
            view, destroy.get(), entry(&view_destroy_pointer), 0);
        k_invocation_fail_allocation_after(-1);
        CHECK(refused == K_INVOCATION_ALLOCATION);
        CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_FRAME);
        CHECK(source == root);
        REQUIRE(k_invocation_frame_write_owner(call.get(), 0, &source, root, root) == 0);
        CHECK(k_invocation_view_records() == 0);
        std::free(root);
    }

    SECTION("inconsistent destroy frames and unknown or colliding views are refused") {
        void* source = root;
        auto call = frame(plan, nullptr, 8, 8);
        auto unwritten = frame(pointer_destroy, nullptr, 8, 8);
        CHECK(k_invocation_frame_write_owner_view(call.get(), 0, &source, root, view,
            unwritten.get(), entry(&view_destroy_pointer), 0) == K_INVOCATION_FRAME);
        auto ready = prepared(pointer_destroy, root);
        CHECK(k_invocation_frame_write_owner_view(call.get(), 0, &source, root, view,
            ready.get(), nullptr, 0) == K_INVOCATION_FRAME);
        CHECK(k_invocation_frame_write_owner_view(call.get(), 0, &source, root, view,
            ready.get(), entry(&view_destroy_pointer), 1) == K_INVOCATION_FRAME);
        CHECK(k_invocation_frame_write_owner_view(call.get(), 0, &source, root, nullptr,
            nullptr, nullptr, 0) == K_INVOCATION_FRAME);
        // No record is keyed by the source, so a chain request is refused.
        CHECK(k_invocation_frame_write_owner_view(call.get(), 0, &source, root, view,
            nullptr, nullptr, 1) == K_INVOCATION_FRAME);
        std::free(root);
    }

    SECTION("a duplicate view in one frame or an occupied view is refused") {
        Recipe pair;
        pair.pointer();
        pair.argument.flags = 64;
        pair.signature.flags = 3;
        KInvocationNativeValue second = pair.argument;
        second.logical = 1;
        pair.arguments.count = 2;
        pair.arguments.values[1] = &second;
        const auto* pair_plan = pair.prepare(status);
        REQUIRE(pair_plan);
        char* other_root = static_cast<char*>(std::malloc(64));
        void* left = root;
        void* right = other_root;
        {
            auto call = frame(pair_plan, nullptr, 8, 8);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &left, root, view,
                nullptr, nullptr, 0) == 0);
            CHECK(k_invocation_frame_write_owner_view(call.get(), 1, &right, other_root, view,
                nullptr, nullptr, 0) == K_INVOCATION_FRAME);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 1, &right, other_root,
                other_root + 4, nullptr, nullptr, 0) == 0);
            REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
        }
        CHECK(k_invocation_view_records() == 2);
        auto call = frame(plan, nullptr, 8, 8);
        void* source = other_root;
        // `view` is occupied by a record that belongs to a different release.
        CHECK(k_invocation_frame_write_owner_view(call.get(), 0, &source, other_root, view,
            nullptr, nullptr, 0) == K_INVOCATION_FRAME);
        CHECK(k_invocation_view_records() == 2);
        for (void* key : {static_cast<void*>(view), static_cast<void*>(other_root + 4)}) {
            void* node = __k_rtti_view_take(key);
            REQUIRE(node);
            __k_rtti_view_finish(node);
        }
        CHECK(k_invocation_view_records() == 0);
        CHECK(k_invocation_view_mask() == 0);
    }

    SECTION("a chained projection inherits the root once and a refusal keeps the old record") {
        void* source = root;
        {
            auto call = frame(plan, nullptr, 8, 8);
            auto destroy = prepared(pointer_destroy, root);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &source, root, view,
                destroy.get(), entry(&view_destroy_pointer), 0) == 0);
            destroy.release();
            REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
        }
        char* deeper = root + 12;
        void* chained = view;
        {
            auto call = frame(plan, nullptr, 8, 8);
            // The source is a published view, so it must chain, never re-record.
            auto destroy = prepared(pointer_destroy, view);
            CHECK(k_invocation_frame_write_owner_view(call.get(), 0, &chained, view, deeper,
                destroy.get(), entry(&view_destroy_pointer), 0) == K_INVOCATION_FRAME);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &chained, view, deeper,
                nullptr, nullptr, 1) == 0);
            chained = deeper;
            CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_SOURCE_CHANGED);
            CHECK(k_invocation_view_records() == 1);
            chained = view;
        }
        CHECK(k_invocation_view_records() == 1);
        {
            auto call = frame(plan, nullptr, 8, 8);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &chained, view, deeper,
                nullptr, nullptr, 1) == 0);
            REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
        }
        CHECK(k_invocation_view_records() == 1);
        CHECK(k_invocation_view_mask() == bit(deeper));
        CHECK(__k_rtti_view_take(view) == nullptr);
        void* node = __k_rtti_view_take(deeper);
        REQUIRE(node);
        __k_rtti_view_run(node);
        CHECK(destroy_root == root);
        __k_rtti_view_finish(node);
        CHECK(k_invocation_live_frames() == frames);
    }

    // One free-only record published by a throw-away frame; its root is released by finish.
    auto publish = [&](char* object, char* projected) {
        void* slot = object;
        auto call = frame(plan, nullptr, 8, 8);
        REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &slot, object, projected,
            nullptr, nullptr, 0) == 0);
        REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
    };
    auto pair_plan = [&](Recipe& pair, KInvocationNativeValue& second) {
        pair.pointer();
        pair.argument.flags = 64;
        pair.signature.flags = 3;
        second = pair.argument;
        second.logical = 1;
        pair.arguments.count = 2;
        pair.arguments.values[1] = &second;
        return pair.prepare(status);
    };

    SECTION("a chained record taken after staging refuses the call and arms nothing") {
        publish(root, view);
        char* deeper = root + 12;
        void* chained = view;
        {
            auto call = frame(plan, nullptr, 8, 8);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &chained, view, deeper,
                nullptr, nullptr, 1) == 0);
            void* node = __k_rtti_view_take(view);  // released elsewhere after staging
            REQUIRE(node);
            CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_SOURCE_CHANGED);
            CHECK(k_invocation_frame_failed_index(call.get()) == 0);
            CHECK(chained == view);
            CHECK(k_invocation_view_records() == 0);
            CHECK(k_invocation_view_mask() == 0);
            __k_rtti_view_finish(node);
        }
        CHECK(k_invocation_live_frames() == frames);
    }

    SECTION("a chained record replaced by an equal key after staging is never inherited") {
        char* other_root = static_cast<char*>(std::malloc(64));
        publish(root, view);
        char* deeper = root + 12;
        void* chained = view;
        {
            auto call = frame(plan, nullptr, 8, 8);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &chained, view, deeper,
                nullptr, nullptr, 1) == 0);
            void* old = __k_rtti_view_take(view);
            REQUIRE(old);
            // A different release now owns the same key; only its serial differs.
            publish(other_root, view);
            CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_SOURCE_CHANGED);
            CHECK(k_invocation_frame_failed_index(call.get()) == 0);
            CHECK(chained == view);
            CHECK(k_invocation_view_records() == 1);
            __k_rtti_view_finish(old);
            void* current = __k_rtti_view_take(view);
            REQUIRE(current);
            __k_rtti_view_finish(current);
        }
        CHECK(k_invocation_view_records() == 0);
        CHECK(k_invocation_view_mask() == 0);
    }

    SECTION("a collision or a record at the source introduced after staging arms nothing") {
        char* other_root = static_cast<char*>(std::malloc(64));
        void* first_slot = root;
        void* second_slot = other_root;
        {
            auto first = frame(plan, nullptr, 8, 8);
            auto second = frame(plan, nullptr, 8, 8);
            REQUIRE(k_invocation_frame_write_owner_view(first.get(), 0, &first_slot, root, view,
                nullptr, nullptr, 0) == 0);
            REQUIRE(k_invocation_frame_write_owner_view(second.get(), 0, &second_slot, other_root, view,
                nullptr, nullptr, 0) == 0);
            REQUIRE(k_invocation_frame_execute(first.get(), entry(&pointer_identity)) == 0);
            CHECK(k_invocation_frame_execute(second.get(), entry(&pointer_identity)) == K_INVOCATION_FRAME);
            CHECK(k_invocation_frame_failed_index(second.get()) == 0);
            CHECK(second_slot == other_root);
            CHECK(k_invocation_view_records() == 1);
        }
        void* node = __k_rtti_view_take(view);
        REQUIRE(node);
        __k_rtti_view_finish(node);
        // A record that appears at the staged source address makes it a chained source.
        void* source = other_root;
        {
            auto call = frame(plan, nullptr, 8, 8);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &source, other_root, other_root + 4,
                nullptr, nullptr, 0) == 0);
            char* fresh = static_cast<char*>(std::malloc(64));
            publish(fresh, other_root);
            CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_SOURCE_CHANGED);
            CHECK(k_invocation_frame_failed_index(call.get()) == 0);
            CHECK(source == other_root);
            CHECK(k_invocation_view_records() == 1);
            node = __k_rtti_view_take(other_root);
            REQUIRE(node);
            __k_rtti_view_finish(node);
        }
        std::free(other_root);
        CHECK(k_invocation_view_records() == 0);
        CHECK(k_invocation_view_mask() == 0);
    }

    SECTION("two sources are armed all or nothing") {
        Recipe pair;
        KInvocationNativeValue second;
        const auto* pair_call = pair_plan(pair, second);
        REQUIRE(pair_call);
        char* chain_root = static_cast<char*>(std::malloc(64));
        char* chain_view = chain_root + 4;
        publish(chain_root, chain_view);
        SECTION("a chained second source that vanished") {
            void* left = root;
            void* right = chain_view;
            {
                auto call = frame(pair_call, nullptr, 8, 8);
                REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &left, root, view,
                    nullptr, nullptr, 0) == 0);
                REQUIRE(k_invocation_frame_write_owner_view(call.get(), 1, &right, chain_view, chain_view + 8,
                    nullptr, nullptr, 1) == 0);
                void* node = __k_rtti_view_take(chain_view);
                REQUIRE(node);
                CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_SOURCE_CHANGED);
                CHECK(k_invocation_frame_failed_index(call.get()) == 1);
                CHECK(left == root);
                CHECK(right == chain_view);
                CHECK(k_invocation_view_records() == 0);
                CHECK(k_invocation_view_mask() == 0);
                __k_rtti_view_finish(node);
            }
            std::free(root);
        }
        SECTION("a collision introduced on the second view") {
            char* contested = root + 40;
            void* left = root;
            void* chained = chain_view;
            {
                auto call = frame(pair_call, nullptr, 8, 8);
                REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &left, root, view,
                    nullptr, nullptr, 0) == 0);
                REQUIRE(k_invocation_frame_write_owner_view(call.get(), 1, &chained, chain_view, contested,
                    nullptr, nullptr, 1) == 0);
                // Another release publishes a record at the contested key before the commit.
                char* intruder = static_cast<char*>(std::malloc(64));
                publish(intruder, contested);
                CHECK(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == K_INVOCATION_FRAME);
                CHECK(k_invocation_frame_failed_index(call.get()) == 1);
                CHECK(left == root);
                CHECK(chained == chain_view);
                CHECK(k_invocation_view_records() == 2);
                for (void* key : {static_cast<void*>(contested), static_cast<void*>(chain_view)}) {
                    void* node = __k_rtti_view_take(key);
                    REQUIRE(node);
                    __k_rtti_view_finish(node);
                }
            }
            std::free(root);
        }
        CHECK(k_invocation_view_records() == 0);
        CHECK(k_invocation_view_mask() == 0);
    }

    SECTION("a record armed on one thread is released on another") {
        void* source = root;
        {
            auto call = frame(plan, nullptr, 8, 8);
            auto destroy = prepared(pointer_destroy, root);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &source, root, view,
                destroy.get(), entry(&view_destroy_pointer), 0) == 0);
            destroy.release();
            REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
        }
        CHECK(k_invocation_view_records() == 1);
        std::thread releaser([&] {
            void* node = __k_rtti_view_take(view);
            if (!node) return;
            __k_rtti_view_run(node);
            __k_rtti_view_finish(node);
        });
        releaser.join();
        CHECK(destroy_count == 1);
        CHECK(destroy_root == root);
        CHECK(k_invocation_view_records() == 0);
        CHECK(k_invocation_view_mask() == 0);
        CHECK(k_invocation_live_frames() == frames);
    }

    SECTION("a bucket bit survives until its last record is taken") {
        char* big = static_cast<char*>(std::malloc(2048 + 64));
        char* first = big + 16;
        char* second = first + 1024;
        void* a = big;
        char* other_root = static_cast<char*>(std::malloc(64));
        void* b = other_root;
        REQUIRE(bit(first) == bit(second));
        std::free(root);
        {
            auto call = frame(plan, nullptr, 8, 8);
            REQUIRE(k_invocation_frame_write_owner_view(call.get(), 0, &a, big, first,
                nullptr, nullptr, 0) == 0);
            REQUIRE(k_invocation_frame_execute(call.get(), entry(&pointer_identity)) == 0);
            auto call2 = frame(plan, nullptr, 8, 8);
            REQUIRE(k_invocation_frame_write_owner_view(call2.get(), 0, &b, other_root, second,
                nullptr, nullptr, 0) == 0);
            REQUIRE(k_invocation_frame_execute(call2.get(), entry(&pointer_identity)) == 0);
        }
        CHECK(k_invocation_view_records() == 2);
        CHECK(k_invocation_view_mask() == bit(first));
        void* node = __k_rtti_view_take(first);
        REQUIRE(node);
        CHECK(k_invocation_view_mask() == bit(first));
        __k_rtti_view_finish(node);
        node = __k_rtti_view_take(second);
        REQUIRE(node);
        CHECK(k_invocation_view_mask() == 0);
        __k_rtti_view_finish(node);
    }

    SECTION("concurrent arm and take keep the table and mask consistent") {
        std::free(root);
        std::atomic<int> failures{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t)
            threads.emplace_back([&] {
                KInvocationStatusValue local{};
                for (int i = 0; i < 200; ++i) {
                    char* object = static_cast<char*>(std::malloc(32));
                    void* slot = object;
                    KInvocationFrame* call = k_invocation_frame_create(plan, nullptr, 8, 8, &local);
                    bool ok = call
                        && k_invocation_frame_write_owner_view(call, 0, &slot, object, object + 8,
                               nullptr, nullptr, 0) == 0
                        && k_invocation_frame_execute(call, entry(&pointer_identity)) == 0;
                    k_invocation_frame_release(call);
                    void* node = ok ? __k_rtti_view_take(object + 8) : nullptr;
                    if (!node) { ++failures; std::free(object); continue; }
                    __k_rtti_view_finish(node);
                }
            });
        for (auto& thread : threads) thread.join();
        CHECK(failures == 0);
        CHECK(k_invocation_view_records() == 0);
        CHECK(k_invocation_view_mask() == 0);
        CHECK(k_invocation_live_frames() == frames);
    }
}

TEST_CASE("K invocation native: virtual owner disposal resolves complete allocation before D1",
          "[rtti-invocation-native][owned-result]") {
    struct Subobject {
        const void* type;
        intptr_t offset;
        const void* vtable;
    };
    struct CastMap {
        uint64_t count;
        Subobject entries[3];
    };
    struct Object {
        const void* primary;
        uint64_t padding;
        const void* secondary;
    } object{};
    KInvocationNominal nominal{};
    const void* primary[]{&nominal, entry(&view_destroy_void)};
    const void* secondary[]{&nominal, entry(&view_destroy_pointer)};
    CastMap map{3, {{&nominal, 0, primary},
                   {&nominal, offsetof(Object, secondary), secondary},
                   {nullptr, offsetof(Object, secondary), secondary}}};
    nominal.cast_map = &map;
    object.primary = primary;
    object.secondary = secondary;
    void* root = nullptr;
    CHECK(__k_invocation_destructor(&object, &root) == entry(&view_destroy_void));
    CHECK(root == &object);
    root = nullptr;
    const void* destructor = __k_invocation_destructor(&object.secondary, &root);
    CHECK(destructor == entry(&view_destroy_pointer));
    CHECK(root == &object);
    // Both are snapshots: D1 may replace the object's vptr before throwing.
    object.secondary = nullptr;
    CHECK(destructor == entry(&view_destroy_pointer));
    CHECK(root == &object);
    CHECK(__k_owner_complete_root(&object.secondary, secondary) == &object);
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
    CHECK(k_invocation_frame_begin_disposal(call.get()) == 1);
    CHECK(k_invocation_frame_begin_disposal(call.get()) == 0);
    auto unused = frame(empty, nullptr, 0, 1);
    CHECK(k_invocation_frame_begin_disposal(unused.get()) == 0);
    CHECK(k_invocation_frame_begin_disposal(nullptr) == 0);
}

TEST_CASE("K invocation native: destroy frames are re-pointed without allocation",
          "[rtti-invocation-native][rearm]") {
    KInvocationStatusValue status{};
    const uint64_t frames = k_invocation_live_frames();
    Recipe returning;
    returning.pointer();
    const auto* pointer_plan = returning.prepare(status);
    REQUIRE(pointer_plan);
    Recipe nothing_returned;
    nothing_returned.pointer();
    nothing_returned.result = {};
    nothing_returned.result.logical = -3;
    nothing_returned.result.attributes = nothing_returned.attributes.get();
    nothing_returned.signature.result_size = nothing_returned.signature.result_alignment = 0;
    const auto* void_plan = nothing_returned.prepare(status);
    REQUIRE(void_plan);
    destroy_count = 0;
    destroy_root = nullptr;
    destroy_throws = false;
    char cells[4];
    auto returned = [](Frame& call) {
        void* value;
        std::memcpy(&value, k_invocation_frame_result_address(call.get()), sizeof(value));
        return value;
    };

    SECTION("one frame serves successive receivers for either result shape") {
        auto value = frame(pointer_plan, nullptr, 8, 8);
        auto none = frame(void_plan, nullptr, 0, 1);
        REQUIRE(k_invocation_frame_write_pointer(value.get(), 0, &cells[0]) == 0);
        REQUIRE(k_invocation_frame_write_pointer(none.get(), 0, &cells[0]) == 0);
        const uint64_t plans = k_invocation_plan_count();
        CHECK(k_invocation_live_frames() == frames + 2);
        k_invocation_fail_allocation_after(0);
        for (size_t i = 0; i < sizeof(cells); ++i) {
            if (i) {
                CHECK(k_invocation_frame_rearm_pointer(value.get(), &cells[i]) == K_INVOCATION_OK);
                CHECK(k_invocation_frame_rearm_pointer(none.get(), &cells[i]) == K_INVOCATION_OK);
            }
            CHECK(k_invocation_frame_execute(value.get(), entry(&view_destroy_pointer)) == 0);
            CHECK(destroy_root == &cells[i]);
            CHECK(returned(value) == &cells[i]);
            destroy_root = nullptr;
            CHECK(k_invocation_frame_execute(none.get(), entry(&view_destroy_void)) == 0);
            CHECK(destroy_root == &cells[i]);
        }
        k_invocation_fail_allocation_after(-1);
        CHECK(destroy_count == 8);
        CHECK(k_invocation_frame_execute(value.get(), entry(&view_destroy_pointer))
              == K_INVOCATION_FRAME);
        CHECK(k_invocation_live_frames() == frames + 2);
        CHECK(k_invocation_plan_count() == plans);
    }

    SECTION("a throwing D1 leaves the frame ready and a rearm continues") {
        auto call = frame(pointer_plan, nullptr, 8, 8);
        REQUIRE(k_invocation_frame_write_pointer(call.get(), 0, &cells[0]) == 0);
        destroy_throws = true;
        CHECK_THROWS_AS(k_invocation_frame_execute(call.get(), entry(&view_destroy_pointer)),
                        std::runtime_error);
        destroy_throws = false;
        CHECK(destroy_count == 1);
        CHECK(destroy_root == &cells[0]);
        k_invocation_fail_allocation_after(0);
        CHECK(k_invocation_frame_rearm_pointer(call.get(), &cells[1]) == K_INVOCATION_OK);
        CHECK(k_invocation_frame_execute(call.get(), entry(&view_destroy_pointer)) == 0);
        CHECK(k_invocation_frame_rearm_pointer(call.get(), &cells[2]) == K_INVOCATION_OK);
        destroy_throws = true;
        CHECK_THROWS_AS(k_invocation_frame_execute(call.get(), entry(&view_destroy_pointer)),
                        std::runtime_error);
        destroy_throws = false;
        CHECK(k_invocation_frame_rearm_pointer(call.get(), &cells[3]) == K_INVOCATION_OK);
        CHECK(k_invocation_frame_execute(call.get(), entry(&view_destroy_pointer)) == 0);
        k_invocation_fail_allocation_after(-1);
        CHECK(destroy_count == 4);
        CHECK(destroy_root == &cells[3]);
        CHECK(k_invocation_live_frames() == frames + 1);
    }

    SECTION("refusals leave a live frame unchanged") {
        auto call = frame(pointer_plan, nullptr, 8, 8);
        CHECK(k_invocation_frame_rearm_pointer(nullptr, &cells[0]) == K_INVOCATION_FRAME);
        CHECK(k_invocation_frame_rearm_pointer(call.get(), nullptr) == K_INVOCATION_FRAME);
        CHECK(k_invocation_frame_execute(call.get(), entry(&view_destroy_pointer))
              == K_INVOCATION_FRAME);
        REQUIRE(__k_invocation_rearm_pointer(call.get(), &cells[0]) == K_INVOCATION_OK);
        REQUIRE(k_invocation_frame_execute(call.get(), entry(&view_destroy_pointer)) == 0);
        CHECK(k_invocation_frame_rearm_pointer(call.get(), nullptr) == K_INVOCATION_FRAME);
        CHECK(k_invocation_frame_execute(call.get(), entry(&view_destroy_pointer))
              == K_INVOCATION_FRAME);
        REQUIRE(k_invocation_frame_begin_disposal(call.get()) == 1);
        CHECK(k_invocation_frame_rearm_pointer(call.get(), &cells[1]) == K_INVOCATION_FRAME);
        CHECK(k_invocation_frame_execute(call.get(), entry(&view_destroy_pointer))
              == K_INVOCATION_FRAME);
        CHECK(destroy_count == 1);
    }

    SECTION("only the one-pointer destroy shape is accepted") {
        Recipe scalar;
        const auto* scalar_plan = scalar.prepare(status);
        REQUIRE(scalar_plan);
        auto integer = frame(scalar_plan, nullptr, 4, 4);
        CHECK(k_invocation_frame_rearm_pointer(integer.get(), &cells[0]) == K_INVOCATION_FRAME);
        Recipe widened;
        widened.pointer();
        widened.result.kind = 1;
        widened.result.bits = 32;
        widened.result.size = widened.result.alignment = 4;
        widened.signature.result_size = widened.signature.result_alignment = 4;
        const auto* widened_plan = widened.prepare(status);
        REQUIRE(widened_plan);
        auto numeric = frame(widened_plan, nullptr, 4, 4);
        CHECK(k_invocation_frame_rearm_pointer(numeric.get(), &cells[0]) == K_INVOCATION_FRAME);
        Recipe pair;
        pair.pointer();
        KInvocationNativeValue second = pair.argument;
        second.logical = 1;
        pair.arguments.count = 2;
        pair.arguments.values[1] = &second;
        const auto* pair_plan = pair.prepare(status);
        REQUIRE(pair_plan);
        auto two = frame(pair_plan, nullptr, 8, 8);
        CHECK(k_invocation_frame_rearm_pointer(two.get(), &cells[0]) == K_INVOCATION_FRAME);
        Recipe owner;
        owner.pointer();
        owner.argument.flags = 64;
        owner.signature.flags = 3;
        const auto* owner_plan = owner.prepare(status);
        REQUIRE(owner_plan);
        auto staged = frame(owner_plan, nullptr, 8, 8);
        void* source = &cells[0];
        REQUIRE(k_invocation_frame_write_owner(staged.get(), 0, &source, &cells[0], &cells[0])
                == 0);
        CHECK(k_invocation_frame_rearm_pointer(staged.get(), &cells[1]) == K_INVOCATION_FRAME);
        REQUIRE(k_invocation_frame_execute(staged.get(), entry(&pointer_identity)) == 0);
        CHECK(source == nullptr);
        CHECK(k_invocation_frame_rearm_pointer(staged.get(), &cells[1]) == K_INVOCATION_FRAME);
    }
    CHECK(k_invocation_live_frames() == frames);
}

TEST_CASE("K invocation native: array prefixes are read at every length width without clamping",
          "[rtti-invocation-native][array-count]") {
    const uint8_t narrow = 200;
    const uint16_t half = 60000;
    const uint32_t word = 4000000000u;
    const uint64_t wide = 5000000000ull;
    CHECK(__k_invocation_array_count(&narrow, 8, 255) == 200);
    CHECK(__k_invocation_array_count(&narrow, 8, 200) == 200);
    CHECK(__k_invocation_array_count(&half, 16, 65535) == 60000);
    CHECK(__k_invocation_array_count(&word, 32, 4294967295ull) == 4000000000ull);
    CHECK(__k_invocation_array_count(&wide, 64, 5000000000ull) == 5000000000ull);
    const uint32_t none = 0;
    CHECK(__k_invocation_array_count(&none, 32, 0) == 0);
}

// Each case aborts in its own child process, so the parent test process is never affected.
static bool array_count_aborts(const void* header, uint32_t bits, uint64_t extent) {
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        struct sigaction action{};
        action.sa_handler = SIG_DFL;
        if (sigemptyset(&action.sa_mask) != 0 || sigaction(SIGABRT, &action, nullptr) != 0) _exit(2);
        rlimit limit{0, 0};
        if (setrlimit(RLIMIT_CORE, &limit) != 0) _exit(2);
        const uint64_t count = __k_invocation_array_count(header, bits, extent);
        _exit(count > extent ? 3 : 0);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}

TEST_CASE("K invocation native: a stored prefix above its extent aborts and is never clamped",
          "[rtti-invocation-native][array-count][array-count-abort]") {
    const uint8_t narrow = 4;
    const uint16_t half = 513;
    const uint32_t word = 7;
    const uint64_t wide = 5000000001ull;
    CHECK(array_count_aborts(&narrow, 8, 3));
    CHECK(array_count_aborts(&half, 16, 512));
    CHECK(array_count_aborts(&word, 32, 6));
    CHECK(array_count_aborts(&wide, 64, 5000000000ull));
    CHECK(array_count_aborts(&word, 32, 0));
    CHECK(array_count_aborts(&word, 24, 100));
    CHECK(array_count_aborts(nullptr, 32, 100));
    // Control: the same child harness must not report an abort for a valid prefix.
    CHECK_FALSE(array_count_aborts(&word, 32, 7));
}

TEST_CASE("K invocation native: wide lanes preserve production GPR and shadow mappings",
          "[rtti-invocation-native][wide][lanes]") {
    const u128 wides[] = {(u128(0xfffffffffffffffbull) << 64) | 1000003ull,
                          u128(0x8000000000000000ull) << 64,
                          (u128(0x7fffffffffffffffull) << 64) | ~0ull, ~u128(0) - 1};
    using V = std::vector<Value>;
    auto p = [](uint64_t v) { return Value{'p', v, 0, 0}; };
    auto w = [](u128 v) { return Value{'w', 0, 0, v}; };
    for (u128 first : wides) {
        for (u128 second : wides) {
            CHECK(call_row("wp", entry(&pad0), V{w(first), p(7)}) == pad0(first, 7));
            CHECK(call_row("ppppwp", entry(&pad4), V{p(1), p(2), p(3), p(4), w(first), p(7)})
                  == pad4(1, 2, 3, 4, first, 7));
            CHECK(call_row("pppppwp", entry(&pad5), V{p(1), p(2), p(3), p(4), p(5), w(first), p(7)})
                  == pad5(1, 2, 3, 4, 5, 0, first, 7));
            CHECK(call_row("ppppppwp", entry(&pad6),
                           V{p(1), p(2), p(3), p(4), p(5), p(6), w(first), p(7)})
                  == pad6(1, 2, 3, 4, 5, 6, first, 7));
            CHECK(call_row("pppwwp", entry(&pad_two), V{p(1), p(2), p(3), w(first), w(second), p(7)})
                  == pad_two(1, 2, 3, first, 0, second, 7));
            CHECK(call_row("dpppppwp", entry(&pad_sse),
                           V{Value{'d', 0, 2.5, 0}, p(1), p(2), p(3), p(4), p(5), w(first), p(7)})
                  == pad_sse(2.5, 1, 2, 3, 4, 5, 0, first, 7));
        }
    }
}

TEST_CASE("K invocation native: padded plans own their carriers and fail allocation cleanly",
          "[rtti-invocation-native][wide][cache][allocation]") {
    KInvocationStatusValue status{};
    const KCallPlan* plan;
    {
        Lanes lanes("pppppwp", 'p');
        plan = lanes.prepare(status);
        REQUIRE(plan);
        const uint64_t frames = k_invocation_live_frames();
        for (int64_t allocation = 0; allocation < 5; ++allocation) {
            k_invocation_fail_allocation_after(allocation);
            const auto* refused = lanes.prepare(status);
            k_invocation_fail_allocation_after(-1);
            CHECK(refused == nullptr);
            CHECK(status.code == K_INVOCATION_ALLOCATION);
            CHECK(k_invocation_live_frames() == frames);
        }
        k_invocation_fail_allocation_after(5);
        const auto* prepared = lanes.prepare(status);
        k_invocation_fail_allocation_after(-1);
        CHECK(prepared == plan);
    }
    Lanes same("pppppwp", 'p');
    const uint64_t plans = k_invocation_plan_count();
    CHECK(same.prepare(status) == plan);
    CHECK(k_invocation_plan_count() == plans);
    Lanes other("ppppwp", 'p');
    CHECK(other.prepare(status) != plan);
    const u128 value = (u128(0x8000000000000000ull) << 64) | 13;
    CHECK(call_row("pppppwp", entry(&pad5),
                   {{'p', 1, 0, 0}, {'p', 2, 0, 0}, {'p', 3, 0, 0}, {'p', 4, 0, 0},
                    {'p', 5, 0, 0}, {'w', 0, 0, value}, {'p', 7, 0, 0}})
          == pad5(1, 2, 3, 4, 5, 0, value, 7));
}

TEST_CASE("K invocation native: wide and callable-pair results preserve canaries",
          "[rtti-invocation-native][wide][result][callable]") {
    KInvocationStatusValue status{};
    Lanes wide("pw", 'w');
    const auto* plan = wide.prepare(status);
    REQUIRE(plan);
    alignas(16) std::array<u128, 3> cells{~u128(0), 0, ~u128(0)};
    auto call = frame(plan, &cells[1], 16, 16);
    const uint64_t a = 5;
    const u128 w = (u128(0x8000000000000000ull) << 64) | 9;
    REQUIRE(k_invocation_frame_write(call.get(), 0, &a, 8) == 0);
    REQUIRE(k_invocation_frame_write(call.get(), 1, &w, 16) == 0);
    REQUIRE(k_invocation_frame_execute(call.get(), entry(&wide_return)) == 0);
    CHECK(cells[1] == w + a);
    CHECK(cells[0] == ~u128(0));
    CHECK(cells[2] == ~u128(0));

    Lanes pair("pp", 'p');
    pair.values[0].kind = 3;
    KInvocationNativeValue first = pair.make('p', -4), second = pair.make('p', -4);
    first.kind = second.kind = 3;
    second.offset = 8;
    Pointers fields;
    fields.count = 2;
    fields.values[0] = &first;
    fields.values[1] = &second;
    pair.result = {};
    pair.result.kind = 4;
    pair.result.size = 16;
    pair.result.alignment = 8;
    pair.result.logical = -3;
    pair.result.attributes = pair.attributes.get();
    pair.result.fields = fields.get();
    pair.signature.result_size = 16;
    pair.signature.result_alignment = 8;
    plan = pair.prepare(status);
    REQUIRE(plan);
    auto pair_call = frame(plan, nullptr, 16, 8);
    int marker = 0;
    const uint64_t b = 0x1234;
    REQUIRE(k_invocation_frame_write_pointer(pair_call.get(), 0, &marker) == 0);
    REQUIRE(k_invocation_frame_write(pair_call.get(), 1, &b, 8) == 0);
    REQUIRE(k_invocation_frame_execute(pair_call.get(), entry(&pair_return)) == 0);
    Pair16 returned;
    std::memcpy(&returned, k_invocation_frame_result_address(pair_call.get()), sizeof returned);
    CHECK(returned.first == &marker);
    CHECK(reinterpret_cast<uintptr_t>(returned.second) == b);

    auto rejects = [&](int code) { CHECK(pair.prepare(status) == nullptr); CHECK(status.code == code); };
    second.offset = 4; rejects(K_INVOCATION_METADATA);
    second.offset = 8; second.kind = 1; rejects(K_INVOCATION_INCOMPLETE_S4);
    second.kind = 3; fields.count = 1; rejects(K_INVOCATION_INCOMPLETE_S4);
    fields.count = 2;
    pair.result.alignment = pair.signature.result_alignment = 16;
    rejects(K_INVOCATION_INCOMPLETE_S4);
    pair.result.alignment = pair.signature.result_alignment = 8;
    pair.values[0] = pair.result;
    pair.values[0].logical = 0;
    rejects(K_INVOCATION_INCOMPLETE_S4);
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
