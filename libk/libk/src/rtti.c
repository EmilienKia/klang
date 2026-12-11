/*
 * K Language standard library — RTTI C runtime helpers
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

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "runtime/rtti_invocation.h"

/**
 * __k_object_get_class — Extract the RTTI Class reference from an object.
 *
 * In K, every class instance starts with a vptr (field 0) that points to its
 * vtable.  The vtable's slot 0 contains a pointer to the RTTI global, which
 * is a genuine ::k::Class instance.
 *
 * In K's runtime model, all references and views are materialized as void*.
 * This function dereferences the vptr chain and returns the ::k::Class pointer.
 *
 * @param obj  Pointer to the K object (the 'this' reference, passed as void*).
 * @return     Pointer to the ::k::Class instance (RTTI global).
 */
void* __k_object_get_class(void* obj) {
    /* obj -> field 0 = vptr (pointer to vtable) */
    void** vptr = *(void***)obj;
    /* vtable slot 0 = pointer to RTTI global (::k::Class instance) */
    return vptr[0];
}

/**
 * __k_annotation_get_type — Extract the RTTI AnnotationType reference from an annotation.
 *
 * In K, every annotation instance starts with a vptr (field 0) that points to
 * its vtable.  The vtable's slot 0 contains a pointer to the RTTI global, which
 * is a genuine ::k::AnnotationType instance.
 *
 * @param ann  Pointer to the K annotation instance (the 'this' reference, passed as void*).
 * @return     Pointer to the ::k::AnnotationType instance (RTTI global).
 */
void* __k_annotation_get_type(void* ann) {
    /* ann -> field 0 = vptr (pointer to vtable) */
    void** vptr = *(void***)ann;
    /* vtable slot 0 = pointer to RTTI global (::k::AnnotationType instance) */
    return vptr[0];
}

/**
 * __k_class_get_functions — Extract the functions array from a Class RTTI global.
 *
 * In the RTTI struct layout, the functions array is stored at field index 12
 * (after the 4 vptrs, name, fullName, bases, nested, enclosing, flags,
 * annotations, and the private dynamic-cast map).
 * The struct layout is:
 *   { ptr vptr, ptr vptr_at, ptr vptr_ti, ptr vptr_obj, ptr name, ptr fullName,
 *     ptr bases, ptr nested, ptr enclosing, i32 flags, ptr annotations,
 *     ptr castMap, ptr functions, ptr constructors, ptr semanticType }
 *
 * IMPORTANT: this function takes a Class& (not AggregateType&) so that the K
 * compiler passes a pointer to the START of the RTTI struct, without any
 * base-class pointer adjustment.  If we used AggregateType&, the pointer
 * would be shifted by +8 bytes to the AggregateType sub-object, making the
 * helper read the wrong field.
 *
 * On 64-bit systems, fields 0-8 are ptrs (72 bytes), field 9 is i32 with
 * 4 bytes of padding (total 8 bytes), and fields 10-14 are ptrs.
 *
 * @param rtti  Pointer to the Class RTTI global (start of struct).
 * @return      Pointer to the functions K-array (Function?[]?), or null.
 */
void* __k_class_get_functions(void* rtti) {
    if (!rtti) return (void*)0;
    void** fields = (void**)rtti;
    /* Field 12 = functions (after the cast map at field 11). */
    return fields[12];
}

/**
 * __k_iface_get_functions — Extract the functions array from an Interface RTTI global.
 *
 * Same logic and layout as __k_class_get_functions, but declared separately
 * so that the K extern signature takes Interface& (avoiding AggregateType&
 * pointer adjustment).
 *
 * @param rtti  Pointer to the Interface RTTI global (start of struct).
 * @return      Pointer to the functions K-array (Function?[]?), or null.
 */
void* __k_iface_get_functions(void* rtti) {
    if (!rtti) return (void*)0;
    void** fields = (void**)rtti;
    return fields[12];
}

/* ABI 3 appends the exact semantic graph after the existing aggregate fields.
   Class and Interface share the flattened record, including the ctor slot. */
const void* __k_class_get_semantic_type(const void* rtti) {
    return rtti ? ((const void* const*)rtti)[14] : NULL;
}

const void* __k_iface_get_semantic_type(const void* rtti) {
    return __k_class_get_semantic_type(rtti);
}

/**
 * __k_class_get_constructors — Extract the constructors array from a Class RTTI global.
 *
 * In the RTTI struct layout, the constructors array is stored at field index 13
 * (after the private dynamic-cast map and functions).
 * The struct layout is:
 *   { ptr vptr, ptr vptr_at, ptr vptr_ti, ptr vptr_obj, ptr name, ptr fullName,
 *     ptr bases, ptr nested, ptr enclosing, i32 flags, ptr annotations,
 *     ptr castMap, ptr functions, ptr constructors, ptr semanticType }
 *
 * IMPORTANT: this function takes a Class& (not AggregateType&) so that the K
 * compiler passes a pointer to the START of the RTTI struct, without any
 * base-class pointer adjustment.
 *
 * @param rtti  Pointer to the Class RTTI global (start of struct).
 * @return      Pointer to the constructors K-array (Constructor?[]?), or null.
 */
void* __k_class_get_constructors(void* rtti) {
    if (!rtti) return (void*)0;
    void** fields = (void**)rtti;
    /* Field 13 = constructors (after functions at field 12). */
    return fields[13];
}

typedef struct {
    void* type_info;
    intptr_t offset;
    void* vtable;
} k_cast_subobject;

typedef struct {
    uint64_t count;
    k_cast_subobject entries[];
} k_cast_map;

void *__k_owner_complete_root(const void *object, const void *saved_vtable) {
    const void *const *vtable = saved_vtable;
    const void *nominal = vtable ? vtable[0] : NULL;
    const k_cast_map *map = nominal ? ((const void *const *)nominal)[11] : NULL;
    const k_cast_subobject *source = NULL;
    if (map) {
        for (uint64_t i = 0; i < map->count; ++i) {
            const k_cast_subobject *entry = &map->entries[i];
            if (entry->vtable == vtable) {
                if (source && source->offset != entry->offset) abort();
                source = entry;
            }
        }
    }
    if (!source) abort();
    return (char *)object - source->offset;
}

const void *__k_invocation_destructor(const void *object, void **root) {
    const void *const *vtable = __k_invocation_load_pointer(object);
    if (!vtable || !vtable[1] || !root) abort();
    *root = __k_owner_complete_root(object, vtable);
    return vtable[1];
}

/**
 * Find a compatible target subobject using the dynamic type's compiler-emitted
 * cast map. Each entry records the RTTI identity, object offset, and concrete
 * subobject vtable. The vtable check distinguishes same-typed subobjects when
 * the source object contains the type more than once. Field 11 is the map in
 * both the class/interface RTTI schema and the distinct AnnotationType schema;
 * AnnotationType keeps its functions placeholder at field 12.
 */
void* __k_dynamic_cast_adjust(void* object, void* source_type, void* target_type) {
    if (!object || !source_type || !target_type) return (void*)0;

    void** source_vtable = *(void***)object;
    if (!source_vtable) return (void*)0;
    void* actual_type = source_vtable[0];
    if (!actual_type) return (void*)0;

    const k_cast_map* map = (const k_cast_map*)((void**)actual_type)[11];
    if (!map) return (void*)0;

    const k_cast_subobject* source = NULL;
    const k_cast_subobject* target = NULL;
    for (uint64_t i = 0; i < map->count; ++i) {
        const k_cast_subobject* entry = &map->entries[i];
        if (entry->type_info == source_type && entry->vtable == source_vtable) {
            /* Duplicate metadata for one physical subobject is harmless. */
            if (source && source->offset != entry->offset) return (void*)0;
            source = entry;
        }
        if (entry->type_info == target_type) {
            /* Repeated metadata at one location is one physical subobject. */
            if (target && target->offset != entry->offset) return (void*)0;
            target = entry;
        }
    }
    if (!source || !target) return (void*)0;

    return (void*)((char*)object - source->offset + target->offset);
}

/* ABI 3 flattened nominal record. Type.nominal addresses type_info_vptr, not
   the complete record. Keep normalization in one named, layout-tested helper. */
typedef KInvocationNominal k_nominal_abi3;

void *__k_invocation_load_pointer(const void *slot) {
    void *pointer = NULL;
    if (slot) memcpy(&pointer, slot, sizeof(pointer));
    return pointer;
}

void __k_invocation_store_pointer(void *slot, const void *value) {
    if (slot) memcpy(slot, &value, sizeof(value));
}

const void *__k_invocation_vtable(const void *object) {
    return __k_invocation_load_pointer(object);
}

const void *__k_invocation_dynamic_type(const void *object) {
    if (!object || !__k_invocation_vtable(object)) return NULL;
    const void *nominal = __k_object_get_class((void *)object);
    return nominal ? __k_class_get_semantic_type(nominal) : NULL;
}

void *__k_invocation_project_step(void *object, int64_t offset, int32_t load) {
    if (!object) return NULL;
    uintptr_t address = (uintptr_t)object;
    if (offset >= 0) {
        if ((uint64_t)offset > UINTPTR_MAX - address) return NULL;
        address += (uintptr_t)offset;
    } else {
        uint64_t magnitude = (uint64_t)(-(offset + 1)) + 1;
        if (magnitude > address) return NULL;
        address -= magnitude;
    }
    return load ? __k_invocation_load_pointer((const void *)address) : (void *)address;
}

void *__k_invocation_cast_nominal(void *object, const void *source, const void *target) {
    const size_t adjustment = offsetof(k_nominal_abi3, type_info_vptr);
    if (!source || !target || (uintptr_t)source < adjustment || (uintptr_t)target < adjustment)
        return NULL;
    return __k_dynamic_cast_adjust(object, (char *)source - adjustment, (char *)target - adjustment);
}


/* ────────────────────────────────────────────────────────────────────────────
 * Per-thread exception dispatch state
 * ────────────────────────────────────────────────────────────────────────────
 *
 * While an exception is propagating, the generated code needs to know the
 * typeinfo chain of the exception being thrown so that each catch clause can
 * decide whether it matches (K performs its own type matching in the landing
 * pad rather than relying on the C++ type tables).
 *
 * This state MUST be per-thread: two threads throwing concurrently would
 * otherwise overwrite each other's chain.  It must also live in exactly ONE
 * place for the whole process: when the throw happens in libk.so and the catch
 * in another module (or in JIT-compiled code) both sides have to observe the
 * same slot.
 *
 * The slots are therefore defined here, once, and reached through accessor
 * functions.  Generated code calls the accessor instead of referencing a
 * `thread_local` symbol directly, which keeps it free of TLS relocations — the
 * ORC JIT cannot resolve those against a shared library.
 */

static __thread void* k_thrown_typeinfo_chain_slot = (void*)0;
static __thread void* k_thrown_typeinfo_slot       = (void*)0;

/**
 * @return Address of the calling thread's "typeinfo chain of the exception
 *         being thrown" slot.  Never null.
 */
void** __k_thrown_typeinfo_chain_addr(void) {
    return &k_thrown_typeinfo_chain_slot;
}

/**
 * @return Address of the calling thread's "typeinfo of the exception being
 *         thrown" slot.  Never null.
 */
void** __k_thrown_typeinfo_addr(void) {
    return &k_thrown_typeinfo_slot;
}
