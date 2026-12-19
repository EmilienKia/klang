/*
 * K Language standard library -- private caller-OpenSSL-error-queue isolation
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#include "serialization_error_queue.h"

#include <openssl/async.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/types.h>

#include <pthread.h>

typedef struct {
    void (*call)(void *);
    void *arg;
    OSSL_LIB_CTX *context;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    int done;
    int ran;
    int restore_failed;
} queue_work;

static void *queue_worker(void *p) {
    queue_work *w = p;
    OSSL_LIB_CTX *previous;
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
    previous = OSSL_LIB_CTX_set0_default(w->context);
    if (previous && OSSL_LIB_CTX_set0_default(NULL) == w->context && ERR_peek_error() == 0) {
        w->call(w->arg);
        w->ran = 1;
    }
    if (previous && OSSL_LIB_CTX_set0_default(previous) != w->context) w->restore_failed = 1;
    ERR_clear_error();
    OPENSSL_thread_stop_ex(w->context);
    OPENSSL_thread_stop();
    pthread_mutex_lock(&w->mutex);
    w->done = 1;
    pthread_cond_signal(&w->condition);
    pthread_mutex_unlock(&w->mutex);
    return NULL;
}

/* 0 = call never ran, 1 = ran and scheduling was clean, 2 = ran but must be discarded. */
static int run_isolated(void (*call)(void *), void *arg) {
    queue_work w;
    pthread_t thread;
    int old_cancel;
    int result = 0;
    if (ASYNC_get_current_job() != NULL) return 0;
    if (pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old_cancel) != 0) return 0;
    w.call = call;
    w.arg = arg;
    w.done = 0;
    w.ran = 0;
    w.restore_failed = 0;
    w.context = OSSL_LIB_CTX_set0_default(NULL);
    if (w.context && pthread_mutex_init(&w.mutex, NULL) == 0) {
        if (pthread_cond_init(&w.condition, NULL) == 0) {
            if (pthread_create(&thread, NULL, queue_worker, &w) == 0) {
                pthread_mutex_lock(&w.mutex);
                while (!w.done) pthread_cond_wait(&w.condition, &w.mutex);
                pthread_mutex_unlock(&w.mutex);
                if (pthread_join(thread, NULL) != 0) {
                    pthread_detach(thread);
                    if (w.ran) result = 2;
                } else if (w.ran) {
                    result = w.restore_failed ? 2 : 1;
                }
            }
            if (pthread_cond_destroy(&w.condition) != 0 && result == 1) result = 2;
        }
        if (pthread_mutex_destroy(&w.mutex) != 0 && result == 1) result = 2;
    }
    if (pthread_setcancelstate(old_cancel, NULL) != 0 && result == 1) result = 2;
    return result;
}

int k_serialization_error_queue_run(void (*call)(void *), void (*rollback)(void *), void *arg) {
    int r;
    if (ERR_peek_error() == 0) {
        call(arg);
        return K_ERRQ_STARTED;
    }
    r = run_isolated(call, arg);
    if (r == 1) return K_ERRQ_STARTED;
    if (rollback) rollback(arg);
    return r == 2 ? K_ERRQ_FAILED_AFTER_RUN : K_ERRQ_NOT_STARTED;
}
