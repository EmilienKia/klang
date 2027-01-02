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
 * Private to fiber_runtime.c.  A suspended context is the stack pointer of a
 * frame pushed on its own stack, holding the callee-saved state of the psABI:
 *
 *   x86_64 (64 bytes)              aarch64 (176 bytes)
 *   +0   MXCSR, x87 control word   +0    x29, x30
 *   +8   r15, r14, r13, r12        +16   x19 .. x28
 *   +40  rbx, rbp                  +96   d8 .. d15
 *   +56  return address            +160  FPCR, padding
 *
 * The signal mask is not part of a context: it stays the one of the carrier.
 * This backend must not run with a shadow stack (x86 CET, aarch64 GCS), as it
 * returns to addresses of another stack.
 */

#ifndef KLANG_FIBER_CONTEXT_H
#define KLANG_FIBER_CONTEXT_H

#if defined(__linux__) && !defined(__ILP32__) && \
    (defined(__x86_64__) || defined(__aarch64__))
#define K_FIBER_HAVE_ASM_CONTEXT 1
#else
#define K_FIBER_HAVE_ASM_CONTEXT 0
#endif

#if K_FIBER_HAVE_ASM_CONTEXT && !defined(__ASSEMBLER__)

/* Push the calling context, store its stack pointer in *save_sp, then resume
 * the context whose stack pointer is load_sp. */
__attribute__((visibility("hidden")))
void k_context_switch(void** save_sp, void* load_sp);

/*
 * Return address of a new context: calls the function held in r12 (x86_64) or
 * x19 (aarch64), which must never return.  Unwinding stops here.
 */
__attribute__((visibility("hidden")))
void k_context_entry(void);

#endif

#endif /* KLANG_FIBER_CONTEXT_H */
