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
/* Reuses a live, sequentially held one-pointer frame after return or throw, without allocation.
 * Requires no owner cells, a void/pointer result and a non-null receiver. A handed-off
 * frame is refused unchanged. The caller supplies actual destruction entries; the physical
 * plan cannot distinguish a destructor from another function with the same shape. */
int32_t k_invocation_frame_rearm_pointer(KInvocationFrame *frame, const void *pointer);
/* Stages a callee-owned cell: records the source slot, never clears it. */
int32_t k_invocation_frame_write_owner(KInvocationFrame *frame, uint32_t native_index,
                                       void **slot, void *expected, const void *pointer);
/* Stages a projected plain-struct owner: `view` is the address handed to the callee, `expected`
 * the source slot value (the complete allocation). Records the dynamic-only release data that
 * the callee's native release consumes, but publishes it only inside execute's commit.
 * `destroy` is a prepared, unused actual-D1 frame (receiver = `expected`) adopted on success
 * only, or NULL when the complete type is free-only. `inherit` chains the record already keyed
 * by `expected` (it must exist; `destroy`/`entry` must then be NULL); the chained record is
 * identified by a serial, so execute refuses with K_INVOCATION_SOURCE_CHANGED when it is gone
 * or was replaced after staging. Execute validates the whole table state of every staged
 * record under one lock before arming any of them: a changed chain or non-chained source is
 * K_INVOCATION_SOURCE_CHANGED, a key collision K_INVOCATION_FRAME, and in both cases no
 * record is armed and no source slot is cleared. */
int32_t k_invocation_frame_write_owner_view(KInvocationFrame *frame, uint32_t native_index,
                                            void **slot, void *expected, const void *view,
                                            KInvocationFrame *destroy, const void *entry,
                                            int32_t inherit);
/* Native index that made the last execute refuse (SOURCE_CHANGED, or a release-record
 * collision), else -1. */
int32_t k_invocation_frame_failed_index(const KInvocationFrame *frame);
int32_t k_invocation_frame_execute(KInvocationFrame *frame, const void *entry);
void *k_invocation_frame_result_address(KInvocationFrame *frame);
/* Ends a constructed result's lifetime once, before running its destructor. */
int32_t k_invocation_frame_begin_disposal(KInvocationFrame *frame);
void k_invocation_frame_release(KInvocationFrame *frame);

/* Cold virtual-owner unwind lookup. saved_vtable was captured before D1 changed
 * the object's dispatch state; no invocation frame or allocation is involved. */
void *__k_owner_complete_root(const void *object, const void *saved_vtable);

/* Non-allocating owner-result disposal primitives. An already prepared cleanup
 * frame cannot refuse execution; a violation must not silently skip destruction. */
void __k_invocation_free(void *pointer);
void __k_invocation_require(int32_t code);
/* Resolve both before D1 can replace vptrs or throw. The entry uses the universal
 * virtual destructor ABI; root identifies the complete allocation even on unwind. */
const void *__k_invocation_destructor(const void *object, void **root);

/* Private test diagnostics. Published plans are never reset or freed. */
uint64_t k_invocation_plan_count(void);
uint64_t k_invocation_live_frames(void);
/* Release records currently published, and the 64-bit non-empty bucket mask. */
uint64_t k_invocation_view_records(void);
uint64_t k_invocation_view_mask(void);
/* Thread-local, -1 disables; zero fails the next allocation. */
void k_invocation_fail_allocation_after(int64_t successful_allocations);
/* Thread-local, one-shot: when armed, the next owner commit with at least two staged
 * sources first swaps the contents of the first two source slots (source-change probe). */
void k_invocation_swap_before_commit(int32_t armed);

/* The release-record mask (`__k_rtti_view_mask`, a C11 atomic uint64) is read by native
 * non-vtable struct owner releases; see k_invocation_view_mask(). Modules whose records
 * are live must stay loaded: a record keeps the actual D1 entry address of its image. */
/* Native owner-release hooks, emitted by the compiler; never reflected target calls. */
void *__k_rtti_view_take(void *view);
void __k_rtti_view_run(void *node);
void __k_rtti_view_finish(void *node);
int32_t __k_invocation_view_known(const void *view);
int32_t __k_invocation_owner_view(KInvocationFrame *frame, uint32_t index, void **slot,
                                  void *expected, const void *view, KInvocationFrame *destroy,
                                  const void *entry, int32_t inherit);
int32_t __k_invocation_rearm_pointer(KInvocationFrame *frame, const void *pointer);
uint64_t __k_invocation_array_count(const void *header, uint32_t bits, uint64_t extent);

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
