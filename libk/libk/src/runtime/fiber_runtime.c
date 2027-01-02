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

#define _GNU_SOURCE
#include "fiber_runtime.h"
#include "fiber_context.h"
#include "park_lot.h"
#include "sync_primitives.h"

#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>

#if defined(__arm__)
#error "fiber runtime: the ARM EHABI __cxa_eh_globals layout is not supported"
#endif

/* ── Per-thread state switched with the running fiber ───────────────────── */

/*
 * Itanium C++ ABI §2.2.2: the per-thread caught-exception stack.  Both
 * libstdc++ and libc++abi use exactly this layout outside ARM EHABI.  Saving
 * it per fiber lets a fiber suspend inside a catch body or a cleanup pad
 * while another fiber of the same carrier throws and catches.
 */
typedef struct {
    void*        caught_exceptions;
    unsigned int uncaught_exceptions;
} KEhGlobals;

extern KEhGlobals* __cxa_get_globals(void);
extern void** __k_thrown_typeinfo_chain_addr(void);
extern void** __k_thrown_typeinfo_addr(void);
/* I/O execution context of the running callback (io_operation.c). */
extern void** k_io_execution_context_slot(void);
extern bool*  k_io_callback_cleanup_slot(void);
/* Set while a task coordinates the I/O runtime shutdown (io_runtime.c). */
extern bool*  k_io_shutdown_context_slot(void);

typedef struct {
    KRuntimeThread* current_thread;
    uint64_t        sync_id;
    KEhGlobals      eh;
    void*           typeinfo_chain;
    void*           typeinfo;
    void*           io_context;
    bool            io_cleanup;
    bool            io_shutdown;
    int             err;
} KSwitchState;

static void capture_state(KSwitchState* s) {
    s->err = errno;
    s->current_thread = k_current_thread;
    s->sync_id = *k_sync_thread_id_slot();
    s->eh = *__cxa_get_globals();
    s->typeinfo_chain = *__k_thrown_typeinfo_chain_addr();
    s->typeinfo = *__k_thrown_typeinfo_addr();
    s->io_context = *k_io_execution_context_slot();
    s->io_cleanup = *k_io_callback_cleanup_slot();
    s->io_shutdown = *k_io_shutdown_context_slot();
}

static void install_state(const KSwitchState* s) {
    k_current_thread = s->current_thread;
    *k_sync_thread_id_slot() = s->sync_id;
    *__cxa_get_globals() = s->eh;
    *__k_thrown_typeinfo_chain_addr() = s->typeinfo_chain;
    *__k_thrown_typeinfo_addr() = s->typeinfo;
    *k_io_execution_context_slot() = s->io_context;
    *k_io_callback_cleanup_slot() = s->io_cleanup;
    *k_io_shutdown_context_slot() = s->io_shutdown;
    errno = s->err;
}

/* ── Data structures ────────────────────────────────────────────────────── */

/* Suspended execution context; one backend is used by the whole process. */
typedef union {
    void*      sp;  /* assembly backend (fiber_context.h) */
    ucontext_t uc;  /* fallback: also switches the signal mask */
} KContext;

typedef enum {
    K_FIBER_IDLE = 0,   /* pooled, no task                          */
    K_FIBER_READY,      /* runnable, queued on its carrier          */
    K_FIBER_RUNNING,    /* executing on its carrier                 */
    K_FIBER_YIELDING,   /* switched out by yield, not committed yet */
    K_FIBER_PARKING,    /* switched out by a wait, not committed yet */
    K_FIBER_PARKED,     /* committed wait, resumable by a waker      */
    K_FIBER_FINISHED    /* task returned, not recycled yet           */
} KFiberState;

#define K_FIBER_NOT_IN_HEAP   UINT_MAX
#define K_FIBER_POOL_MAX      64u
#define K_FIBER_MAX_RESIDENT  4096u
/* Default stack: as the threads pthread creates, from `ulimit -s`. */
#define K_FIBER_FALLBACK_STACK (8u * 1024u * 1024u)  /* unlimited or unknown */
#define K_FIBER_MAX_DEFAULT_STACK (64u * 1024u * 1024u)
/* Large enough that a big frame cannot jump over it without stack probes. */
#define K_FIBER_GUARD_SIZE    (64u * 1024u)
#define K_FIBER_MIN_STACK     (64u * 1024u)

struct KFiber {
    KRuntimeThread*  logical;   /* record of the current task */
    KFiberScheduler* sched;
    KFiberCarrier*   carrier;
    KContext         ctx;
    void*            mapping;
    size_t           mapping_size;
    void*            stack;
    size_t           stack_size;
    _Atomic int      state;
    void           (*entry)(void*);
    void*            arg;
    uint32_t         park_expected;
    int64_t          park_deadline;
    _Atomic bool     in_place;  /* futex wait on the carrier: may not switch */
    unsigned         heap_index;
    KFiber*          next;
    KFiber*          resident_prev; /* scheduler list of unfinished tasks */
    KFiber*          resident_next;
    KSwitchState     saved;
};

struct KFiberCarrier {
    KFiberScheduler* sched;
    KFiberCarrier*   thread_next; /* carriers of the same OS thread */
    KContext         ctx;
    KFiber*          ready_head;
    KFiber*          ready_tail;
    KFiber**         heap;
    unsigned         heap_count;
    unsigned         heap_capacity;
    unsigned         resident;
    KSwitchState     saved;
};

struct KFiberScheduler {
    pthread_mutex_t* lock;
    pthread_cond_t*  changed;
    KFiber*          pool;
    unsigned         pool_count;
    KFiber*          residents;
    bool             cancelled; /* tasks admitted from now on are interrupted */
};

/* At most one carrier per scheduler served by this thread. */
static _Thread_local KFiberCarrier* t_carriers = NULL;
static _Thread_local KFiber*        t_fiber    = NULL;

/* ── Stack and context configuration ────────────────────────────────────── */

static size_t         g_stack_size;
static size_t         g_page_size;
static size_t         g_guard_size;
static bool           g_asm_context;
static pthread_once_t g_config_once = PTHREAD_ONCE_INIT;

static size_t default_stack_size(void) {
    struct rlimit limit;
    if (getrlimit(RLIMIT_STACK, &limit) != 0 ||
        limit.rlim_cur == RLIM_INFINITY || limit.rlim_cur == 0)
        return K_FIBER_FALLBACK_STACK;
    if (limit.rlim_cur > K_FIBER_MAX_DEFAULT_STACK)
        return K_FIBER_MAX_DEFAULT_STACK;
    return limit.rlim_cur < K_FIBER_MIN_STACK ? K_FIBER_MIN_STACK
                                              : (size_t)limit.rlim_cur;
}

#if K_FIBER_HAVE_ASM_CONTEXT
static bool shadow_stack_active(void) {
#if defined(__x86_64__)
    uint64_t ssp = 0;
    /* A no-op, leaving 0, unless CET shadow stacks are enabled. */
    __asm__ volatile("rdsspq %0" : "+r"(ssp));
    return ssp != 0;
#else
    unsigned long status = 0;
    /* 74: PR_GET_SHADOW_STACK_STATUS (Guarded Control Stack, Linux 6.13). */
    return prctl(74, &status, 0, 0, 0) == 0 && (status & 1ul) != 0;
#endif
}
#endif

static void context_config_init(void) {
#if K_FIBER_HAVE_ASM_CONTEXT
    const char* env = getenv("K_FIBER_CONTEXT");
    g_asm_context = !(env && strcmp(env, "ucontext") == 0) &&
                    !shadow_stack_active();
#endif
}

static void fiber_config_init(void) {
    context_config_init();
    long page = sysconf(_SC_PAGESIZE);
    g_page_size = page > 0 ? (size_t)page : 4096u;
    size_t size = default_stack_size();
    const char* env = getenv("K_FIBER_STACK_SIZE");
    if (env && *env) {
        char* end = NULL;
        unsigned long long v = strtoull(env, &end, 10);
        if (end && *end == '\0' && v >= K_FIBER_MIN_STACK && v <= (1ull << 30))
            size = (size_t)v;
    }
    g_stack_size = (size + g_page_size - 1u) & ~(g_page_size - 1u);
    g_guard_size = (K_FIBER_GUARD_SIZE + g_page_size - 1u) & ~(g_page_size - 1u);
}

size_t k_fiber_stack_size(void) {
    pthread_once(&g_config_once, fiber_config_init);
    return g_stack_size;
}

const char* k_fiber_context_backend(void) {
    pthread_once(&g_config_once, fiber_config_init);
    return g_asm_context ? "asm" : "ucontext";
}

/* ── Fiber allocation ───────────────────────────────────────────────────── */

/* ── Logical task records ───────────────────────────────────────────────── */

static KRuntimeThread* record_create(KFiber* f) {
    KRuntimeThread* t = (KRuntimeThread*)calloc(1, sizeof(*t));
    if (!t) return NULL;
    atomic_init(&t->interrupt.interrupted, 0u);
    atomic_init(&t->interrupt.futex_word, 0u);
    atomic_init(&t->interrupt.epoch, 0u);
    atomic_init(&t->started, 0u);
    atomic_init(&t->os_joined, 0u);
    atomic_init(&t->state, K_THREAD_RUNNING);
    atomic_init(&t->refs, 1u);
    if (k_runtime_thread_sync_init(t) != 0) {
        free(t);
        return NULL;
    }
    t->os_thread = pthread_self();
    t->logical = true;
    t->fiber = f;
    return t;
}

void k_fiber_record_release(KRuntimeThread* t) {
    if (!t || !t->logical) return;
    if (atomic_fetch_sub_explicit(&t->refs, 1u, memory_order_acq_rel) != 1u) return;
    k_runtime_thread_sync_destroy(t);
    free(t);
}

KRuntimeThread* k_fiber_record_retain_current(void) {
    KFiber* f = t_fiber;
    KRuntimeThread* t = f ? f->logical
                      : k_current_thread && k_current_thread->native_stack
                      ? k_current_thread : NULL;
    if (t) atomic_fetch_add_explicit(&t->refs, 1u, memory_order_relaxed);
    return t;
}

/* The task ended: joins return and late wakers no longer reach the fiber. */
static void record_terminate(KRuntimeThread* t) {
    pthread_mutex_lock(&t->fiber_mutex);
    t->fiber = NULL;
    pthread_mutex_unlock(&t->fiber_mutex);
    k_runtime_thread_publish_termination(t);
    k_fiber_record_release(t);
}

/* ── Main task ──────────────────────────────────────────────────────────── */

static _Thread_local KRuntimeThread* t_main_task;

void k_fiber_main_task_begin(void) {
    if (k_current_thread) return;
    KRuntimeThread* t = record_create(NULL);
    if (!t) return; /* main then runs without a task identity, as a library */
    t->native_stack = true;
    t_main_task = t;
    k_current_thread = t;
}

void k_fiber_main_task_end(void) {
    KRuntimeThread* t = t_main_task;
    if (!t || k_current_thread != t) return;
    t_main_task = NULL;
    k_current_thread = NULL;
    record_terminate(t);
}

/* ── Fiber allocation ───────────────────────────────────────────────────── */

static KFiber* fiber_allocate(KFiberScheduler* sched) {
    size_t stack = k_fiber_stack_size();
    KFiber* f = (KFiber*)calloc(1, sizeof(*f));
    if (!f) return NULL;
    size_t total = stack + g_guard_size;
    void* mem = mmap(NULL, total, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK,
                     -1, 0);
    if (mem == MAP_FAILED) {
        free(f);
        return NULL;
    }
    /* Stacks grow down: the guard region sits at the lowest addresses. */
    if (mprotect(mem, g_guard_size, PROT_NONE) != 0) {
        munmap(mem, total);
        free(f);
        return NULL;
    }
    f->mapping = mem;
    f->mapping_size = total;
    f->stack = (char*)mem + g_guard_size;
    f->stack_size = stack;
    f->sched = sched;
    f->heap_index = K_FIBER_NOT_IN_HEAP;
    atomic_init(&f->state, K_FIBER_IDLE);
    return f;
}

static void fiber_free(KFiber* f) {
    munmap(f->mapping, f->mapping_size);
    free(f);
}

/* ── Scheduler ──────────────────────────────────────────────────────────── */

KFiberScheduler* k_fiber_scheduler_create(pthread_mutex_t* lock,
                                          pthread_cond_t* changed) {
    KFiberScheduler* s = (KFiberScheduler*)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->lock = lock;
    s->changed = changed;
    return s;
}

void k_fiber_scheduler_destroy(KFiberScheduler* sched) {
    if (!sched) return;
    KFiber* f = sched->pool;
    while (f) {
        KFiber* next = f->next;
        fiber_free(f);
        f = next;
    }
    free(sched);
}

/* ── Carrier ready list and deadline heap (scheduler lock held) ─────────── */

static void ready_push(KFiberCarrier* c, KFiber* f) {
    f->next = NULL;
    if (c->ready_tail) c->ready_tail->next = f;
    else c->ready_head = f;
    c->ready_tail = f;
}

bool k_fiber_carrier_has_ready_locked(const KFiberCarrier* c) {
    return c->ready_head != NULL;
}

KFiber* k_fiber_carrier_pop_ready_locked(KFiberCarrier* c) {
    KFiber* f = c->ready_head;
    if (!f) return NULL;
    c->ready_head = f->next;
    if (!c->ready_head) c->ready_tail = NULL;
    f->next = NULL;
    return f;
}

static bool heap_less(const KFiber* a, const KFiber* b) {
    return a->park_deadline < b->park_deadline;
}

static void heap_set(KFiberCarrier* c, unsigned i, KFiber* f) {
    c->heap[i] = f;
    f->heap_index = i;
}

static void heap_sift_up(KFiberCarrier* c, unsigned i) {
    KFiber* f = c->heap[i];
    while (i > 0) {
        unsigned parent = (i - 1u) / 2u;
        if (!heap_less(f, c->heap[parent])) break;
        heap_set(c, i, c->heap[parent]);
        i = parent;
    }
    heap_set(c, i, f);
}

static void heap_sift_down(KFiberCarrier* c, unsigned i) {
    KFiber* f = c->heap[i];
    for (;;) {
        unsigned child = 2u * i + 1u;
        if (child >= c->heap_count) break;
        if (child + 1u < c->heap_count &&
            heap_less(c->heap[child + 1u], c->heap[child])) ++child;
        if (!heap_less(c->heap[child], f)) break;
        heap_set(c, i, c->heap[child]);
        i = child;
    }
    heap_set(c, i, f);
}

static bool heap_push(KFiberCarrier* c, KFiber* f) {
    if (c->heap_count == c->heap_capacity) {
        unsigned cap = c->heap_capacity ? c->heap_capacity * 2u : 16u;
        KFiber** grown = (KFiber**)realloc(c->heap, cap * sizeof(*grown));
        if (!grown) return false;
        c->heap = grown;
        c->heap_capacity = cap;
    }
    heap_set(c, c->heap_count++, f);
    heap_sift_up(c, c->heap_count - 1u);
    return true;
}

static void heap_remove(KFiberCarrier* c, KFiber* f) {
    unsigned i = f->heap_index;
    if (i == K_FIBER_NOT_IN_HEAP) return;
    f->heap_index = K_FIBER_NOT_IN_HEAP;
    KFiber* last = c->heap[--c->heap_count];
    if (i == c->heap_count) return;
    heap_set(c, i, last);
    if (i > 0 && heap_less(last, c->heap[(i - 1u) / 2u])) heap_sift_up(c, i);
    else heap_sift_down(c, i);
}

int64_t k_fiber_carrier_expire_locked(KFiberCarrier* c, int64_t now) {
    while (c->heap_count && c->heap[0]->park_deadline <= now) {
        KFiber* f = c->heap[0];
        heap_remove(c, f);
        atomic_store_explicit(&f->state, K_FIBER_READY, memory_order_relaxed);
        ready_push(c, f);
    }
    return c->heap_count ? c->heap[0]->park_deadline : -1;
}

unsigned k_fiber_carrier_resident_locked(const KFiberCarrier* c) {
    return c->resident;
}

bool k_fiber_carrier_can_admit_locked(const KFiberCarrier* c) {
    return c->resident < K_FIBER_MAX_RESIDENT;
}

/* ── Carrier binding ────────────────────────────────────────────────────── */

/* A carrier's resident count is only modified by its own thread, which may
 * therefore read it without the scheduler lock. */
static void carrier_unlink(KFiberCarrier** link) {
    KFiberCarrier* c = *link;
    *link = c->thread_next;
    free(c->heap);
    free(c);
}

KFiberCarrier* k_fiber_carrier_bind(KFiberScheduler* sched) {
    if (t_fiber || !sched) return NULL;
    KFiberCarrier** link = &t_carriers;
    while (*link) {
        if ((*link)->sched == sched) return *link;
        /* Reap idle carriers, whose scheduler may be gone already. */
        if (!(*link)->resident) carrier_unlink(link);
        else link = &(*link)->thread_next;
    }
    KFiberCarrier* c = (KFiberCarrier*)calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->sched = sched;
    c->thread_next = t_carriers;
    t_carriers = c;
    return c;
}

unsigned k_fiber_carrier_leave(const KFiberScheduler* sched) {
    for (KFiberCarrier** link = &t_carriers; *link; link = &(*link)->thread_next) {
        if ((*link)->sched != sched) continue;
        unsigned resident = (*link)->resident;
        if (!resident) carrier_unlink(link);
        return resident;
    }
    return 0;
}

/* ── Cancellation ───────────────────────────────────────────────────────── */

/* Wake a committed waiter; scheduler lock held. */
static void make_ready_locked(KFiber* f) {
    if (atomic_load_explicit(&f->state, memory_order_acquire) != K_FIBER_PARKED)
        return;
    KFiberCarrier* c = f->carrier;
    heap_remove(c, f);
    atomic_store_explicit(&f->state, K_FIBER_READY, memory_order_relaxed);
    ready_push(c, f);
    pthread_cond_broadcast(f->sched->changed);
}

/* Same as k_thread_interrupt() for a resident task, whose record cannot end
 * while the scheduler lock is held. */
void k_fiber_interrupt_locked(KFiber* f) {
    atomic_store_explicit(&f->logical->interrupt.interrupted, 1u,
                          memory_order_release);
    atomic_fetch_add_explicit(&f->logical->interrupt.futex_word, 1u,
                              memory_order_release);
    make_ready_locked(f);
    if (atomic_load(&f->in_place))
        k_futex_wake_word((uint32_t*)&f->logical->interrupt.futex_word, 1);
}

unsigned k_fiber_scheduler_other_residents_locked(const KFiberScheduler* s) {
    unsigned count = 0;
    for (const KFiber* f = s->residents; f; f = f->resident_next)
        if (f != t_fiber) ++count;
    return count;
}

void k_fiber_scheduler_cancel_locked(KFiberScheduler* s) {
    s->cancelled = true;
    for (KFiber* f = s->residents; f; f = f->resident_next) {
        if (f != t_fiber) k_fiber_interrupt_locked(f);
    }
}

/* ── Fiber creation and switching ───────────────────────────────────────── */

static void context_switch(KContext* from, KContext* to) {
#if K_FIBER_HAVE_ASM_CONTEXT
    if (g_asm_context) {
        k_context_switch(&from->sp, to->sp);
        return;
    }
#endif
    swapcontext(&from->uc, &to->uc);
}

static void switch_to_carrier(KFiber* f) {
    context_switch(&f->ctx, &f->carrier->ctx);
}

static void fiber_trampoline(void) {
    KFiber* f = t_fiber;
    f->entry(f->arg);
    atomic_store_explicit(&f->state, K_FIBER_FINISHED, memory_order_release);
    switch_to_carrier(f);
    abort(); /* a finished fiber is never resumed */
}

#if K_FIBER_HAVE_ASM_CONTEXT
/* Build the frame k_context_switch() pops to start fiber_trampoline().  As
 * with getcontext(), the floating-point control modes are the creator's. */
static void context_prepare_asm(KContext* ctx, void* stack, size_t size) {
    uintptr_t top = ((uintptr_t)stack + size) & ~(uintptr_t)15;
#if defined(__x86_64__)
    uint64_t* frame = (uint64_t*)(top - 64u);
    memset(frame, 0, 64u); /* rbp = 0 ends frame-pointer chains */
    uint32_t mxcsr;
    uint16_t control;
    __asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
    __asm__ volatile("fnstcw %0" : "=m"(control));
    frame[0] = (uint64_t)mxcsr | ((uint64_t)control << 32);
    frame[4] = (uint64_t)(uintptr_t)fiber_trampoline;  /* r12 */
    frame[7] = (uint64_t)(uintptr_t)k_context_entry;
#else
    uint64_t* frame = (uint64_t*)(top - 176u);
    memset(frame, 0, 176u);
    uint64_t fpcr;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
    frame[1] = (uint64_t)(uintptr_t)k_context_entry;   /* x30 */
    frame[2] = (uint64_t)(uintptr_t)fiber_trampoline;  /* x19 */
    frame[20] = fpcr;
#endif
    ctx->sp = frame;
}
#endif

static bool context_prepare(KContext* ctx, void* stack, size_t size) {
#if K_FIBER_HAVE_ASM_CONTEXT
    if (g_asm_context) {
        context_prepare_asm(ctx, stack, size);
        return true;
    }
#endif
    if (getcontext(&ctx->uc) != 0) return false;
    ctx->uc.uc_stack.ss_sp = stack;
    ctx->uc.uc_stack.ss_size = size;
    ctx->uc.uc_link = NULL;
    makecontext(&ctx->uc, fiber_trampoline, 0);
    return true;
}

KFiber* k_fiber_create(KFiberCarrier* c, void (*entry)(void*), void* arg) {
    pthread_once(&g_config_once, fiber_config_init);
    KFiberScheduler* s = c->sched;
    pthread_mutex_lock(s->lock);
    KFiber* f = s->pool;
    if (f) {
        s->pool = f->next;
        s->pool_count--;
    }
    pthread_mutex_unlock(s->lock);
    if (!f) f = fiber_allocate(s);
    if (!f) return NULL;

    KRuntimeThread* record = record_create(f);
    if (!record || !context_prepare(&f->ctx, f->stack, f->stack_size)) {
        if (record) k_fiber_record_release(record);
        pthread_mutex_lock(s->lock);
        f->next = s->pool;
        s->pool = f;
        s->pool_count++;
        pthread_mutex_unlock(s->lock);
        return NULL;
    }
    f->carrier = c;
    f->entry = entry;
    f->arg = arg;
    f->next = NULL;
    f->heap_index = K_FIBER_NOT_IN_HEAP;
    f->logical = record;
    memset(&f->saved, 0, sizeof(f->saved));
    f->saved.current_thread = record;
    f->saved.sync_id = k_sync_new_thread_id();
    atomic_store_explicit(&f->state, K_FIBER_READY, memory_order_relaxed);

    pthread_mutex_lock(s->lock);
    c->resident++;
    f->resident_prev = NULL;
    f->resident_next = s->residents;
    if (s->residents) s->residents->resident_prev = f;
    s->residents = f;
    if (s->cancelled) k_fiber_interrupt_locked(f);
    pthread_mutex_unlock(s->lock);
    return f;
}

void k_fiber_carrier_run(KFiberCarrier* c, KFiber* f) {
    capture_state(&c->saved);
    install_state(&f->saved);
    t_fiber = f;
    atomic_store_explicit(&f->state, K_FIBER_RUNNING, memory_order_relaxed);
    context_switch(&c->ctx, &f->ctx);
    t_fiber = NULL;
    capture_state(&f->saved);
    install_state(&c->saved);

    KFiberScheduler* s = c->sched;
    KFiber* to_free = NULL;
    KRuntimeThread* ended = NULL;
    pthread_mutex_lock(s->lock);
    switch (atomic_load_explicit(&f->state, memory_order_acquire)) {
    case K_FIBER_YIELDING:
        atomic_store_explicit(&f->state, K_FIBER_READY, memory_order_relaxed);
        ready_push(c, f);
        break;
    case K_FIBER_PARKING: {
        /* Commit the park under the lock a waker must take: a bump made
         * before this point is observed here, a later one sees PARKED. */
        uint32_t word = atomic_load_explicit(&f->logical->interrupt.futex_word,
                                             memory_order_acquire);
        bool expired = f->park_deadline >= 0 &&
                       f->park_deadline <= k_monotonic_nanos();
        if (word != f->park_expected || expired ||
            (f->park_deadline >= 0 && !heap_push(c, f))) {
            atomic_store_explicit(&f->state, K_FIBER_READY, memory_order_relaxed);
            ready_push(c, f);
        } else {
            atomic_store_explicit(&f->state, K_FIBER_PARKED, memory_order_release);
        }
        break;
    }
    case K_FIBER_FINISHED:
        ended = f->logical;
        f->logical = NULL;
        c->resident--;
        if (f->resident_prev) f->resident_prev->resident_next = f->resident_next;
        else s->residents = f->resident_next;
        if (f->resident_next) f->resident_next->resident_prev = f->resident_prev;
        f->carrier = NULL;
        f->entry = NULL;
        f->arg = NULL;
        atomic_store_explicit(&f->state, K_FIBER_IDLE, memory_order_relaxed);
        if (s->pool_count < K_FIBER_POOL_MAX) {
            f->next = s->pool;
            s->pool = f;
            s->pool_count++;
        } else {
            to_free = f;
        }
        break;
    default:
        break;
    }
    pthread_mutex_unlock(s->lock);
    if (ended) record_terminate(ended);
    if (to_free) fiber_free(to_free);
}

/* ── Execution context queries and suspension ───────────────────────────── */

KFiber* k_fiber_current(void) {
    return t_fiber;
}

KFiberScheduler* k_fiber_current_scheduler(void) {
    return t_fiber ? t_fiber->sched : NULL;
}

bool k_fiber_is_record(const KRuntimeThread* t) {
    return t != NULL && t->logical;
}

bool k_fiber_yield(void) {
    KFiber* f = t_fiber;
    if (!f || k_runtime_thread_suspension_forbidden()) return false;
    atomic_store_explicit(&f->state, K_FIBER_YIELDING, memory_order_release);
    switch_to_carrier(f);
    return true;
}

void k_park_word_wait(KRuntimeThread* self, uint32_t expected,
                      int64_t timeout_nanos) {
    if (!self) return;
    KFiber* f = t_fiber;
    bool task = f && self == f->logical;
    if (task && !k_runtime_thread_suspension_forbidden()) {
        int64_t deadline = -1;
        if (timeout_nanos >= 0) {
            int64_t now = k_monotonic_nanos();
            deadline = timeout_nanos > INT64_MAX - now ? INT64_MAX
                                                       : now + timeout_nanos;
        }
        f->park_expected = expected;
        f->park_deadline = deadline;
        atomic_store_explicit(&f->state, K_FIBER_PARKING, memory_order_release);
        switch_to_carrier(f);
        return;
    }
    struct timespec ts;
    struct timespec* to = NULL;
    if (timeout_nanos >= 0) {
        ts.tv_sec = (time_t)(timeout_nanos / 1000000000LL);
        ts.tv_nsec = (long)(timeout_nanos % 1000000000LL);
        to = &ts;
    }
    /* Wakers bump the word first: either they see the flag and wake the futex,
     * or the futex sees the new word. */
    if (task) atomic_store(&f->in_place, true);
    syscall(SYS_futex, (uint32_t*)&self->interrupt.futex_word,
            FUTEX_WAIT_PRIVATE, expected, to, NULL, 0);
    if (task) atomic_store(&f->in_place, false);
}

void k_park_word_wake(KRuntimeThread* t) {
    if (!t) return;
    if (!t->logical || t->native_stack) {
        k_futex_wake_word((uint32_t*)&t->interrupt.futex_word, 1);
        return;
    }
    /* fiber_mutex pins the task's fiber: it is cleared there when the task
     * ends, so a late waker (e.g. a stale interrupt) never reaches a recycled
     * fiber.  Lock order: primitive lock -> fiber_mutex -> scheduler lock. */
    pthread_mutex_lock(&t->fiber_mutex);
    KFiber* f = (KFiber*)t->fiber;
    if (f) {
        KFiberScheduler* s = f->sched;
        pthread_mutex_lock(s->lock);
        make_ready_locked(f);
        pthread_mutex_unlock(s->lock);
        if (atomic_load(&f->in_place))
            k_futex_wake_word((uint32_t*)&t->interrupt.futex_word, 1);
    }
    pthread_mutex_unlock(&t->fiber_mutex);
}

/* ── Fiber-aware condition ──────────────────────────────────────────────── */

int k_wait_cond_init(KWaitCond* c) {
    c->waiters = NULL;
    c->count = 0u;
    c->capacity = 0u;
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    int rc = pthread_cond_init(&c->cond, &attr);
    pthread_condattr_destroy(&attr);
    return rc;
}

void k_wait_cond_destroy(KWaitCond* c) {
    pthread_cond_destroy(&c->cond);
    free(c->waiters);
    c->waiters = NULL;
    c->count = c->capacity = 0u;
}

static bool wait_cond_add(KWaitCond* c, KRuntimeThread* t) {
    if (c->count == c->capacity) {
        unsigned cap = c->capacity ? c->capacity * 2u : 4u;
        KRuntimeThread** grown =
            (KRuntimeThread**)realloc(c->waiters, cap * sizeof(*grown));
        if (!grown) return false;
        c->waiters = grown;
        c->capacity = cap;
    }
    c->waiters[c->count++] = t;
    return true;
}

static void wait_cond_remove(KWaitCond* c, KRuntimeThread* t) {
    for (unsigned i = 0; i < c->count; ++i) {
        if (c->waiters[i] == t) {
            c->waiters[i] = c->waiters[--c->count];
            return;
        }
    }
}

#define K_WAIT_COND_RETRY_NANOS (1000000LL) /* registration failure: 1 ms */

int k_wait_cond_wait(KWaitCond* c, pthread_mutex_t* mutex, int64_t deadline) {
    KFiber* f = t_fiber;
    KRuntimeThread* self = f ? f->logical : NULL;
    if (!self || k_current_thread != self) {
        if (deadline < 0) return pthread_cond_wait(&c->cond, mutex);
        struct timespec ts = {
            .tv_sec = (time_t)(deadline / 1000000000LL),
            .tv_nsec = (long)(deadline % 1000000000LL)
        };
        return pthread_cond_timedwait(&c->cond, mutex, &ts);
    }
    int64_t remaining = -1;
    if (deadline >= 0) {
        remaining = deadline - k_monotonic_nanos();
        if (remaining <= 0) return ETIMEDOUT;
    }
    bool registered = wait_cond_add(c, self);
    if (!registered && (remaining < 0 || remaining > K_WAIT_COND_RETRY_NANOS))
        remaining = K_WAIT_COND_RETRY_NANOS; /* degrade to a short poll */
    /* Sampled under the mutex every broadcaster must hold: no lost wake-up. */
    uint32_t gen = atomic_load_explicit(&self->interrupt.futex_word,
                                        memory_order_acquire);
    pthread_mutex_unlock(mutex);
    k_park_word_wait(self, gen, remaining);
    pthread_mutex_lock(mutex);
    if (registered) wait_cond_remove(c, self);
    if (deadline >= 0 && k_monotonic_nanos() >= deadline) return ETIMEDOUT;
    return 0;
}

void k_wait_cond_broadcast(KWaitCond* c) {
    pthread_cond_broadcast(&c->cond);
    for (unsigned i = 0; i < c->count; ++i) {
        KRuntimeThread* w = c->waiters[i];
        atomic_fetch_add_explicit(&w->interrupt.futex_word, 1u,
                                  memory_order_release);
        k_park_word_wake(w);
    }
}

/* ── Initialization guards of compiled code ─────────────────────────────── */

/*
 * An initializer is user code and may suspend its task: contenders must then
 * wait without blocking their carrier, which may be the one that has to resume
 * the initializer.  The running initializations are recorded here, so that no
 * lock is held while user code runs.
 */
typedef struct KOnce {
    const void*   key;     /* guard object, or thread-local initialized flag */
    uint64_t      owner;   /* sync id of the initializing task or thread     */
    pthread_t     thread;  /* its thread: a fiber never leaves it            */
    unsigned      depth;   /* recursive initializations by the owner         */
    struct KOnce* next;
} KOnce;

extern int  __cxa_guard_acquire(uint64_t* guard);
extern void __cxa_guard_release(uint64_t* guard);
extern void __cxa_guard_abort(uint64_t* guard);
extern bool k_event_loop_pump_owned(int64_t timeout_nanos);

static pthread_mutex_t g_once_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t  g_once_init = PTHREAD_ONCE_INIT;
static KWaitCond       g_once_changed;
static KOnce*          g_once_running;

static void once_init(void) {
    if (k_wait_cond_init(&g_once_changed) != 0) abort();
}

/* g_once_mutex held. */
static KOnce** once_find_locked(const void* key) {
    KOnce** link = &g_once_running;
    while (*link && (*link)->key != key) link = &(*link)->next;
    return link;
}

static bool once_done(const void* key) {
    return __atomic_load_n((const unsigned char*)key, __ATOMIC_ACQUIRE) != 0u;
}

/*
 * 1: the caller now owns the initialization; 0: it is complete; 2: the caller
 * already owns it (recursion).
 */
static int once_begin(const void* key) {
    pthread_once(&g_once_init, once_init);
    const uint64_t self = k_sync_current_thread_id();
    pthread_mutex_lock(&g_once_mutex);
    for (;;) {
        KOnce* running = *once_find_locked(key);
        if (running && running->owner == self) {
            pthread_mutex_unlock(&g_once_mutex);
            return 2;
        }
        if (!running) break;
        if (!t_fiber && pthread_equal(running->thread, pthread_self())) {
            /* A suspended task of a loop of this thread: drive it. */
            pthread_mutex_unlock(&g_once_mutex);
            if (!k_event_loop_pump_owned(1000000)) {
                fputs("K runtime: deadlock on an initialization started by a task "
                      "this thread cannot resume\n", stderr);
                abort();
            }
            pthread_mutex_lock(&g_once_mutex);
            continue;
        }
        k_wait_cond_wait(&g_once_changed, &g_once_mutex, -1);
    }
    int result = 0;
    if (!once_done(key)) {
        KOnce* running = (KOnce*)calloc(1, sizeof(*running));
        if (!running) abort();
        running->key = key;
        running->owner = self;
        running->thread = pthread_self();
        running->depth = 1u;
        running->next = g_once_running;
        g_once_running = running;
        result = 1;
    }
    pthread_mutex_unlock(&g_once_mutex);
    return result;
}

static void once_end(const void* key) {
    pthread_mutex_lock(&g_once_mutex);
    KOnce** link = once_find_locked(key);
    KOnce* running = *link;
    if (running && --running->depth == 0u) {
        *link = running->next;
        free(running);
        k_wait_cond_broadcast(&g_once_changed);
    }
    pthread_mutex_unlock(&g_once_mutex);
}

int __k_guard_acquire(uint64_t* guard) {
    if (once_done(guard)) return 0;
    const int state = once_begin(guard);
    if (state == 0) return 0;
    /* Uncontended among K code: recursion behaves as with the C++ guard. */
    const int acquired = __cxa_guard_acquire(guard);
    if (state == 1 && !acquired) once_end(guard);
    return acquired;
}

void __k_guard_release(uint64_t* guard) {
    __cxa_guard_release(guard);
    once_end(guard);
}

void __k_guard_abort(uint64_t* guard) {
    __cxa_guard_abort(guard);
    once_end(guard);
}

int __k_tls_once_enter(const void* initialized) {
    const int state = once_begin(initialized);
    if (state == 2) {
        /* Recursion initializes again, as without tasks. */
        pthread_mutex_lock(&g_once_mutex);
        KOnce* running = *once_find_locked(initialized);
        if (running) ++running->depth;
        pthread_mutex_unlock(&g_once_mutex);
    }
    return state != 0;
}

void __k_tls_once_leave(const void* initialized) {
    once_end(initialized);
}
