/*
 * Shared transport primitives, not a public foreign-call contract.
 * Copyright 2026 Emilien Kia
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef K_RUNTIME_FFI_INTERNAL_H
#define K_RUNTIME_FFI_INTERNAL_H

#include <ffi.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

ffi_type *k_ffi_integer_type(unsigned bits, bool sign_extend);
ffi_type *k_ffi_float_type(unsigned bits);
ffi_type *k_ffi_pointer_type(void);
ffi_status k_ffi_prepare_fixed(ffi_cif *cif, unsigned count,
                               ffi_type *result, ffi_type **arguments);
/* Deliberately unwind-capable. Each public/private plane owns its policy. */
void k_ffi_call_prepared(ffi_cif *cif, const void *entry, void *result, void **arguments);

#ifdef __cplusplus
}
#endif
#endif
