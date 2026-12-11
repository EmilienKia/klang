/*
 * Private ABI-3 native metadata mirrors and data-only K invocation transport.
 * Copyright 2026 Emilien Kia
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef K_RTTI_INVOCATION_H
#define K_RTTI_INVOCATION_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KInvocationText {
    uint32_t count;
    uint32_t characters[];
} KInvocationText;

typedef struct KInvocationPointers {
    uint32_t count;
    const void *values[];
} KInvocationPointers;

typedef struct KInvocationNativeValue {
    uint32_t kind, bits;
    uint64_t size, alignment;
    const void *semantic;
    int32_t logical;
    uint32_t flags;
    uint64_t pointee_size, pointee_alignment;
    const KInvocationText *attributes;
    uint64_t offset;
    const KInvocationPointers *fields;
    uint64_t extent;
} KInvocationNativeValue;

typedef struct KInvocationNativeSignature {
    uint32_t revision, convention;
    const KInvocationText *target, *layout;
    const KInvocationNativeValue *result;
    const KInvocationPointers *arguments;
    int32_t result_index, receiver_index;
    uint64_t result_size, result_alignment;
    uint32_t flags;
    int32_t body_receiver_index;
} KInvocationNativeSignature;

typedef struct KInvocationNominal {
    const void *primary_vptr, *aggregate_vptr, *type_info_vptr, *object_vptr;
    const void *name, *full_name, *bases, *nested, *enclosing;
    uint32_t flags;
    const void *annotations, *cast_map, *functions, *constructors, *semantic;
} KInvocationNominal;

enum KInvocationStatus {
    K_INVOCATION_OK = 0,
    K_INVOCATION_METADATA = 1,
    K_INVOCATION_ABI = 2,
    K_INVOCATION_INCOMPLETE_S4 = 3,
    K_INVOCATION_ALLOCATION = 4,
    K_INVOCATION_FRAME = 5,
    K_INVOCATION_SOURCE_CHANGED = 6
};

typedef struct KInvocationStatusValue {
    int32_t code;
    int32_t index;
} KInvocationStatusValue;

typedef struct KCallPlan KCallPlan;
typedef struct KInvocationFrame KInvocationFrame;

const KCallPlan *k_invocation_prepare_native(const KInvocationNativeSignature *signature,
                                            KInvocationStatusValue *status);
KInvocationFrame *k_invocation_frame_create(const KCallPlan *plan, void *destination,
                                           uint64_t size, uint64_t alignment,
                                           KInvocationStatusValue *status);
int32_t k_invocation_frame_write(KInvocationFrame *frame, uint32_t native_index,
                                 const void *bytes, uint64_t count);
int32_t k_invocation_frame_write_pointer(KInvocationFrame *frame, uint32_t native_index,
                                         const void *pointer);
int32_t k_invocation_frame_execute(KInvocationFrame *frame, const void *entry);
void *k_invocation_frame_result_address(KInvocationFrame *frame);
/* Ends a constructed result's lifetime once, before running its destructor. */
int32_t k_invocation_frame_begin_disposal(KInvocationFrame *frame);
void k_invocation_frame_release(KInvocationFrame *frame);

/* Private test diagnostics. Published plans are never reset or freed. */
uint64_t k_invocation_plan_count(void);
uint64_t k_invocation_live_frames(void);
/* Thread-local, -1 disables; zero fails the next allocation. */
void k_invocation_fail_allocation_after(int64_t successful_allocations);

/* Erased binding/metadata helpers, never reflected target calls. */
void *__k_invocation_load_pointer(const void *slot);
void __k_invocation_store_pointer(void *slot, const void *value);
const void *__k_invocation_vtable(const void *object);
const void *__k_invocation_dynamic_type(const void *object);
void *__k_invocation_project_step(void *object, int64_t offset, int32_t load);
void *__k_invocation_cast_nominal(void *object, const void *source, const void *target);

#ifdef __cplusplus
}
#endif
#endif
