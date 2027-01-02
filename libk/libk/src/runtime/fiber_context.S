/*
 * K Language runtime — assembly fiber context switch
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

/*
 * See fiber_context.h for the saved frame layout.  Both frames of a switch have
 * the same layout, so the unwind information stays valid across the stack
 * pointer change.
 *
 * In k_context_entry the unwind region starts one instruction before the
 * symbol: unwinders look up "return address - 1" for a frame about to return
 * there.  Its undefined return address ends backtraces and exception unwinding.
 */

#include "fiber_context.h"

#if K_FIBER_HAVE_ASM_CONTEXT && defined(__x86_64__)

/* _CET_ENDBR and, with -fcf-protection, the property note keeping libk
 * compatible with IBT and shadow stacks (the ucontext backend is then used). */
#include <cet.h>

    .text

    .p2align 4
    .globl  k_context_switch
    .hidden k_context_switch
    .type   k_context_switch, @function
k_context_switch:                       /* rdi = save_sp, rsi = load_sp */
    .cfi_startproc
    _CET_ENDBR
    pushq   %rbp
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %rbp, 0
    pushq   %rbx
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %rbx, 0
    pushq   %r12
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r12, 0
    pushq   %r13
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r13, 0
    pushq   %r14
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r14, 0
    pushq   %r15
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r15, 0
    subq    $8, %rsp
    .cfi_adjust_cfa_offset 8
    stmxcsr (%rsp)
    fnstcw  4(%rsp)

    movq    %rsp, (%rdi)
    movq    %rsi, %rsp

    ldmxcsr (%rsp)
    fldcw   4(%rsp)
    addq    $8, %rsp
    .cfi_adjust_cfa_offset -8
    popq    %r15
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r15
    popq    %r14
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r14
    popq    %r13
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r13
    popq    %r12
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r12
    popq    %rbx
    .cfi_adjust_cfa_offset -8
    .cfi_restore %rbx
    popq    %rbp
    .cfi_adjust_cfa_offset -8
    .cfi_restore %rbp
    ret
    .cfi_endproc
    .size   k_context_switch, . - k_context_switch

    .p2align 4
    .cfi_startproc
    .cfi_undefined %rip
    nop
    .globl  k_context_entry
    .hidden k_context_entry
    .type   k_context_entry, @function
k_context_entry:                        /* rsp is 16-byte aligned */
    call    *%r12
    ud2
    .cfi_endproc
    .size   k_context_entry, . - k_context_entry

#elif K_FIBER_HAVE_ASM_CONTEXT && defined(__aarch64__)

    .text

    .p2align 4
    .globl  k_context_switch
    .hidden k_context_switch
    .type   k_context_switch, %function
k_context_switch:                       /* x0 = save_sp, x1 = load_sp */
    .cfi_startproc
    hint    #34                         /* bti c */
    sub     sp, sp, #176
    .cfi_adjust_cfa_offset 176
    stp     x29, x30, [sp, #0]
    .cfi_rel_offset x29, 0
    .cfi_rel_offset x30, 8
    stp     x19, x20, [sp, #16]
    .cfi_rel_offset x19, 16
    .cfi_rel_offset x20, 24
    stp     x21, x22, [sp, #32]
    .cfi_rel_offset x21, 32
    .cfi_rel_offset x22, 40
    stp     x23, x24, [sp, #48]
    .cfi_rel_offset x23, 48
    .cfi_rel_offset x24, 56
    stp     x25, x26, [sp, #64]
    .cfi_rel_offset x25, 64
    .cfi_rel_offset x26, 72
    stp     x27, x28, [sp, #80]
    .cfi_rel_offset x27, 80
    .cfi_rel_offset x28, 88
    stp     d8, d9, [sp, #96]
    .cfi_rel_offset d8, 96
    .cfi_rel_offset d9, 104
    stp     d10, d11, [sp, #112]
    .cfi_rel_offset d10, 112
    .cfi_rel_offset d11, 120
    stp     d12, d13, [sp, #128]
    .cfi_rel_offset d12, 128
    .cfi_rel_offset d13, 136
    stp     d14, d15, [sp, #144]
    .cfi_rel_offset d14, 144
    .cfi_rel_offset d15, 152
    mrs     x9, fpcr
    str     x9, [sp, #160]

    mov     x10, sp
    str     x10, [x0]
    mov     sp, x1

    ldr     x10, [sp, #160]
    cmp     x10, x9
    b.eq    1f
    msr     fpcr, x10                   /* costly on some cores */
1:
    ldp     d14, d15, [sp, #144]
    ldp     d12, d13, [sp, #128]
    ldp     d10, d11, [sp, #112]
    ldp     d8, d9, [sp, #96]
    ldp     x27, x28, [sp, #80]
    ldp     x25, x26, [sp, #64]
    ldp     x23, x24, [sp, #48]
    ldp     x21, x22, [sp, #32]
    ldp     x19, x20, [sp, #16]
    ldp     x29, x30, [sp, #0]
    .cfi_restore d14
    .cfi_restore d15
    .cfi_restore d12
    .cfi_restore d13
    .cfi_restore d10
    .cfi_restore d11
    .cfi_restore d8
    .cfi_restore d9
    .cfi_restore x27
    .cfi_restore x28
    .cfi_restore x25
    .cfi_restore x26
    .cfi_restore x23
    .cfi_restore x24
    .cfi_restore x21
    .cfi_restore x22
    .cfi_restore x19
    .cfi_restore x20
    .cfi_restore x29
    .cfi_restore x30
    add     sp, sp, #176
    .cfi_adjust_cfa_offset -176
    ret
    .cfi_endproc
    .size   k_context_switch, . - k_context_switch

    .p2align 4
    .cfi_startproc
    .cfi_undefined x30
    nop
    .globl  k_context_entry
    .hidden k_context_entry
    .type   k_context_entry, %function
k_context_entry:
    blr     x19
    brk     #0
    .cfi_endproc
    .size   k_context_entry, . - k_context_entry

/* Keep the protections the rest of libk is built with (BTI 1, PAC 2, GCS 4). */
#if defined(__ARM_FEATURE_BTI_DEFAULT)
#define K_FEATURE_BTI 1
#else
#define K_FEATURE_BTI 0
#endif
#if defined(__ARM_FEATURE_PAC_DEFAULT)
#define K_FEATURE_PAC 2
#else
#define K_FEATURE_PAC 0
#endif
#if defined(__ARM_FEATURE_GCS_DEFAULT)
#define K_FEATURE_GCS 4
#else
#define K_FEATURE_GCS 0
#endif
#if K_FEATURE_BTI | K_FEATURE_PAC | K_FEATURE_GCS
    .pushsection .note.gnu.property, "a"
    .p2align 3
    .long   4                           /* name size */
    .long   16                          /* descriptor size */
    .long   5                           /* NT_GNU_PROPERTY_TYPE_0 */
    .asciz  "GNU"
    .long   0xc0000000                  /* GNU_PROPERTY_AARCH64_FEATURE_1_AND */
    .long   4
    .long   K_FEATURE_BTI | K_FEATURE_PAC | K_FEATURE_GCS
    .long   0
    .popsection
#endif

#endif

#if defined(__linux__)
    .section .note.GNU-stack, "", %progbits     /* no executable stack */
#endif
