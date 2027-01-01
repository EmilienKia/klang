/*
 * K Language runtime — blocking lane for native calls of managed tasks
 * Copyright 2026 Emilien Kia
 * Licensed under the Apache License, Version 2.0.
 */
#define _GNU_SOURCE
#include "blocking_lane.h"
#include "fiber_runtime.h"
#include "park_lot.h"
#include "runtime_thread.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>

#define K_LANE_MAX_THREADS  512u
#define K_LANE_MAX_IDLE     4u
#define K_LANE_IDLE_SECONDS 10
#define K_LANE_STACK_SIZE   (512u * 1024u)

typedef struct KLaneJob {
    void (*fn)(void*);
    void* arg;
    int err;
    bool done;        /* guarded by lot.lock */
    KParkLot lot;
    struct KLaneSerial* serial; /* NULL: unordered */
    struct KLaneJob* next;
} KLaneJob;

/* Calls pending on one key.  It exists while a helper serves that key, and that
 * helper alone advances it: ordering never depends on a caller resuming. */
typedef struct KLaneSerial {
    const void* key;
    KLaneJob* head;
    KLaneJob* tail;
    struct KLaneSerial* link;
} KLaneSerial;

static pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_work;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static KLaneJob* g_queue;   /* every queued job is claimed by an idle worker */
static KLaneSerial* g_serials;
static unsigned g_idle;     /* waiting workers not claimed by a queued job */
static unsigned g_threads;
static volatile sig_atomic_t g_fork_child;

static void lane_atfork_child(void) { g_fork_child = 1; }

static void lane_init(void) {
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&g_work, &attr);
    pthread_condattr_destroy(&attr);
    /* Helpers do not exist in a forked child. */
    pthread_atfork(NULL, NULL, lane_atfork_child);
}

/* g_mutex held. */
static KLaneSerial** serial_find_locked(const void* key) {
    KLaneSerial** link = &g_serials;
    while (*link && (*link)->key != key) link = &(*link)->link;
    return link;
}

/* The next call of the same key, or NULL after retiring the queue. */
static KLaneJob* serial_next(KLaneSerial* serial) {
    pthread_mutex_lock(&g_mutex);
    KLaneJob* next = serial->head;
    if (next) {
        serial->head = next->next;
        if (!serial->head) serial->tail = NULL;
    } else {
        *serial_find_locked(serial->key) = serial->link;
        free(serial);
    }
    pthread_mutex_unlock(&g_mutex);
    return next;
}

/* Run a job and every call queued behind it. */
static void lane_drain(KLaneJob* job) {
    while (job) {
        errno = job->err;
        job->fn(job->arg);
        job->err = errno;
        /* Retire the queue before waking: the caller then sees it idle. */
        KLaneJob* next = job->serial ? serial_next(job->serial) : NULL;
        pthread_mutex_lock(&job->lot.lock);
        job->done = true;
        k_park_lot_wake_all(&job->lot);
        pthread_mutex_unlock(&job->lot.lock); /* the caller may now free the job */
        job = next;
    }
}

static void* lane_worker(void* first) {
    KLaneJob* job = first;
    for (;;) {
        lane_drain(job);
        pthread_mutex_lock(&g_mutex);
        if (g_idle >= K_LANE_MAX_IDLE) break;
        ++g_idle;
        struct timespec deadline;
        clock_gettime(CLOCK_MONOTONIC, &deadline);
        deadline.tv_sec += K_LANE_IDLE_SECONDS;
        int rc = 0;
        while (!g_queue && rc != ETIMEDOUT)
            rc = pthread_cond_timedwait(&g_work, &g_mutex, &deadline);
        if (!g_queue) {
            --g_idle;
            break;
        }
        job = g_queue;
        g_queue = job->next;
        pthread_mutex_unlock(&g_mutex);
    }
    --g_threads;
    pthread_mutex_unlock(&g_mutex);
    return NULL;
}

/* Append the job to a busy key: true.  Otherwise open the key's queue. */
static bool serial_append(KLaneJob* job, const void* key) {
    pthread_mutex_lock(&g_mutex);
    KLaneSerial* serial = *serial_find_locked(key);
    bool appended = serial != NULL;
    if (appended) {
        job->serial = serial;
        if (serial->tail) serial->tail->next = job;
        else serial->head = job;
        serial->tail = job;
    } else if ((serial = calloc(1, sizeof(*serial))) != NULL) {
        serial->key = key; /* on allocation failure the call stays unordered */
        serial->link = g_serials;
        g_serials = serial;
        job->serial = serial;
    }
    pthread_mutex_unlock(&g_mutex);
    return appended;
}

/* Hand the job to an idle worker or to a new one; false if neither exists. */
static bool lane_dispatch(KLaneJob* job) {
    pthread_mutex_lock(&g_mutex);
    if (g_idle) {
        --g_idle;
        job->next = g_queue;
        g_queue = job;
        pthread_cond_signal(&g_work);
        pthread_mutex_unlock(&g_mutex);
        return true;
    }
    bool room = g_threads < K_LANE_MAX_THREADS;
    if (room) ++g_threads;
    pthread_mutex_unlock(&g_mutex);
    if (!room) return false;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, K_LANE_STACK_SIZE);
    pthread_t thread;
    int rc = pthread_create(&thread, &attr, lane_worker, job);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        pthread_mutex_lock(&g_mutex);
        --g_threads;
        pthread_mutex_unlock(&g_mutex);
    }
    return rc == 0;
}

static bool lane_job_done(void* raw) { return ((KLaneJob*)raw)->done; }

static void blocking_call(const void* key, void (*fn)(void*), void* arg) {
    /* A task forbidden to suspend runs the call itself, unless it has to wait
     * behind earlier calls of the key. */
    if (!k_fiber_current() ||
        (k_runtime_thread_suspension_forbidden() &&
         (!key || !k_blocking_serial_busy(key)))) {
        fn(arg);
        return;
    }
    const int err = errno;
    pthread_once(&g_once, lane_init);
    KLaneJob job = { .fn = fn, .arg = arg, .err = err };
    if (g_fork_child || k_park_lot_init(&job.lot) != 0) {
        errno = err;
        fn(arg);
        return;
    }
    if (!key || !serial_append(&job, key)) {
        /* Without a helper, serve the call (and its queue) on the carrier. */
        if (!lane_dispatch(&job)) lane_drain(&job);
    }
    k_park_until(&job.lot, NULL, lane_job_done, NULL, &job, -1, false);
    k_park_lot_destroy(&job.lot);
    errno = job.err;
}

void k_blocking_call(void (*fn)(void* arg), void* arg) {
    blocking_call(NULL, fn, arg);
}

void k_blocking_call_serial(const void* key, void (*fn)(void* arg), void* arg) {
    blocking_call(key, fn, arg);
}

bool k_blocking_serial_busy(const void* key) {
    pthread_mutex_lock(&g_mutex);
    bool busy = *serial_find_locked(key) != NULL;
    pthread_mutex_unlock(&g_mutex);
    return busy;
}
