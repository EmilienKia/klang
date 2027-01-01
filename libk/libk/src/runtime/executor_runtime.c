#define _GNU_SOURCE
#include "executor_runtime.h"
#include "sync_primitives.h"
#include "park_lot.h"
#include "io_runtime.h"
#include "fiber_runtime.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define K_EXECUTOR_CAPACITY 1024u

void __k_executor_report_failure(int origin, int code) {
    static const char* const origins[] = {
        "unknown", "task.run", "task.drop", "io.decode", "io.callback",
        "io.callback.drop", "io.promise.publish", "io.promise.drop", "worker.dispatch",
        "fiber.create"
    };
    const char* name = origin > 0 && (unsigned)origin < sizeof(origins) / sizeof(origins[0])
                     ? origins[origin] : origins[0];
    int saved_errno = errno;
    fprintf(stderr, "K runtime: unhandled failure origin=%s code=%d\n", name, code);
    errno = saved_errno;
}

typedef struct KTask {
    void (*run)(void*);
    void (*drop)(void*);
    void* arg;
    int priority;
    int64_t deadline;
    uint64_t sequence;
    struct KTask* next;
    /* User task of a tracking endpoint, NULL for any other task. */
    struct KEndpoint* tracker;
    /* Dequeued user task: where to deliver a cancellation (endpoint lock). */
    struct KTask* active_prev;
    struct KTask* active_next;
    KFiber* fiber;
    KRuntimeThread* thread; /* only when it runs without a fiber */
    bool active;
    bool cancelled;
} KTask;

typedef struct KEndpoint {
    KExecutorLease lease;
    /* Raw pthread primitives: scheduler-internal locks never park a fiber. */
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    KFiberScheduler* sched; /* non-NULL for a managed (fiber) endpoint */
    KTask* head;
    KTask* timers[K_EXECUTOR_CAPACITY];
    unsigned timer_count;
    unsigned count;
    uint64_t sequence;
    bool closed;
    bool running;
    bool stepping;
    uint64_t run_thread;
    /* Managed EventLoop: the thread holding its suspended tasks, 0 if none,
     * and the link in that thread's list of such loops. */
    uint64_t owner;
    struct KEndpoint* owned_next;
    pid_t creator_pid;
    /* Tracking endpoint (the system pool): user tasks are accounted apart from
     * runtime deliveries, and can be cancelled and awaited. */
    bool tracking;
    bool user_closed;      /* the Application is exiting */
    KTask* deliveries;     /* queued runtime submissions, with their own lane */
    unsigned user_queued;
    unsigned user_pending; /* accepted and not yet run and dropped */
    unsigned idle_waiters; /* user tasks waiting for the others */
    uint64_t idle_epoch;   /* bumped whenever the user tasks become idle */
    KTask* active;
    /* Lock order: idle.lock, then mutex. */
    KParkLot idle;
} KEndpoint;

/* Whether nothing but tasks waiting for idleness is pending.  Lock held. */
static bool mark_idle_locked(KEndpoint* ep) {
    if (ep->user_pending > ep->idle_waiters) return false;
    ++ep->idle_epoch;
    return true;
}

static void idle_broadcast(KEndpoint* ep) {
    pthread_mutex_lock(&ep->idle.lock);
    k_park_lot_wake_all(&ep->idle);
    pthread_mutex_unlock(&ep->idle.lock);
}

static bool is_current_task(const KTask* task) {
    if (task->fiber) return task->fiber == k_fiber_current();
    return task->thread && task->thread == k_thread_current();
}

static void tracked_enter(KTask* task) {
    KEndpoint* ep = task->tracker;
    pthread_mutex_lock(&ep->mutex);
    task->fiber = k_fiber_current();
    if (!task->fiber) task->thread = k_thread_current();
    if (task->cancelled) {
        if (task->fiber) k_fiber_interrupt_locked(task->fiber);
        else if (task->thread) k_thread_interrupt(task->thread);
    }
    pthread_mutex_unlock(&ep->mutex);
}

static void tracked_leave(KTask* task) {
    KEndpoint* ep = task->tracker;
    pthread_mutex_lock(&ep->mutex);
    if (task->active) {
        if (task->active_prev) task->active_prev->active_next = task->active_next;
        else ep->active = task->active_next;
        if (task->active_next) task->active_next->active_prev = task->active_prev;
    }
    /* A carrier thread outlives the task: do not leak its cancellation. */
    if (task->thread && task->cancelled) (void)k_thread_interrupted_and_clear();
    --ep->user_pending;
    bool idle = mark_idle_locked(ep);
    pthread_mutex_unlock(&ep->mutex);
    if (idle) idle_broadcast(ep);
}

static void dispose_task(KTask* task, bool run) {
    if (run && task->run) {
        if (task->tracker) tracked_enter(task);
        task->run(task->arg);
    }
    if (task->drop) task->drop(task->arg);
    if (task->tracker) tracked_leave(task);
    free(task);
}

static void endpoint_retain(KExecutorLease* lease) {
    atomic_fetch_add_explicit(&lease->refs, 1u, memory_order_relaxed);
}

static void endpoint_clear(KEndpoint* ep) {
    pthread_mutex_lock(&ep->mutex);
    KTask* list = ep->head;
    ep->head = NULL;
    for (unsigned i = 0; i < ep->timer_count; ++i) {
        ep->timers[i]->next = list;
        list = ep->timers[i];
    }
    ep->timer_count = 0;
    ep->count = 0;
    ep->user_queued = 0;
    while (ep->deliveries) {
        KTask* task = ep->deliveries;
        ep->deliveries = task->next;
        task->next = list;
        list = task;
    }
    pthread_mutex_unlock(&ep->mutex);
    /* Cleanup is arbitrary K code: never run it under the queue lock. */
    while (list) {
        KTask* next = list->next;
        dispose_task(list, false);
        list = next;
    }
}

static void endpoint_release(KExecutorLease* lease) {
    if (((KEndpoint*)lease->ctx)->creator_pid != getpid()) return;
    if (atomic_fetch_sub_explicit(&lease->refs, 1u, memory_order_acq_rel) != 1u) return;
    KEndpoint* ep = lease->ctx;
    endpoint_clear(ep);
    k_fiber_scheduler_destroy(ep->sched);
    if (ep->tracking) k_park_lot_destroy(&ep->idle);
    pthread_cond_destroy(&ep->changed);
    pthread_mutex_destroy(&ep->mutex);
    free(ep);
}

static bool timer_less(KTask* a, KTask* b) {
    return a->deadline < b->deadline ||
           (a->deadline == b->deadline && a->sequence < b->sequence);
}

static void timer_push(KEndpoint* ep, KTask* task) {
    unsigned i = ep->timer_count++;
    while (i && timer_less(task, ep->timers[(i - 1) / 2])) {
        ep->timers[i] = ep->timers[(i - 1) / 2];
        i = (i - 1) / 2;
    }
    ep->timers[i] = task;
}

static KTask* timer_pop(KEndpoint* ep) {
    KTask* result = ep->timers[0];
    KTask* last = ep->timers[--ep->timer_count];
    unsigned i = 0;
    while (2 * i + 1 < ep->timer_count) {
        unsigned child = 2 * i + 1;
        if (child + 1 < ep->timer_count &&
            timer_less(ep->timers[child + 1], ep->timers[child])) ++child;
        if (!timer_less(ep->timers[child], last)) break;
        ep->timers[i] = ep->timers[child];
        i = child;
    }
    if (ep->timer_count) ep->timers[i] = last;
    return result;
}

/* Dequeue the next ready task of `lane` (or due timer).  Lock held. */
static KTask* take_locked(KEndpoint* ep, KTask** lane, bool timer) {
    KTask* task;
    if (timer) {
        task = timer_pop(ep);
    } else {
        task = *lane;
        *lane = task->next;
    }
    task->next = NULL;
    --ep->count;
    if (task->tracker) {
        --ep->user_queued;
        task->active = true;
        task->active_next = ep->active;
        if (ep->active) ep->active->active_prev = task;
        ep->active = task;
    }
    return task;
}

/* `user` tasks are tracked by a tracking endpoint, with their own capacity and
 * threads: they can never crowd out or delay runtime deliveries. */
static int enqueue(KEndpoint* ep, void (*run)(void*), void (*drop)(void*),
                   void* arg, int priority, int64_t delay, bool user) {
    if (ep && ep->creator_pid != getpid()) {
        if (drop) drop(arg);
        return -ENOTSUP;
    }
    KTask* task = calloc(1, sizeof(*task));
    if (!task || !ep) {
        free(task);
        if (drop) drop(arg);
        return -ENOMEM;
    }
    task->run = run;
    task->drop = drop;
    task->arg = arg;
    task->priority = priority;
    pthread_mutex_lock(&ep->mutex);
    user = user && ep->tracking;
    unsigned used = !ep->tracking ? ep->count
                  : user ? ep->user_queued : ep->count - ep->user_queued;
    if (ep->closed || (user && ep->user_closed) || used == K_EXECUTOR_CAPACITY) {
        int rc = used == K_EXECUTOR_CAPACITY && !ep->closed && !(user && ep->user_closed)
               ? -EBUSY : -ESHUTDOWN;
        pthread_mutex_unlock(&ep->mutex);
        dispose_task(task, false);
        return rc;
    }
    if (user) {
        task->tracker = ep;
        ++ep->user_queued;
        ++ep->user_pending;
    }
    task->sequence = ++ep->sequence;
    if (delay > 0) {
        int64_t now = k_monotonic_nanos();
        task->deadline = delay > INT64_MAX - now ? INT64_MAX : now + delay;
        timer_push(ep, task);
    } else {
        KTask** cursor = ep->tracking && !user ? &ep->deliveries : &ep->head;
        while (*cursor && (*cursor)->priority >= priority) cursor = &(*cursor)->next;
        task->next = *cursor;
        *cursor = task;
    }
    ++ep->count;
    pthread_cond_broadcast(&ep->changed);
    pthread_mutex_unlock(&ep->mutex);
    return 0;
}

static int endpoint_submit(KExecutorLease* lease, void (*run)(void*),
                           void (*drop)(void*), void* arg) {
    return enqueue(lease->ctx, run, drop, arg, 0, 0, false);
}

static const KExecutorLeaseOps endpoint_ops = {
    endpoint_retain, endpoint_release, endpoint_submit
};

static KEndpoint* endpoint_create(bool managed) {
    KEndpoint* ep = calloc(1, sizeof(*ep));
    if (!ep) return NULL;
    if (pthread_mutex_init(&ep->mutex, NULL) != 0) {
        free(ep);
        return NULL;
    }
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    int rc = pthread_cond_init(&ep->changed, &attr);
    pthread_condattr_destroy(&attr);
    if (rc == 0 && managed) {
        ep->sched = k_fiber_scheduler_create(&ep->mutex, &ep->changed);
        if (!ep->sched) {
            pthread_cond_destroy(&ep->changed);
            rc = ENOMEM;
        }
    }
    if (rc != 0) {
        pthread_mutex_destroy(&ep->mutex);
        free(ep);
        return NULL;
    }
    ep->lease.ops = &endpoint_ops;
    ep->lease.ctx = ep;
    ep->creator_pid = getpid();
    atomic_init(&ep->lease.refs, 1u);
    return ep;
}

void* __k_native_queue_create(void) {
    return endpoint_create(false);
}

void* __k_native_queue_create_managed(void) {
    return endpoint_create(true);
}

void* k_executor_create_tracked(void) {
    KEndpoint* ep = endpoint_create(true);
    if (ep && k_park_lot_init(&ep->idle) != 0) {
        endpoint_release(&ep->lease);
        return NULL;
    }
    if (ep) ep->tracking = true;
    return ep;
}

int k_executor_submit_user(void* queue, void (*run)(void*), void (*drop)(void*),
                           void* arg, int priority) {
    return enqueue(queue, run, drop, arg, priority, 0, true);
}

void k_executor_set_user_closed(void* queue, bool closed) {
    KEndpoint* ep = queue;
    if (!ep || ep->creator_pid != getpid()) return;
    pthread_mutex_lock(&ep->mutex);
    ep->user_closed = closed;
    pthread_mutex_unlock(&ep->mutex);
}

void k_executor_cancel_user(void* queue) {
    KEndpoint* ep = queue;
    if (!ep || !ep->tracking || ep->creator_pid != getpid()) return;
    pthread_mutex_lock(&ep->mutex);
    /* The queue of a tracking endpoint only holds user tasks. */
    KTask* dropped = ep->head;
    ep->head = NULL;
    ep->count -= ep->user_queued;
    ep->user_queued = 0;
    for (KTask* task = ep->active; task; task = task->active_next) {
        if (is_current_task(task)) continue;
        /* Not entered yet: tracked_enter() delivers it. */
        task->cancelled = true;
        if (task->fiber) k_fiber_interrupt_locked(task->fiber);
        else if (task->thread) k_thread_interrupt(task->thread);
    }
    pthread_mutex_unlock(&ep->mutex);
    while (dropped) {
        KTask* next = dropped->next;
        dispose_task(dropped, false);
        dropped = next;
    }
}

typedef struct {
    KEndpoint* ep;
    bool task; /* the waiter is a tracked task, which cannot count itself */
    uint64_t epoch;
} KIdleWait;

/* Runs under the idle lot lock, as do the two hooks below. */
static bool idle_ready(void* ctx) {
    KIdleWait* wait = ctx;
    KEndpoint* ep = wait->ep;
    pthread_mutex_lock(&ep->mutex);
    bool ready = wait->task ? ep->idle_epoch != wait->epoch : ep->user_pending == 0;
    pthread_mutex_unlock(&ep->mutex);
    /* A pending interrupt wins over idleness: cancelAll() interrupts its
     * waiters before the tasks it cancels can end and make the executor idle.
     * Read after the mutex, so whoever sees that idleness sees the flag. */
    KRuntimeThread* self = k_thread_current();
    return ready && !(self && k_thread_is_interrupted(self));
}

static void idle_enter(void* ctx) {
    KIdleWait* wait = ctx;
    KEndpoint* ep = wait->ep;
    pthread_mutex_lock(&ep->mutex);
    for (const KTask* task = ep->active; task && !wait->task; task = task->active_next)
        wait->task = is_current_task(task);
    wait->epoch = ep->idle_epoch;
    bool idle = false;
    if (wait->task) {
        ++ep->idle_waiters;
        idle = mark_idle_locked(ep);
    }
    pthread_mutex_unlock(&ep->mutex);
    if (idle) k_park_lot_wake_all(&ep->idle);
}

static void idle_exit(void* ctx, int result) {
    (void)result;
    KIdleWait* wait = ctx;
    if (!wait->task) return;
    pthread_mutex_lock(&wait->ep->mutex);
    --wait->ep->idle_waiters;
    pthread_mutex_unlock(&wait->ep->mutex);
}

int k_executor_await_user_idle(void* queue, int64_t timeout) {
    KEndpoint* ep = queue;
    if (!ep || ep->creator_pid != getpid()) return K_PARK_OK;
    KIdleWait wait = { .ep = ep };
    int rc = k_park_until(&ep->idle, idle_enter, idle_ready, idle_exit, &wait,
                          timeout < 0 ? 0 : timeout, true);
    if (rc == K_PARK_INTERRUPTED) (void)k_thread_interrupted_and_clear();
    return rc;
}

unsigned k_executor_user_pending(void* queue) {
    KEndpoint* ep = queue;
    if (!ep || ep->creator_pid != getpid()) return 0;
    pthread_mutex_lock(&ep->mutex);
    unsigned pending = ep->user_pending;
    pthread_mutex_unlock(&ep->mutex);
    return pending;
}

void __k_native_queue_retain(void* queue) {
    if (queue) endpoint_retain(&((KEndpoint*)queue)->lease);
}
void __k_native_queue_release(void* queue) {
    if (queue) endpoint_release(&((KEndpoint*)queue)->lease);
}
void __k_native_queue_clear(void* queue) {
    if (queue && ((KEndpoint*)queue)->creator_pid == getpid()) endpoint_clear(queue);
}
void __k_native_queue_close(void* queue) {
    if (!queue) return;
    KEndpoint* ep = queue;
    if (ep->creator_pid != getpid()) return;
    pthread_mutex_lock(&ep->mutex);
    ep->closed = true;
    pthread_cond_broadcast(&ep->changed);
    pthread_mutex_unlock(&ep->mutex);
}
int __k_native_queue_enqueue(void* queue, KCallable run, KCallable drop,
                             void* arg, int priority) {
    if (run.ctx || drop.ctx) {
        k_callable_drop(drop, arg);
        return -EINVAL;
    }
    return enqueue(queue, (void (*)(void*))run.fn, (void (*)(void*))drop.fn,
                   arg, priority, 0, false);
}

/* Wait on the endpoint condition until `deadline` (monotonic, <0: none). */
static void endpoint_wait_until(KEndpoint* ep, int64_t deadline) {
    if (deadline < 0 || deadline == INT64_MAX) {
        pthread_cond_wait(&ep->changed, &ep->mutex);
        return;
    }
    struct timespec ts = {
        .tv_sec = (time_t)(deadline / 1000000000LL),
        .tv_nsec = (long)(deadline % 1000000000LL)
    };
    pthread_cond_timedwait(&ep->changed, &ep->mutex, &ts);
}

static int take_and_run(KEndpoint* ep, KTask** lane, int64_t timeout, bool serial) {
    if (ep->creator_pid != getpid()) return -ENOTSUP;
    int64_t now = k_monotonic_nanos();
    int64_t deadline = timeout < 0 || timeout > INT64_MAX - now
                     ? INT64_MAX : now + timeout;
    KTask* task = NULL;
    pthread_mutex_lock(&ep->mutex);
    if (serial && (ep->stepping ||
        (ep->running && ep->run_thread != k_sync_current_thread_id()))) {
        pthread_mutex_unlock(&ep->mutex);
        return -EBUSY;
    }
    if (serial) ep->stepping = true;
    for (;;) {
        now = k_monotonic_nanos();
        if (serial && ep->closed) break;
        if (ep->timer_count && ep->timers[0]->deadline <= now) {
            task = take_locked(ep, lane, true);
            break;
        }
        if (*lane) {
            task = take_locked(ep, lane, false);
            break;
        }
        if (ep->closed || now >= deadline) break;
        int64_t wake = deadline;
        if (ep->timer_count && ep->timers[0]->deadline < wake)
            wake = ep->timers[0]->deadline;
        endpoint_wait_until(ep, wake);
    }
    pthread_mutex_unlock(&ep->mutex);
    if (task) dispose_task(task, true);
    if (serial) {
        pthread_mutex_lock(&ep->mutex);
        ep->stepping = false;
        pthread_cond_broadcast(&ep->changed);
        pthread_mutex_unlock(&ep->mutex);
    }
    return task ? 1 : 0;
}

/* ── Managed (fiber) endpoints ──────────────────────────────────────────── */

static void managed_task_entry(void* arg) {
    dispose_task((KTask*)arg, true);
}

static _Thread_local unsigned t_carrier_tick;

/*
 * One scheduling step of the calling carrier: resume a ready fiber of this
 * carrier or start a dequeued task in a new fiber, alternating when both are
 * available so neither resumed nor fresh work starves.  With `accept_new`
 * false only resident fibers are served (drain after shutdownNow()).  A
 * `serial` EventLoop admits nothing once closed; a pool queue still runs what
 * it accepted.  Only tasks queued in `lane` are admitted.  `deadline`
 * (monotonic, INT64_MAX: none) bounds the idle wait.
 * Returns 1 after a step, 0 once nothing is left for this carrier or the
 * deadline passed, or -EAGAIN when no carrier can be bound (caller then runs
 * the task unmanaged).
 */
static int managed_step(KEndpoint* ep, KTask** lane, bool accept_new,
                        bool serial, int64_t deadline) {
    if (ep->creator_pid != getpid()) return -ENOTSUP;
    KFiberCarrier* carrier = k_fiber_carrier_bind(ep->sched);
    if (!carrier) return accept_new ? -EAGAIN : 0;
    KFiber* fiber = NULL;
    KTask* task = NULL;
    pthread_mutex_lock(&ep->mutex);
    for (;;) {
        int64_t now = k_monotonic_nanos();
        int64_t wake = k_fiber_carrier_expire_locked(carrier, now);
        bool ready = k_fiber_carrier_has_ready_locked(carrier);
        bool can_take = accept_new && !(serial && ep->closed) &&
                        k_fiber_carrier_can_admit_locked(carrier);
        bool timer_due = can_take && ep->timer_count &&
                         ep->timers[0]->deadline <= now;
        bool fresh = can_take && (timer_due || *lane);
        if (ready && (!fresh || (t_carrier_tick++ & 1u) == 0u)) {
            fiber = k_fiber_carrier_pop_ready_locked(carrier);
            break;
        }
        if (fresh) {
            task = take_locked(ep, lane, timer_due);
            break;
        }
        if (k_fiber_carrier_resident_locked(carrier) == 0u &&
            (!accept_new || ep->closed)) break;
        if (now >= deadline) break;
        if (wake < 0 || deadline < wake) wake = deadline;
        if (can_take && ep->timer_count && ep->timers[0]->deadline < wake)
            wake = ep->timers[0]->deadline;
        endpoint_wait_until(ep, wake);
    }
    pthread_mutex_unlock(&ep->mutex);

    if (fiber) {
        k_fiber_carrier_run(carrier, fiber);
        return 1;
    }
    if (task) {
        fiber = k_fiber_create(carrier, managed_task_entry, task);
        if (!fiber) {
            /* Admitted work is never dropped: degrade to running it on the
             * carrier itself, where a blocking wait blocks the carrier. */
            __k_executor_report_failure(9, -ENOMEM);
            dispose_task(task, true);
            return 1;
        }
        k_fiber_carrier_run(carrier, fiber);
        return 1;
    }
    k_fiber_carrier_leave(ep->sched);
    return 0;
}

static int serve(KEndpoint* ep, KTask** lane) {
    if (ep->sched) {
        int rc = managed_step(ep, lane, true, false, INT64_MAX);
        if (rc != -EAGAIN) return rc;
    }
    return take_and_run(ep, lane, -1, false);
}

int __k_native_queue_dequeue_and_run(void* queue) {
    if (!queue) return 0;
    KEndpoint* ep = queue;
    return serve(ep, &ep->head);
}

int k_executor_serve_deliveries(void* queue) {
    if (!queue) return 0;
    KEndpoint* ep = queue;
    return serve(ep, &ep->deliveries);
}

void __k_native_queue_drain_carrier(void* queue) {
    if (!queue) return;
    KEndpoint* ep = queue;
    if (!ep->sched || ep->creator_pid != getpid()) return;
    while (managed_step(ep, &ep->head, false, false, INT64_MAX) > 0) {}
}
int __k_native_queue_size(void* queue) {
    if (!queue) return 0;
    KEndpoint* ep = queue;
    if (ep->creator_pid != getpid()) return 0;
    pthread_mutex_lock(&ep->mutex);
    int count = (int)ep->count;
    pthread_mutex_unlock(&ep->mutex);
    return count;
}
int __k_native_queue_is_closed(void* queue) {
    if (!queue) return 1;
    KEndpoint* ep = queue;
    if (ep->creator_pid != getpid()) return 1;
    pthread_mutex_lock(&ep->mutex);
    bool closed = ep->closed;
    pthread_mutex_unlock(&ep->mutex);
    return closed;
}
void* __k_native_queue_get_lease(void* queue) {
    if (!queue) return NULL;
    __k_native_queue_retain(queue);
    return &((KEndpoint*)queue)->lease;
}
void __k_executor_lease_retain(void* lease) { k_executor_lease_retain(lease); }
void __k_executor_lease_release(void* lease) { k_executor_lease_release(lease); }
int __k_executor_lease_submit(void* lease, KCallable run,
                             KCallable drop, void* arg) {
    if (run.ctx || drop.ctx) {
        k_callable_drop(drop, arg);
        return -EINVAL;
    }
    KExecutorLease* target = lease;
    /* Submitted from K code, as opposed to a runtime delivery: a user task. */
    if (target && target->ops == &endpoint_ops)
        return enqueue(target->ctx, (void (*)(void*))run.fn,
                       (void (*)(void*))drop.fn, arg, 0, 0, true);
    return k_executor_lease_submit(target, (void (*)(void*))run.fn,
                                   (void (*)(void*))drop.fn, arg);
}

static void direct_release(KExecutorLease* lease) {
    if (atomic_fetch_sub_explicit(&lease->refs, 1u, memory_order_acq_rel) == 1u)
        free(lease);
}
static int direct_submit(KExecutorLease* lease, void (*run)(void*),
                         void (*drop)(void*), void* arg) {
    (void)lease;
    /* I/O dispatch must hop off the reaper before selecting a direct lease. */
    if (k_io_runtime_is_reaper()) {
        if (drop) drop(arg);
        return -EDEADLK;
    }
    if (run) run(arg);
    if (drop) drop(arg);
    return 0;
}
static const KExecutorLeaseOps direct_ops = {
    endpoint_retain, direct_release, direct_submit
};
void* __k_executor_lease_create_direct(void) {
    KExecutorLease* lease = calloc(1, sizeof(*lease));
    if (lease) {
        lease->ops = &direct_ops;
        atomic_init(&lease->refs, 1u);
    }
    return lease;
}

void* __k_event_loop_create(void) { return __k_native_queue_create(); }
void __k_event_loop_release(void* loop) { __k_native_queue_release(loop); }
void* __k_event_loop_lease(void* loop) { return __k_native_queue_get_lease(loop); }
int __k_event_loop_submit(void* loop, KCallable run,
                          KCallable drop, void* arg, int64_t delay) {
    if (run.ctx || drop.ctx) {
        k_callable_drop(drop, arg);
        return -EINVAL;
    }
    return enqueue(loop, (void (*)(void*))run.fn, (void (*)(void*))drop.fn,
                   arg, 0, delay, false);
}
/* ── Managed EventLoop: tasks are fibers of the pumping thread ──────────── */

/* Managed loops whose suspended tasks are pinned to the calling thread. */
static _Thread_local KEndpoint* t_owned_loops;

/* Record whether the pumping thread still holds suspended tasks.  They keep
 * the endpoint referenced: a fiber stack can never be abandoned. */
static void loop_leave(KEndpoint* ep) {
    unsigned resident = k_fiber_carrier_leave(ep->sched);
    bool unpin = false;
    pthread_mutex_lock(&ep->mutex);
    if (resident && !ep->owner) {
        ep->owner = k_sync_current_thread_id();
        endpoint_retain(&ep->lease);
        ep->owned_next = t_owned_loops;
        t_owned_loops = ep;
    } else if (!resident && ep->owner) {
        ep->owner = 0;
        unpin = true;
        KEndpoint** link = &t_owned_loops;
        while (*link && *link != ep) link = &(*link)->owned_next;
        if (*link) *link = ep->owned_next;
    }
    pthread_mutex_unlock(&ep->mutex);
    if (unpin) endpoint_release(&ep->lease);
}

/* Suspended tasks are pinned to their thread: nobody else may pump. */
static bool loop_owned_elsewhere(const KEndpoint* ep) {
    return ep->owner && ep->owner != k_sync_current_thread_id();
}

static int loop_run_once(KEndpoint* ep, int64_t timeout) {
    if (k_fiber_current()) return -EDEADLK;
    int64_t now = k_monotonic_nanos();
    int64_t deadline = timeout < 0 || timeout > INT64_MAX - now
                     ? INT64_MAX : now + timeout;
    pthread_mutex_lock(&ep->mutex);
    bool busy = ep->running || ep->stepping || loop_owned_elsewhere(ep);
    if (!busy) ep->stepping = true;
    pthread_mutex_unlock(&ep->mutex);
    if (busy) return -EBUSY;
    int rc = managed_step(ep, &ep->head, true, true, deadline);
    loop_leave(ep);
    pthread_mutex_lock(&ep->mutex);
    ep->stepping = false;
    pthread_cond_broadcast(&ep->changed);
    pthread_mutex_unlock(&ep->mutex);
    /* No carrier, hence nothing suspended: run the task unmanaged. */
    return rc == -EAGAIN ? take_and_run(ep, &ep->head, timeout, true) : rc;
}

/* Serve the loop until it is closed and no task is suspended any more. */
static int loop_run(KEndpoint* ep) {
    if (k_fiber_current()) return -EDEADLK;
    pthread_mutex_lock(&ep->mutex);
    int rc = 0;
    bool serve = !ep->running && !ep->stepping && (!ep->closed || ep->owner);
    if (serve && loop_owned_elsewhere(ep)) {
        rc = -EBUSY;
        serve = false;
    }
    if (serve) {
        ep->running = true;
        ep->run_thread = k_sync_current_thread_id();
    }
    pthread_mutex_unlock(&ep->mutex);
    if (!serve) return rc;
    for (;;) {
        int step = managed_step(ep, &ep->head, true, true, INT64_MAX);
        if (step == -EAGAIN) step = take_and_run(ep, &ep->head, -1, true);
        if (step <= 0) break;
    }
    loop_leave(ep);
    pthread_mutex_lock(&ep->mutex);
    ep->running = false;
    pthread_cond_broadcast(&ep->changed);
    pthread_mutex_unlock(&ep->mutex);
    return 0;
}

void* __k_event_loop_create_managed(void) { return __k_native_queue_create_managed(); }

bool k_event_loop_pump_owned(int64_t timeout) {
    if (k_fiber_current()) return false;
    bool served = false;
    for (KEndpoint* ep = t_owned_loops; ep;) {
        KEndpoint* next = ep->owned_next; /* pumping may only unlink `ep` */
        __k_native_queue_retain(ep);
        served |= loop_run_once(ep, timeout) != -EBUSY;
        __k_native_queue_release(ep);
        ep = next;
    }
    return served;
}

bool k_event_loop_is_stranded(const KFiberScheduler* sched) {
    if (!sched || sched == k_fiber_current_scheduler()) return false;
    for (const KEndpoint* ep = t_owned_loops; ep; ep = ep->owned_next)
        if (ep->sched == sched) return true;
    return false;
}

void __k_event_loop_finalize(void* loop) {
    if (!loop) return;
    KEndpoint* ep = loop;
    if (ep->creator_pid != getpid()) return;
    __k_event_loop_run(loop);
    if (!ep->sched) return;
    pthread_mutex_lock(&ep->mutex);
    /* A run() in progress still serves the tasks it could not end here. */
    bool abandoned = !ep->running &&
                     k_fiber_scheduler_other_residents_locked(ep->sched) != 0u;
    pthread_mutex_unlock(&ep->mutex);
    if (abandoned) {
        fputs("K runtime: FiberEventLoop destroyed with suspended tasks it cannot end; "
              "destroy it outside its tasks on the thread that pumps it\n", stderr);
        abort();
    }
}

int __k_event_loop_run_once(void* loop, int64_t timeout) {
    if (!loop) return 0;
    KEndpoint* ep = loop;
    if (ep->creator_pid != getpid()) return -ENOTSUP;
    __k_native_queue_retain(ep);
    int rc;
    if (ep->sched) {
        rc = loop_run_once(ep, timeout);
    } else {
        pthread_mutex_lock(&ep->mutex);
        bool running = ep->running;
        pthread_mutex_unlock(&ep->mutex);
        rc = running ? -EBUSY : take_and_run(ep, &ep->head, timeout, true);
    }
    __k_native_queue_release(ep);
    return rc;
}
int __k_event_loop_run(void* loop) {
    if (!loop) return 0;
    KEndpoint* ep = loop;
    if (ep->creator_pid != getpid()) return 0;
    __k_native_queue_retain(ep);
    if (ep->sched) {
        int rc = loop_run(ep);
        __k_native_queue_release(ep);
        return rc;
    }
    pthread_mutex_lock(&ep->mutex);
    if (ep->running || ep->stepping || ep->closed) {
        pthread_mutex_unlock(&ep->mutex);
        __k_native_queue_release(ep);
        return 0;
    }
    ep->running = true;
    ep->run_thread = k_sync_current_thread_id();
    pthread_mutex_unlock(&ep->mutex);
    while (take_and_run(ep, &ep->head, -1, true) > 0) {}
    pthread_mutex_lock(&ep->mutex);
    ep->running = false;
    pthread_cond_broadcast(&ep->changed);
    pthread_mutex_unlock(&ep->mutex);
    __k_native_queue_release(ep);
    return 0;
}
void __k_event_loop_stop(void* loop) {
    if (!loop) return;
    KEndpoint* ep = loop;
    if (ep->sched && ep->creator_pid == getpid()) {
        /* Suspended tasks cannot be dropped: interrupt them so they end.  Only
         * once, to leave their cleanup waits alone on a repeated stop. */
        pthread_mutex_lock(&ep->mutex);
        if (!ep->closed) {
            ep->closed = true;
            k_fiber_scheduler_cancel_locked(ep->sched);
        }
        pthread_mutex_unlock(&ep->mutex);
    }
    __k_native_queue_close(loop);
    __k_native_queue_clear(loop);
}
int __k_event_loop_is_running(void* loop) {
    if (!loop) return 0;
    KEndpoint* ep = loop;
    if (ep->creator_pid != getpid()) return 0;
    pthread_mutex_lock(&ep->mutex);
    bool running = ep->running && !ep->closed;
    pthread_mutex_unlock(&ep->mutex);
    return running;
}
int __k_event_loop_is_closed(void* loop) { return __k_native_queue_is_closed(loop); }
