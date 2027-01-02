/*
 * K Language runtime — cooperative fibers for managed executors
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

/*
 * A managed executor endpoint runs each of its tasks in a stackful fiber.
 * The OS threads serving the endpoint are *carriers*: a fiber is started by a
 * carrier and is only ever resumed by that same carrier (pinning), so TLS
 * addresses cached by compiled code remain valid across a suspension.
 *
 * Each fiber owns a logical KRuntimeThread record installed in
 * k_current_thread while it runs: interruption, sleep and every park-lot wait
 * act on the task, not on its carrier.  The scheduler also saves and restores
 * the per-thread exception state (Itanium __cxa_eh_globals and the K thrown
 * typeinfo slots), the sync ownership identity and errno on every switch.
 * The machine context is switched in assembly (fiber_context.S) or with
 * ucontext; only the latter gives each fiber its own signal mask.
 *
 * Locking: the scheduler shares the lock and condition variable of the
 * endpoint that owns it.  Functions suffixed _locked require that lock.
 * Scheduler internals never use park-lot primitives, so they never park a
 * fiber themselves.
 */

#ifndef KLANG_FIBER_RUNTIME_H
#define KLANG_FIBER_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>
#include <pthread.h>

#include "runtime_thread.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KFiber          KFiber;
typedef struct KFiberCarrier   KFiberCarrier;
typedef struct KFiberScheduler KFiberScheduler;

/* ── Scheduler (one per managed endpoint) ───────────────────────────────── */

/** Create a scheduler sharing the endpoint's lock and condition. */
KFiberScheduler* k_fiber_scheduler_create(pthread_mutex_t* lock,
                                          pthread_cond_t* changed);

/** Destroy a scheduler; no fiber may still be resident. */
void k_fiber_scheduler_destroy(KFiberScheduler* sched);

/* ── Carrier (one per scheduler and OS thread serving it) ───────────────── */

/**
 * Return the calling thread's carrier for `sched`, creating it on first use.
 * A thread may keep resident fibers of several schedulers (caller-pumped
 * loops); they only progress while it serves their scheduler.  Returns NULL
 * when called from a fiber or on allocation failure.
 */
KFiberCarrier* k_fiber_carrier_bind(KFiberScheduler* sched);

/**
 * Release the calling thread's carrier for `sched` if it has no resident
 * fiber.  Returns the number of fibers still resident on it.
 */
unsigned k_fiber_carrier_leave(const KFiberScheduler* sched);

/**
 * Interrupt every resident task except the calling one, and every task
 * admitted from now on.  The scheduler lock must be held.
 */
void k_fiber_scheduler_cancel_locked(KFiberScheduler* sched);

/**
 * Interrupt the task of an unfinished fiber, as k_thread_interrupt() would.
 * The scheduler lock must be held.
 */
void k_fiber_interrupt_locked(KFiber* fiber);

/** Number of unfinished tasks, not counting the calling one.  Lock held. */
unsigned k_fiber_scheduler_other_residents_locked(const KFiberScheduler* sched);

/** Number of fibers started by this carrier and not finished yet. */
unsigned k_fiber_carrier_resident_locked(const KFiberCarrier* carrier);

/** Whether a new fiber may be admitted on this carrier. */
bool k_fiber_carrier_can_admit_locked(const KFiberCarrier* carrier);

/**
 * Make every parked fiber whose deadline elapsed ready again and return the
 * earliest remaining deadline (CLOCK_MONOTONIC nanoseconds), or -1.
 */
int64_t k_fiber_carrier_expire_locked(KFiberCarrier* carrier, int64_t now);

/** Whether this carrier has a ready fiber. */
bool k_fiber_carrier_has_ready_locked(const KFiberCarrier* carrier);

/** Pop the next ready fiber of this carrier, or NULL. */
KFiber* k_fiber_carrier_pop_ready_locked(KFiberCarrier* carrier);

/**
 * Create (or recycle) a fiber bound to `carrier` that will run entry(arg).
 * Call without the scheduler lock.  Returns NULL on resource exhaustion.
 */
KFiber* k_fiber_create(KFiberCarrier* carrier, void (*entry)(void*), void* arg);

/**
 * Switch to `fiber` until it yields, parks or finishes, then commit its new
 * state under the scheduler lock.  Call without the lock.
 */
void k_fiber_carrier_run(KFiberCarrier* carrier, KFiber* fiber);

/* ── Execution context queries and suspension ───────────────────────────── */

/** The fiber running on the calling thread, or NULL. */
KFiber* k_fiber_current(void);

/** The scheduler of the running fiber, or NULL outside a fiber. */
KFiberScheduler* k_fiber_current_scheduler(void);

/** Whether `t` is the logical record of a managed task. */
bool k_fiber_is_record(const KRuntimeThread* t);

/**
 * Retain the current managed task's logical record (NULL outside a task).
 * The record outlives its task: once the task ends it is TERMINATED, joins
 * return and interrupts are no-ops.
 */
KRuntimeThread* k_fiber_record_retain_current(void);

/** Release a reference on a logical record. */
void k_fiber_record_release(KRuntimeThread* t);

/**
 * Make the calling thread run a managed task on its native stack until
 * k_fiber_main_task_end() (the Application entry point around main).  The task
 * has its own record, so Thread.current() and interruption act on it, but it is
 * not a carrier: its waits block the thread.  Does nothing on a thread already
 * having a record.
 */
void k_fiber_main_task_begin(void);

/** Terminate the calling thread's main task, if any: joins on it return. */
void k_fiber_main_task_end(void);

/**
 * Yield the current fiber to its carrier, which resumes it after the other
 * runnable work.  Returns false (doing nothing) outside a fiber.
 */
bool k_fiber_yield(void);

/**
 * Wait while `self`'s park word equals `expected`, for at most
 * `timeout_nanos` (negative: no limit).  Spurious returns are allowed; the
 * caller re-evaluates its condition.  A fiber record suspends its fiber; an
 * OS thread record uses a futex wait.
 */
void k_park_word_wait(KRuntimeThread* self, uint32_t expected,
                      int64_t timeout_nanos);

/**
 * Wake the waiter parked on `t`'s park word.  The caller must have bumped the
 * word (release) before calling.
 */
void k_park_word_wake(KRuntimeThread* t);

/* ── Fiber-aware condition for runtime-internal pthread-mutex waits ────── */

/*
 * A pthread condition (CLOCK_MONOTONIC) that also suspends managed waiters:
 * a fiber registers its logical record and parks on its word instead of
 * blocking its carrier.  Waits and broadcasts require the associated mutex.
 */
typedef struct {
    pthread_cond_t   cond;
    KRuntimeThread** waiters;
    unsigned         count;
    unsigned         capacity;
} KWaitCond;

int  k_wait_cond_init(KWaitCond* c);
void k_wait_cond_destroy(KWaitCond* c);

/**
 * Wait on `c` with `mutex` held, until a broadcast, a spurious wake-up or the
 * absolute CLOCK_MONOTONIC `deadline` (nanoseconds, negative: none).
 * Returns 0 or ETIMEDOUT; callers loop on their predicate.
 */
int  k_wait_cond_wait(KWaitCond* c, pthread_mutex_t* mutex, int64_t deadline);

/** Wake every waiter; `mutex` must be held. */
void k_wait_cond_broadcast(KWaitCond* c);

/* ── Initialization guards of compiled code ─────────────────────────────── */

/*
 * Generated code refers to these weakly and falls back to the C++ guards when
 * libk is not linked.  A task waiting for an initialization run by another one
 * is suspended; no lock is held while the initializer runs.
 */

/** As __cxa_guard_acquire/release/abort, on the same guard object. */
int  __k_guard_acquire(uint64_t* guard);
void __k_guard_release(uint64_t* guard);
void __k_guard_abort(uint64_t* guard);

/**
 * Enter the lazy initialization of a thread-local variable, whose `initialized`
 * flag is still clear.  Returns 1 if the caller must initialize it (also on
 * recursion) then call __k_tls_once_leave(), or 0 once another task of the
 * thread initialized it.
 */
int  __k_tls_once_enter(const void* initialized);
void __k_tls_once_leave(const void* initialized);

/* ── Diagnostics (tests) ─────────────────────────────────────────────────── */

/** Usable stack size of a fiber, in bytes. */
size_t k_fiber_stack_size(void);

/**
 * Context switch backend of the process: "asm" (x86_64 and aarch64 Linux) or
 * "ucontext" (other architectures, active shadow stack, or environment
 * variable K_FIBER_CONTEXT=ucontext).
 */
const char* k_fiber_context_backend(void);

#ifdef __cplusplus
}
#endif

#endif /* KLANG_FIBER_RUNTIME_H */
