/*
 * Immutable physical plans and synchronous, aligned K call frames.
 * Copyright 2026 Emilien Kia
 * SPDX-License-Identifier: Apache-2.0
 */
#include "rtti_invocation.h"
#include "runtime_ffi_internal.h"

#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_ARGUMENTS = 65536, MAX_GRAPH_DEPTH = 64, MAX_GRAPH_NODES = 65536,
       MAX_TEXT = 4096 };

typedef struct KPhysicalSlot {
    uint32_t kind, bits, extension;
    size_t size, alignment, offset;
    /* Native indices and backend lanes are deliberately separate. */
    unsigned backend_index;
    bool pad_before;
    /* The callee destroys this by-value owner from entry, including on unwind. */
    bool callee_owner;
} KPhysicalSlot;

struct KCallPlan {
    struct KCallPlan *next;
    char *target, *layout;
    uint32_t revision, convention, count, backend_count, owner_count;
    KPhysicalSlot result;
    KPhysicalSlot *slots;
    ffi_cif cif;
    ffi_type **backend_types;
    ffi_type wide_type, pair_type;
    ffi_type *wide_elements[3], *pair_elements[3];
    size_t slot_bytes, slot_alignment, return_bytes, return_alignment;
};

/* Dynamic-invocation sidecar for a projected plain-struct owner. The native owner is
   still one pointer to the projected view; the complete allocation and the actual
   destructor travel here until the callee's release removes the record. */
typedef struct KViewNode {
    struct KViewNode *next;
    void *view, *root;
    /* Prepared actual-D1 frame (receiver = root), NULL when the complete type is free-only. */
    KInvocationFrame *destroy;
    const void *entry;
    /* Nonzero once published; a serial identifies one record for ever, so a record that
       was taken and replaced by an equal key is never mistaken for the one that was staged. */
    uint64_t serial;
    /* Chained projection: takes over the record keyed by the source pointer. The serial is
       the record observed at staging; it is compared, never dereferenced. */
    bool inherit;
    uint64_t inherit_serial;
    /* Resolved and consumed inside one view_commit critical section only. */
    struct KViewNode *inherited;
} KViewNode;

typedef struct KOwnerSource {
    void **slot;
    void *expected;
    uint32_t index;
    KViewNode *node;
} KOwnerSource;

struct KInvocationFrame {
    const KCallPlan *plan;
    void *raw;
    void **argv;
    KOwnerSource *owners;
    uint32_t owner_registered;
    int32_t failed_index;
    bool committed;
    unsigned char *initialized;
    unsigned char *slots;
    void *backend_result;
    void *result;
    size_t result_size;
    enum { FRAME_UNINITIALIZED, FRAME_CONSTRUCTED, FRAME_HANDED_OFF } state;
};

enum { VIEW_BUCKETS = 64 };

static pthread_mutex_t plan_mutex = PTHREAD_MUTEX_INITIALIZER;
/* Guards only the record lists. It is never held while allocating, calling K, or throwing. */
static pthread_mutex_t view_mutex = PTHREAD_MUTEX_INITIALIZER;
static KViewNode *view_buckets[VIEW_BUCKETS];
static uint32_t view_counts[VIEW_BUCKETS];
static atomic_uint_fast64_t view_records;
static uint64_t view_serial;
/* Bit i is set while bucket i is non-empty. Native non-vtable struct owner releases load
   it (relaxed) and consult the table only on a hit; updates happen under view_mutex. */
_Atomic uint64_t __k_rtti_view_mask;
/* LLVM shadows R9 when an i128 spills with only that integer register left. */
static const uint64_t zero_lane;
static KCallPlan *plans;
static atomic_uint_fast64_t plan_count, live_frames;
static _Thread_local int64_t fail_after = -1;
static _Thread_local int swap_armed;

void k_invocation_fail_allocation_after(int64_t successful_allocations) {
    fail_after = successful_allocations;
}

void k_invocation_swap_before_commit(int32_t armed) {
    swap_armed = armed != 0;
}

static void *allocate(size_t size) {
    if (fail_after == 0) return NULL;
    if (fail_after > 0) --fail_after;
    return calloc(1, size ? size : 1);
}

static bool add(size_t a, size_t b, size_t *out) {
    if (a > SIZE_MAX - b) return false;
    *out = a + b;
    return true;
}

static bool multiply(size_t a, size_t b, size_t *out) {
    if (b && a > SIZE_MAX / b) return false;
    *out = a * b;
    return true;
}

static bool alignment_valid(uint64_t value) {
    return value && value <= SIZE_MAX && !(value & (value - 1));
}

static bool align_up(size_t size, size_t alignment, size_t *out) {
    size_t padded;
    if (!alignment_valid(alignment) || !add(size, alignment - 1, &padded)) return false;
    *out = padded & ~(alignment - 1);
    return true;
}

static void status_set(KInvocationStatusValue *status, int32_t code, int32_t index) {
    if (status) *status = (KInvocationStatusValue){code, index};
}

/* Text is a K char[] including a terminator, not an arbitrary C string. */
static bool text_valid(const KInvocationText *text) {
    if (!text || !text->count || text->count > MAX_TEXT) return false;
    for (uint32_t i = 0; i < text->count; ++i) {
        uint32_t character;
        memcpy(&character, &text->characters[i], sizeof(character));
        if (i + 1 == text->count) return character == 0;
        if (!character || character > 127) return false;
    }
    return false;
}

static bool text_is(const KInvocationText *text, const char *expected) {
    size_t count = strlen(expected);
    if (!text_valid(text) || text->count != count + 1) return false;
    for (size_t i = 0; i < count; ++i)
        if (text->characters[i] != (unsigned char)expected[i]) return false;
    return true;
}

static char *text_copy(const KInvocationText *text) {
    char *copy = allocate(text->count);
    if (copy)
        for (uint32_t i = 0; i < text->count; ++i) copy[i] = (char)text->characters[i];
    return copy;
}

static bool host_supported(const KInvocationNativeSignature *signature) {
#if defined(__linux__) && defined(__x86_64__) && defined(__ELF__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    const bool target = text_is(signature->target, "x86_64-pc-linux-gnu")
        || text_is(signature->target, "x86_64-unknown-linux-gnu")
        || text_is(signature->target, "x86_64-linux-gnu");
    const bool layout = text_is(signature->layout,
        "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128")
        || text_is(signature->layout,
        "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128");
    return target && layout && sizeof(void *) == 8 && sizeof(long) == 8
        && sizeof(ffi_arg) == 8 && sizeof(float) == 4 && sizeof(double) == 8
        && _Alignof(void *) == 8 && _Alignof(double) == 8 && CHAR_BIT == 8;
#else
    (void)signature;
    return false;
#endif
}

typedef struct GraphWalk {
    const KInvocationNativeValue *ancestors[MAX_GRAPH_DEPTH];
    uint32_t nodes;
    bool incomplete, callee_owner;
} GraphWalk;

static bool word_is(const KInvocationText *text, uint32_t start, uint32_t end,
                    const char *word) {
    if (end - start != strlen(word)) return false;
    for (uint32_t i = start; i < end; ++i)
        if (text->characters[i] != (unsigned char)word[i - start]) return false;
    return true;
}

/* An allowlist for diagnostic text, never a source of ABI lowering decisions.
   Numeric kinds/flags/layout remain authoritative, including sret's payload. */
static bool attributes_supported(const KInvocationNativeValue *value) {
    const KInvocationText *text = value->attributes;
    uint32_t position = 0, end = text->count - 1;
    while (position < end) {
        if (text->characters[position] == ' ') { ++position; continue; }
        uint32_t start = position;
        while (position < end && text->characters[position] >= 'a'
               && text->characters[position] <= 'z') ++position;
        bool sret = word_is(text, start, position, "sret");
        bool byval = word_is(text, start, position, "byval");
        bool align = word_is(text, start, position, "align");
        bool numeric = word_is(text, start, position, "dereferenceable")
            || word_is(text, start, position, "dereferenceable_or_null");
        /* The one underscore-bearing supported spelling. */
        if (word_is(text, start, position, "dereferenceable")
            && position < end && text->characters[position] == '_') {
            while (position < end && ((text->characters[position] >= 'a'
                && text->characters[position] <= 'z') || text->characters[position] == '_'))
                ++position;
            numeric = word_is(text, start, position, "dereferenceable_or_null");
        }
        if (sret || byval) {
            if (!(value->flags & (sret ? 1u : 2u))
                || position == end || text->characters[position++] != '(') return false;
            uint32_t contents = position, depth = 1;
            bool quoted = false, escaped = false;
            while (position < end && depth) {
                uint32_t character = text->characters[position++];
                if (quoted) {
                    if (escaped) escaped = false;
                    else if (character == '\\') escaped = true;
                    else if (character == '"') quoted = false;
                } else if (character == '"') quoted = true;
                else if (character == '(') {
                    if (++depth > MAX_GRAPH_DEPTH) return false;
                } else if (character == ')') --depth;
            }
            if (depth || quoted || position == contents + 1) return false;
        } else if (align || numeric) {
            if (position == end || text->characters[position++] != (align ? ' ' : '('))
                return false;
            uint64_t number = 0;
            uint32_t digits = position;
            while (position < end && text->characters[position] >= '0'
                   && text->characters[position] <= '9') {
                uint32_t digit = text->characters[position++] - '0';
                if (number > (UINT64_MAX - digit) / 10) return false;
                number = number * 10 + digit;
            }
            if (digits == position || (align && (!alignment_valid(number)
                || number != value->pointee_alignment))) return false;
            if (numeric && (position == end || text->characters[position++] != ')')) return false;
        } else {
            uint32_t required = 0;
            if (word_is(text, start, position, "signext")) required = 4;
            else if (word_is(text, start, position, "zeroext")) required = 8;
            else if (word_is(text, start, position, "noalias")) required = 32;
            else if (!word_is(text, start, position, "nonnull")
                && !word_is(text, start, position, "noundef")
                && !word_is(text, start, position, "readonly")
                && !word_is(text, start, position, "writeonly")
                && !word_is(text, start, position, "nocapture")) return false;
            if (required && !(value->flags & required)) return false;
        }
        if (position < end && text->characters[position] != ' ') return false;
    }
    return true;
}

static bool pointer_pair(const KInvocationNativeValue *value) {
    if (value->bits || value->size != 16 || value->alignment != 8 || value->extent
        || value->flags || !value->fields || value->fields->count != 2) return false;
    for (uint32_t i = 0; i < 2; ++i) {
        const KInvocationNativeValue *child = value->fields->values[i];
        if (child->kind != 3 || child->bits != 64 || child->size != 8
            || child->alignment != 8 || child->offset != 8u * i || child->flags) return false;
    }
    return true;
}

static int validate_value(const KInvocationNativeValue *value, GraphWalk *walk,
                          unsigned depth, bool result, bool field) {
    if (!value || depth == MAX_GRAPH_DEPTH || ++walk->nodes > MAX_GRAPH_NODES)
        return K_INVOCATION_METADATA;
    for (unsigned i = 0; i < depth; ++i)
        if (walk->ancestors[i] == value) return K_INVOCATION_METADATA;
    walk->ancestors[depth] = value;
    if (value->size > SIZE_MAX || value->alignment > SIZE_MAX
        || value->offset > SIZE_MAX || (value->flags & ~255u)
        || ((value->flags & 12u) == 12u)
        || (field && (value->logical != -4 || value->flags))
        || (result && (value->flags & (1u | 2u | 64u | 128u)))
        || (!field && value->offset) || !text_valid(value->attributes))
        return K_INVOCATION_METADATA;
    if (!attributes_supported(value)) return K_INVOCATION_ABI;
    if (value->flags & 16u) return K_INVOCATION_ABI;
    if ((value->flags & 3u) && value->kind != 3) return K_INVOCATION_METADATA;
    if ((value->flags & (32u | 64u | 128u)) && value->kind != 3) return K_INVOCATION_METADATA;
    if ((value->flags & 12u) && value->kind != 1) return K_INVOCATION_METADATA;
    if ((value->flags & 1u) && (value->flags & 2u)) return K_INVOCATION_METADATA;
    if (value->flags & 3u) {
        if (!alignment_valid(value->pointee_alignment)
            || value->pointee_size > SIZE_MAX) return K_INVOCATION_METADATA;
    } else if (value->pointee_size || value->pointee_alignment) {
        return K_INVOCATION_METADATA;
    }
    uint32_t fields = value->fields ? value->fields->count : 0;
    if (fields > MAX_GRAPH_NODES) return K_INVOCATION_METADATA;
    if (value->kind != 4 && (fields || value->extent)) return K_INVOCATION_METADATA;
    if (value->kind != 0 && !alignment_valid(value->alignment))
        return K_INVOCATION_METADATA;
    switch (value->kind) {
        case 0:
            if (!result || value->bits || value->size || value->alignment || value->flags)
                return K_INVOCATION_METADATA;
            break;
        case 1: {
            if (!value->bits || value->size != ((uint64_t)value->bits + 7u) / 8u)
                return K_INVOCATION_METADATA;
            if (value->bits == 128) {
                if ((value->flags & 12u) || value->alignment != 16) return K_INVOCATION_ABI;
            } else {
                if (value->bits != 1 && value->bits != 8 && value->bits != 16
                    && value->bits != 32 && value->bits != 64) return K_INVOCATION_ABI;
                if (value->alignment != value->size) return K_INVOCATION_METADATA;
            }
            break;
        }
        case 2:
            if ((value->bits != 32 && value->bits != 64)
                || value->size != value->bits / 8 || value->alignment != value->size)
                return K_INVOCATION_METADATA;
            break;
        case 3:
            if (value->bits != 64 || value->size != 8 || value->alignment != 8)
                return K_INVOCATION_METADATA;
            break;
        case 4: {
            if (value->bits || (!result && !field)) return K_INVOCATION_INCOMPLETE_S4;
            if (value->extent && fields != 1) return K_INVOCATION_METADATA;
            size_t end = 0;
            for (uint32_t i = 0; i < fields; ++i) {
                const KInvocationNativeValue *child = value->fields->values[i];
                int code = validate_value(child, walk, depth + 1, false, true);
                if (code) return code;
                if (child->offset < end || child->offset > value->size
                    || child->size > value->size - child->offset) return K_INVOCATION_METADATA;
                end = child->offset + child->size;
            }
            if (value->extent && fields) {
                const KInvocationNativeValue *child = value->fields->values[0];
                size_t total;
                if (!multiply(child->size, value->extent, &total) || total != value->size)
                    return K_INVOCATION_METADATA;
            }
            if (!(result && !field && pointer_pair(value))) walk->incomplete = true;
            break;
        }
        default: return K_INVOCATION_ABI;
    }
    /* Owner cleanup cannot be combined with a receiver projection of the same cell. */
    if ((value->flags & 64u) && (value->flags & 128u)) return K_INVOCATION_METADATA;
    if (value->flags & 2u) walk->incomplete = true;
    if (value->flags & 64u) walk->callee_owner = true;
    return K_INVOCATION_OK;
}

static int validate_signature(const KInvocationNativeSignature *signature,
                              KInvocationStatusValue *status) {
    if (!signature || !text_valid(signature->target) || !text_valid(signature->layout)) {
        status_set(status, K_INVOCATION_METADATA, -1);
        return K_INVOCATION_METADATA;
    }
    if (signature->revision != 1 || signature->convention != 0 || !host_supported(signature)
        || !(signature->flags & 2u) || (signature->flags & ~3u)) {
        status_set(status, K_INVOCATION_ABI, -1);
        return K_INVOCATION_ABI;
    }
    uint32_t count = signature->arguments ? signature->arguments->count : 0;
    if (count > MAX_ARGUMENTS || count > UINT_MAX / 16
        || signature->result_index < -1 || signature->receiver_index < -1
        || signature->body_receiver_index < -1
        || signature->result_index >= (int64_t)count
        || signature->receiver_index >= (int64_t)count
        || signature->body_receiver_index >= (int64_t)count
        || (signature->result_index >= 0
            && signature->result_index == signature->receiver_index)) {
        status_set(status, K_INVOCATION_METADATA, -1);
        return K_INVOCATION_METADATA;
    }
    GraphWalk walk = {0};
    int code = validate_value(signature->result, &walk, 0, true, false);
    if (code || signature->result->logical != -3) {
        status_set(status, code ? code : K_INVOCATION_METADATA, -3);
        return code ? code : K_INVOCATION_METADATA;
    }
    uint32_t logical_count = count - (signature->result_index >= 0) - (signature->receiver_index >= 0);
    /* Bounded automatic bitset avoids fallible allocation before metadata checks. */
    unsigned char seen[MAX_ARGUMENTS / 8] = {0};
    for (uint32_t i = 0; i < count; ++i) {
        const KInvocationNativeValue *value = signature->arguments->values[i];
        code = validate_value(value, &walk, 0, false, false);
        if (!code) {
            if ((int32_t)i == signature->result_index) {
                if (value->logical != -1 || value->kind != 3 || !(value->flags & 1u)
                    || signature->result->kind != 0
                    || value->pointee_size != signature->result_size
                    || value->pointee_alignment != signature->result_alignment)
                    code = K_INVOCATION_METADATA;
            } else if ((int32_t)i == signature->receiver_index) {
                if (value->logical != -2 || value->kind != 3 || (value->flags & 3u))
                    code = K_INVOCATION_METADATA;
            } else if (value->logical < 0 || (uint32_t)value->logical >= logical_count
                       || (value->flags & 1u)) {
                code = K_INVOCATION_METADATA;
            } else {
                unsigned ordinal = (unsigned)value->logical;
                unsigned char mask = (unsigned char)(1u << (ordinal % 8));
                if (seen[ordinal / 8] & mask) code = K_INVOCATION_METADATA;
                seen[ordinal / 8] |= mask;
            }
            if ((int32_t)i == signature->body_receiver_index && value->kind != 3)
                code = K_INVOCATION_METADATA;
            if ((int32_t)i == signature->body_receiver_index
                && (int32_t)i != signature->receiver_index && value->logical != 0)
                code = K_INVOCATION_METADATA;
            if ((value->flags & 128u) && value->kind != 3) code = K_INVOCATION_METADATA;
            if ((value->flags & 128u) && value->logical != -2 && value->logical != 0)
                code = K_INVOCATION_METADATA;
            /* Only a real logical argument cell can be a callee-owned owner cell. */
            if ((value->flags & 64u) && (value->logical < 0 || (value->flags & 3u)))
                code = K_INVOCATION_METADATA;
        }
        if (code) {
            status_set(status, code, i);
            return code;
        }
    }
    if (signature->result_index < 0) {
        if (signature->result_size != signature->result->size
            || signature->result_alignment != signature->result->alignment) code = K_INVOCATION_METADATA;
    } else if (!alignment_valid(signature->result_alignment)
               || signature->result_size > SIZE_MAX) code = K_INVOCATION_METADATA;
    /* The signature summary must agree with the per-argument cleanup flags. */
    if (!code && ((signature->flags & 1u) != 0) != walk.callee_owner)
        code = K_INVOCATION_METADATA;
    if (!code && walk.incomplete) code = K_INVOCATION_INCOMPLETE_S4;
    status_set(status, code, -1);
    return code;
}

static KPhysicalSlot physical(const KInvocationNativeValue *value) {
    return (KPhysicalSlot){value->kind, value->bits, value->flags & 12u,
                          value->size, value->alignment, 0, 0, false,
                          (value->flags & 64u) != 0};
}

static ffi_type *ffi_value(KCallPlan *plan, const KPhysicalSlot *value) {
    switch (value->kind) {
        case 0: return &ffi_type_void;
        case 1:
            if (value->bits == 128) return &plan->wide_type;
            return k_ffi_integer_type(value->bits, (value->extension & 4u) != 0);
        case 2: return k_ffi_float_type(value->bits);
        case 3: return k_ffi_pointer_type();
        case 4: return &plan->pair_type;
        default: return NULL;
    }
}

static bool slot_equal(const KPhysicalSlot *a, const KPhysicalSlot *b) {
    return a->kind == b->kind && a->bits == b->bits && a->extension == b->extension
        && a->size == b->size && a->alignment == b->alignment
        && a->callee_owner == b->callee_owner;
}

static bool plan_equal(const KCallPlan *a, const KCallPlan *b) {
    if (a->revision != b->revision || a->convention != b->convention || a->count != b->count
        || strcmp(a->target, b->target) || strcmp(a->layout, b->layout)
        || !slot_equal(&a->result, &b->result)) return false;
    for (uint32_t i = 0; i < a->count; ++i)
        if (!slot_equal(&a->slots[i], &b->slots[i])) return false;
    return true;
}

static void init_backend_types(KCallPlan *plan) {
    ffi_type *lane = k_ffi_integer_type(64, false), *pointer = k_ffi_pointer_type();
    plan->wide_elements[0] = plan->wide_elements[1] = lane;
    plan->pair_elements[0] = plan->pair_elements[1] = pointer;
    plan->wide_type = (ffi_type){16, 16, FFI_TYPE_STRUCT, plan->wide_elements};
    plan->pair_type = (ffi_type){16, 8, FFI_TYPE_STRUCT, plan->pair_elements};
}

static void destroy_candidate(KCallPlan *plan) {
    if (!plan) return;
    free(plan->target);
    free(plan->layout);
    free(plan->slots);
    free(plan->backend_types);
    free(plan);
}

const KCallPlan *k_invocation_prepare_native(const KInvocationNativeSignature *signature,
                                            KInvocationStatusValue *status) {
    if (validate_signature(signature, status)) return NULL;
    KCallPlan *candidate = allocate(sizeof(*candidate));
    if (!candidate) goto allocation_failure;
    candidate->target = text_copy(signature->target);
    candidate->layout = text_copy(signature->layout);
    candidate->revision = signature->revision;
    candidate->convention = signature->convention;
    candidate->count = signature->arguments ? signature->arguments->count : 0;
    candidate->backend_count = candidate->count;
    init_backend_types(candidate);
    candidate->result = physical(signature->result);
    candidate->slot_alignment = 1;
    candidate->return_alignment = candidate->result.alignment;
    if (candidate->return_alignment < _Alignof(ffi_arg))
        candidate->return_alignment = _Alignof(ffi_arg);
    candidate->return_bytes = candidate->result.size;
    if (candidate->return_bytes < sizeof(ffi_arg)) candidate->return_bytes = sizeof(ffi_arg);
    if (!candidate->target || !candidate->layout) goto candidate_failure;
    if (candidate->count) {
        size_t slots_size, types_size, lanes = candidate->count;
        for (uint32_t i = 0; i < candidate->count; ++i) {
            const KInvocationNativeValue *value = signature->arguments->values[i];
            if (value->kind == 1 && value->bits == 128) ++lanes;
        }
        if (!multiply(candidate->count, sizeof(*candidate->slots), &slots_size)
            || !multiply(lanes, sizeof(*candidate->backend_types), &types_size))
            goto candidate_failure;
        candidate->slots = allocate(slots_size);
        candidate->backend_types = allocate(types_size);
        if (!candidate->slots || !candidate->backend_types) goto candidate_failure;
    }
    unsigned gpr = 0, backend = 0;
    for (uint32_t i = 0; i < candidate->count; ++i) {
        KPhysicalSlot slot = physical(signature->arguments->values[i]);
        if (!align_up(candidate->slot_bytes, slot.alignment, &slot.offset)
            || !add(slot.offset, slot.size, &candidate->slot_bytes)) goto candidate_failure;
        if (slot.alignment > candidate->slot_alignment) candidate->slot_alignment = slot.alignment;
        const bool wide = slot.kind == 1 && slot.bits == 128;
        if (wide && gpr == 5) {
            slot.pad_before = true;
            candidate->backend_types[backend++] = k_ffi_integer_type(64, false);
        }
        slot.backend_index = backend++;
        candidate->slots[i] = slot;
        if (slot.callee_owner) ++candidate->owner_count;
        candidate->backend_types[slot.backend_index] = ffi_value(candidate, &slot);
        if (slot.kind == 1 || slot.kind == 3) gpr += wide ? 2 : 1;
        if (gpr > 6) gpr = 6;
    }
    candidate->backend_count = backend;
    if (k_ffi_prepare_fixed(&candidate->cif, candidate->backend_count,
                            ffi_value(candidate, &candidate->result),
                            candidate->backend_types) != FFI_OK) {
        destroy_candidate(candidate);
        status_set(status, K_INVOCATION_ABI, -1);
        return NULL;
    }
    pthread_mutex_lock(&plan_mutex);
    for (KCallPlan *existing = plans; existing; existing = existing->next) {
        if (plan_equal(existing, candidate)) {
            pthread_mutex_unlock(&plan_mutex);
            destroy_candidate(candidate);
            return existing;
        }
    }
    candidate->next = plans;
    plans = candidate;
    atomic_fetch_add_explicit(&plan_count, 1, memory_order_relaxed);
    pthread_mutex_unlock(&plan_mutex);
    return candidate;

candidate_failure:
    destroy_candidate(candidate);
allocation_failure:
    status_set(status, K_INVOCATION_ALLOCATION, -1);
    return NULL;
}

static unsigned view_bucket(const void *view) {
    return (unsigned)(((uintptr_t)view >> 4) & (VIEW_BUCKETS - 1));
}

/* Caller holds view_mutex. */
static KViewNode *view_find(const void *view) {
    for (KViewNode *node = view_buckets[view_bucket(view)]; node; node = node->next)
        if (node->view == view) return node;
    return NULL;
}

/* Caller holds view_mutex. The bucket bit is raised before it is ever lowered. */
static void view_insert(KViewNode *node) {
    unsigned bucket = view_bucket(node->view);
    node->serial = ++view_serial;
    node->next = view_buckets[bucket];
    view_buckets[bucket] = node;
    if (view_counts[bucket]++ == 0)
        atomic_fetch_or_explicit(&__k_rtti_view_mask, UINT64_C(1) << bucket,
                                 memory_order_seq_cst);
    atomic_fetch_add_explicit(&view_records, 1, memory_order_relaxed);
}

/* Caller holds view_mutex. Unlinks by identity: a chained record briefly shares its key. */
static void view_remove(KViewNode *target) {
    unsigned bucket = view_bucket(target->view);
    KViewNode **link = &view_buckets[bucket];
    while (*link && *link != target) link = &(*link)->next;
    if (!*link) return;
    *link = target->next;
    target->next = NULL;
    if (--view_counts[bucket] == 0)
        atomic_fetch_and_explicit(&__k_rtti_view_mask, ~(UINT64_C(1) << bucket),
                                  memory_order_seq_cst);
    atomic_fetch_sub_explicit(&view_records, 1, memory_order_relaxed);
}

/* Never frees the root: the complete allocation belongs to the owner, not the sidecar. */
static void view_discard(KViewNode *node) {
    if (!node) return;
    k_invocation_frame_release(node->destroy);
    free(node);
}

static unsigned char *align_address(unsigned char *address, size_t alignment) {
    uintptr_t value = (uintptr_t)address;
    return (unsigned char *)((value + alignment - 1) & ~(uintptr_t)(alignment - 1));
}

KInvocationFrame *k_invocation_frame_create(const KCallPlan *plan, void *destination,
                                           uint64_t size, uint64_t alignment,
                                           KInvocationStatusValue *status) {
    status_set(status, K_INVOCATION_FRAME, -1);
    if (!plan || size > SIZE_MAX || !alignment_valid(alignment)
        || size < plan->result.size || alignment < plan->result.alignment
        || (destination && ((uintptr_t)destination & (alignment - 1)))) return NULL;
    size_t bytes = 0, argv_size, owners_size;
    if (!multiply(plan->backend_count, sizeof(void *), &argv_size)
        || !multiply(plan->owner_count, sizeof(KOwnerSource), &owners_size)
        || !add(argv_size, owners_size, &bytes)
        || !add(bytes, plan->count, &bytes)
        || !add(bytes, plan->slot_alignment - 1, &bytes)
        || !add(bytes, plan->slot_bytes, &bytes)
        || !add(bytes, plan->return_alignment - 1, &bytes)
        || !add(bytes, plan->return_bytes, &bytes)
        || (!destination && (!add(bytes, alignment - 1, &bytes)
                             || !add(bytes, size, &bytes)))) {
        status_set(status, K_INVOCATION_ALLOCATION, -1);
        return NULL;
    }
    KInvocationFrame *frame = allocate(sizeof(*frame));
    if (!frame) {
        status_set(status, K_INVOCATION_ALLOCATION, -1);
        return NULL;
    }
    frame->raw = allocate(bytes);
    if (!frame->raw) {
        free(frame);
        status_set(status, K_INVOCATION_ALLOCATION, -1);
        return NULL;
    }
    frame->plan = plan;
    frame->argv = frame->raw;
    /* Registration slots are sized with the plan so staging never allocates. */
    frame->owners = (KOwnerSource *)((unsigned char *)frame->raw + argv_size);
    frame->failed_index = -1;
    frame->initialized = (unsigned char *)frame->raw + argv_size + owners_size;
    frame->slots = align_address(frame->initialized + plan->count, plan->slot_alignment);
    frame->backend_result = align_address(frame->slots + plan->slot_bytes, plan->return_alignment);
    frame->result = destination ? destination
        : align_address((unsigned char *)frame->backend_result + plan->return_bytes, alignment);
    frame->result_size = size;
    for (uint32_t i = 0; i < plan->count; ++i) {
        frame->argv[plan->slots[i].backend_index] = frame->slots + plan->slots[i].offset;
        if (plan->slots[i].pad_before)
            frame->argv[plan->slots[i].backend_index - 1] = (void *)&zero_lane;
    }
    atomic_fetch_add_explicit(&live_frames, 1, memory_order_relaxed);
    status_set(status, K_INVOCATION_OK, -1);
    return frame;
}

int32_t k_invocation_frame_write(KInvocationFrame *frame, uint32_t index,
                                 const void *bytes, uint64_t count) {
    if (!frame || frame->state != FRAME_UNINITIALIZED || index >= frame->plan->count
        || !bytes || count != frame->plan->slots[index].size
        || frame->plan->slots[index].callee_owner) return K_INVOCATION_FRAME;
    memcpy(frame->argv[frame->plan->slots[index].backend_index], bytes, count);
    frame->initialized[index] = 1;
    return K_INVOCATION_OK;
}

int32_t k_invocation_frame_write_pointer(KInvocationFrame *frame, uint32_t index,
                                         const void *pointer) {
    if (!frame || index >= frame->plan->count || frame->plan->slots[index].kind != 3)
        return K_INVOCATION_FRAME;
    return k_invocation_frame_write(frame, index, &pointer, sizeof(pointer));
}

/* Private callers reuse these frames sequentially and supply actual destruction entries. */
int32_t k_invocation_frame_rearm_pointer(KInvocationFrame *frame, const void *pointer) {
    if (!frame || !pointer || frame->state == FRAME_HANDED_OFF || frame->committed
        || frame->owner_registered || frame->plan->owner_count || frame->plan->count != 1
        || frame->plan->slots[0].kind != 3 || frame->plan->slots[0].callee_owner
        || (frame->plan->result.kind != 0 && frame->plan->result.kind != 3))
        return K_INVOCATION_FRAME;
    memcpy(frame->argv[frame->plan->slots[0].backend_index], &pointer, sizeof(pointer));
    frame->initialized[0] = 1;
    frame->state = FRAME_UNINITIALIZED;
    return K_INVOCATION_OK;
}

static bool owner_stageable(const KInvocationFrame *frame, uint32_t index, void **slot) {
    if (!frame || frame->state != FRAME_UNINITIALIZED || frame->committed
        || index >= frame->plan->count || !frame->plan->slots[index].callee_owner
        || frame->initialized[index] || !slot
        || frame->owner_registered >= frame->plan->owner_count) return false;
    for (uint32_t i = 0; i < frame->owner_registered; ++i)
        if (frame->owners[i].slot == slot) return false;
    return true;
}

static void owner_register(KInvocationFrame *frame, uint32_t index, void **slot,
                           void *expected, const void *pointer, KViewNode *node) {
    memcpy(frame->argv[frame->plan->slots[index].backend_index], &pointer, sizeof(pointer));
    frame->initialized[index] = 1;
    frame->owners[frame->owner_registered++] = (KOwnerSource){slot, expected, index, node};
}

/* Stages a by-value owner: only the frame is written, the source slot is untouched. */
int32_t k_invocation_frame_write_owner(KInvocationFrame *frame, uint32_t index,
                                       void **slot, void *expected, const void *pointer) {
    if (!owner_stageable(frame, index, slot)) return K_INVOCATION_FRAME;
    owner_register(frame, index, slot, expected, pointer, NULL);
    return K_INVOCATION_OK;
}

/* A destroy frame is adoptable only when it is fully prepared and unused. */
static bool destroy_frame_ready(const KInvocationFrame *frame, const KInvocationFrame *owner) {
    if (!frame || frame == owner || frame->state != FRAME_UNINITIALIZED || frame->committed
        || frame->plan->owner_count || !frame->plan->count) return false;
    for (uint32_t i = 0; i < frame->plan->count; ++i)
        if (!frame->initialized[i]) return false;
    return true;
}

/* Stages a projected plain-struct owner and its dynamic-only release record. Nothing is
   published: the record is armed by execute after every source is verified. All fallible
   work (allocation, collision and chain checks) happens here, and on any failure the
   caller keeps ownership of `destroy`. */
int32_t k_invocation_frame_write_owner_view(KInvocationFrame *frame, uint32_t index,
                                            void **slot, void *expected, const void *view,
                                            KInvocationFrame *destroy, const void *entry,
                                            int32_t inherit) {
    if (!owner_stageable(frame, index, slot) || !expected || !view) return K_INVOCATION_FRAME;
    if (inherit ? (destroy || entry)
                : (!destroy != !entry || (destroy && !destroy_frame_ready(destroy, frame))))
        return K_INVOCATION_FRAME;
    for (uint32_t i = 0; i < frame->owner_registered; ++i)
        if (frame->owners[i].node && frame->owners[i].node->view == view) return K_INVOCATION_FRAME;
    KViewNode *node = allocate(sizeof(*node));
    if (!node) return K_INVOCATION_ALLOCATION;
    node->view = (void *)view;
    node->root = expected;
    node->destroy = destroy;
    node->entry = entry;
    node->inherit = inherit != 0;
    pthread_mutex_lock(&view_mutex);
    KViewNode *known = view_find(expected), *clash = view_find(view);
    if (known) node->inherit_serial = known->serial;
    pthread_mutex_unlock(&view_mutex);
    /* An early diagnostic only: view_commit re-validates everything under the lock. A
       source that is itself a registered view must chain; any other record at the target
       address would be released by the wrong owner. */
    if ((inherit != 0) != (known != NULL) || (clash && clash != known)) {
        free(node);
        return K_INVOCATION_FRAME;
    }
    owner_register(frame, index, slot, expected, view, node);
    return K_INVOCATION_OK;
}

/* Validates and arms every staged record of one frame in a single critical section.
   Nothing is published unless every record is still consistent with the table: a chained
   record whose source record is gone or was replaced, a record that appeared for a
   non-chained source, or any key collision refuses the whole call with the table untouched
   (the staged nodes stay in the frame and are discarded with it). Once validated, linking
   and rekeying cannot fail, and the bucket bit of a rekeyed key never drops in between.
   Old records are only reached under the lock and freed before it is released. */
static int32_t view_commit(KInvocationFrame *frame) {
    KOwnerSource *rows = frame->owners;
    uint32_t count = frame->owner_registered;
    bool any = false;
    for (uint32_t i = 0; i < count; ++i) any |= rows[i].node != NULL;
    if (!any) return K_INVOCATION_OK;
    int32_t status = K_INVOCATION_OK;
    uint32_t failed = 0;
    pthread_mutex_lock(&view_mutex);
    for (uint32_t i = 0; i < count && status == K_INVOCATION_OK; ++i) {
        KViewNode *node = rows[i].node;
        if (!node) continue;
        KViewNode *known = view_find(rows[i].expected), *clash = view_find(node->view);
        node->inherited = NULL;
        if (node->inherit) {
            if (!known || known->serial != node->inherit_serial) status = K_INVOCATION_SOURCE_CHANGED;
            else node->inherited = known;
        } else if (known) {
            status = K_INVOCATION_SOURCE_CHANGED;
        }
        if (status == K_INVOCATION_OK && clash && clash != node->inherited)
            status = K_INVOCATION_FRAME;
        for (uint32_t j = 0; j < i && status == K_INVOCATION_OK; ++j) {
            const KViewNode *other = rows[j].node;
            if (other && (other->view == node->view || other->view == rows[i].expected
                          || node->view == rows[j].expected
                          || rows[j].expected == rows[i].expected))
                status = K_INVOCATION_FRAME;
        }
        failed = rows[i].index;
    }
    if (status == K_INVOCATION_OK) {
        for (uint32_t i = 0; i < count; ++i) {
            KViewNode *node = rows[i].node, *old;
            if (!node) continue;
            if ((old = node->inherited)) {
                node->root = old->root;
                node->destroy = old->destroy;
                node->entry = old->entry;
                old->destroy = NULL;
            }
            view_insert(node);
            if (old) {
                view_remove(old);
                free(old);
            }
            node->inherited = NULL;
            rows[i].node = NULL;
        }
    }
    pthread_mutex_unlock(&view_mutex);
    if (status != K_INVOCATION_OK) frame->failed_index = (int32_t)failed;
    return status;
}

int32_t k_invocation_frame_failed_index(const KInvocationFrame *frame) {
    return frame ? frame->failed_index : -1;
}

int32_t k_invocation_frame_execute(KInvocationFrame *frame, const void *entry) {
    if (!frame || !entry || frame->state != FRAME_UNINITIALIZED || frame->committed)
        return K_INVOCATION_FRAME;
    for (uint32_t i = 0; i < frame->plan->count; ++i)
        if (!frame->initialized[i]) return K_INVOCATION_FRAME;
    /* Every owner cell is initialized only through write_owner, so these must agree. */
    if (frame->owner_registered != frame->plan->owner_count) return K_INVOCATION_FRAME;
    if (frame->owner_registered) {
        if (swap_armed) {
            swap_armed = 0;
            if (frame->owner_registered >= 2) {
                void **first = frame->owners[0].slot, **second = frame->owners[1].slot;
                void *swapped = *first;
                *first = *second;
                *second = swapped;
            }
        }
        /* Verify every staged source first so a refusal consumes nothing. */
        for (uint32_t i = 0; i < frame->owner_registered; ++i) {
            if (*frame->owners[i].slot != frame->owners[i].expected) {
                frame->failed_index = (int32_t)frame->owners[i].index;
                return K_INVOCATION_SOURCE_CHANGED;
            }
        }
        /* Commit: records are validated and published together before any slot is cleared,
           and stay until a native release takes them. A refusal leaves every slot and the
           table untouched. Nothing fallible lies between the first slot clear and entry. */
        int32_t armed = view_commit(frame);
        if (armed != K_INVOCATION_OK) return armed;
        for (uint32_t i = 0; i < frame->owner_registered; ++i) *frame->owners[i].slot = NULL;
        frame->committed = true;
    }
    /* No mutex, catch, TLS dispatch mutation, or success-shaped fallback here. */
    k_ffi_call_prepared((ffi_cif *)&frame->plan->cif, entry,
                       frame->plan->result.kind ? frame->backend_result : NULL, frame->argv);
    frame->state = FRAME_CONSTRUCTED;
    if (frame->plan->result.kind) {
        if (frame->plan->result.kind == 1 && frame->plan->result.bits == 1) {
            unsigned char boolean;
            memcpy(&boolean, frame->backend_result, 1);
            boolean &= 1u;
            memcpy(frame->result, &boolean, 1);
        } else {
            memcpy(frame->result, frame->backend_result, frame->plan->result.size);
        }
    }
    return K_INVOCATION_OK;
}

void *k_invocation_frame_result_address(KInvocationFrame *frame) {
    return frame ? frame->result : NULL;
}

int32_t k_invocation_frame_begin_disposal(KInvocationFrame *frame) {
    if (!frame || frame->state != FRAME_CONSTRUCTED) return 0;
    frame->state = FRAME_HANDED_OFF;
    return 1;
}

void k_invocation_frame_release(KInvocationFrame *frame) {
    if (!frame) return;
    frame->state = FRAME_HANDED_OFF;
    /* Unarmed records of a refused or failed call; armed ones belong to the table. */
    for (uint32_t i = 0; i < frame->owner_registered; ++i) view_discard(frame->owners[i].node);
    free(frame->raw);
    free(frame);
    atomic_fetch_sub_explicit(&live_frames, 1, memory_order_relaxed);
}

uint64_t k_invocation_plan_count(void) {
    return atomic_load_explicit(&plan_count, memory_order_relaxed);
}

uint64_t k_invocation_live_frames(void) {
    return atomic_load_explicit(&live_frames, memory_order_relaxed);
}

uint64_t k_invocation_view_records(void) {
    return atomic_load_explicit(&view_records, memory_order_relaxed);
}

uint64_t k_invocation_view_mask(void) {
    return atomic_load_explicit(&__k_rtti_view_mask, memory_order_relaxed);
}

/* Native release hooks. take never allocates; run may throw the actual D1 exception;
   finish never throws. The generated helper runs finish on both exits. */
void *__k_rtti_view_take(void *view) {
    pthread_mutex_lock(&view_mutex);
    KViewNode *node = view_find(view);
    if (node) view_remove(node);
    pthread_mutex_unlock(&view_mutex);
    return node;
}

void __k_rtti_view_run(void *record) {
    KViewNode *node = record;
    /* The frame was verified at staging, so only the callee itself can leave it by
       throwing. Any other status is a broken invariant: never free without destruction. */
    if (node->destroy && k_invocation_frame_execute(node->destroy, node->entry) != K_INVOCATION_OK)
        abort();
}

void __k_rtti_view_finish(void *record) {
    KViewNode *node = record;
    free(node->root);
    view_discard(node);
}

int32_t __k_invocation_view_known(const void *view) {
    pthread_mutex_lock(&view_mutex);
    bool known = view_find(view) != NULL;
    pthread_mutex_unlock(&view_mutex);
    return known;
}

int32_t __k_invocation_owner_view(KInvocationFrame *frame, uint32_t index, void **slot,
                                  void *expected, const void *view, KInvocationFrame *destroy,
                                  const void *entry, int32_t inherit) {
    return k_invocation_frame_write_owner_view(frame, index, slot, expected, view, destroy,
                                               entry, inherit);
}

/* Primitive-only K bridges keep status writes independent of C struct passing. */
const void *__k_invocation_prepare(const KInvocationNativeSignature *signature,
                                   int32_t *code, int32_t *index) {
    KInvocationStatusValue status;
    const void *plan = k_invocation_prepare_native(signature, &status);
    if (code) *code = status.code;
    if (index) *index = status.index;
    return plan;
}

void *__k_invocation_frame(const KCallPlan *plan, void *destination,
                           uint64_t size, uint64_t alignment, int32_t *code) {
    KInvocationStatusValue status;
    void *frame = k_invocation_frame_create(plan, destination, size, alignment, &status);
    if (code) *code = status.code;
    return frame;
}

int32_t __k_invocation_write(KInvocationFrame *frame, uint32_t index,
                            const void *bytes, uint64_t size) {
    return k_invocation_frame_write(frame, index, bytes, size);
}

int32_t __k_invocation_pointer(KInvocationFrame *frame, uint32_t index, const void *pointer) {
    return k_invocation_frame_write_pointer(frame, index, pointer);
}

int32_t __k_invocation_rearm_pointer(KInvocationFrame *frame, const void *pointer) {
    return k_invocation_frame_rearm_pointer(frame, pointer);
}

int32_t __k_invocation_owner(KInvocationFrame *frame, uint32_t index, void **slot,
                             void *expected, const void *pointer) {
    return k_invocation_frame_write_owner(frame, index, slot, expected, pointer);
}

int32_t __k_invocation_failed_index(KInvocationFrame *frame) {
    return k_invocation_frame_failed_index(frame);
}

int32_t __k_invocation_execute(KInvocationFrame *frame, const void *entry) {
    return k_invocation_frame_execute(frame, entry);
}

void *__k_invocation_result(KInvocationFrame *frame) {
    return k_invocation_frame_result_address(frame);
}

int32_t __k_invocation_begin_disposal(KInvocationFrame *frame) {
    return k_invocation_frame_begin_disposal(frame);
}

void __k_invocation_release(KInvocationFrame *frame) {
    k_invocation_frame_release(frame);
}

void __k_invocation_free(void *pointer) {
    free(pointer);
}

void __k_invocation_require(int32_t code) {
    if (code != K_INVOCATION_OK) abort();
}

/* The stored prefix of a sized array is trusted only up to its static extent; a corrupted
   header is an invariant failure, never clamped, because disposal would walk foreign memory. */
uint64_t __k_invocation_array_count(const void *header, uint32_t bits, uint64_t extent) {
    uint64_t count = 0;
    if (!header) abort();
    switch (bits) {
    case 8: { uint8_t value; memcpy(&value, header, sizeof(value)); count = value; break; }
    case 16: { uint16_t value; memcpy(&value, header, sizeof(value)); count = value; break; }
    case 32: { uint32_t value; memcpy(&value, header, sizeof(value)); count = value; break; }
    case 64: { uint64_t value; memcpy(&value, header, sizeof(value)); count = value; break; }
    default: abort();
    }
    if (count > extent) abort();
    return count;
}
