/*
 * K Language standard library -- private OpenSSL random backend
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#include "secure_random_ffi.h"

#include <openssl/async.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/rand.h>

#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

enum { DEFAULT_CHUNK = 1u << 20 };

static _Atomic(k_secure_random_backend) test_backend;
static atomic_size_t test_chunk;

static int openssl_backend(unsigned char *out, size_t length, int purpose) {
    /* NULL selects the default library context, like the other crypto bridges. */
    return purpose ? RAND_priv_bytes_ex(NULL, out, length, 0)
                   : RAND_bytes_ex(NULL, out, length, 0);
}

void __k_secure_random_set_backend(k_secure_random_backend backend) {
    atomic_store(&test_backend, backend);
}

void __k_secure_random_set_chunk(size_t chunk) {
    atomic_store(&test_chunk, chunk);
}

typedef struct {
    unsigned char *out;
    size_t length;
    int purpose;
    int status;
    int done;
    OSSL_LIB_CTX *context;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
} random_work;

static void generate(random_work *w) {
    k_secure_random_backend backend = atomic_load(&test_backend);
    if (!backend) backend = openssl_backend;
    size_t chunk = atomic_load(&test_chunk);
    if (!chunk) chunk = DEFAULT_CHUNK;
    size_t done = 0;
    w->status = K_SECURE_RANDOM_OPERATION;
    while (done < w->length) {
        size_t n = w->length - done < chunk ? w->length - done : chunk;
        if (backend(w->out + done, n, w->purpose) != 1) return;
        done += n;
    }
    w->status = K_SECURE_RANDOM_OK;
}

static void discard_work(void *arg) {
    random_work *w = arg;
    if (w->out && w->length) OPENSSL_cleanse(w->out, w->length);
    w->status = K_SECURE_RANDOM_OPERATION;
}

/* Runs under the caller's default context; only errors added here are cleared. */
static void execute_in_context(random_work *w) {
    OSSL_LIB_CTX *previous = OSSL_LIB_CTX_set0_default(w->context);
    if (previous && OSSL_LIB_CTX_set0_default(NULL) == w->context &&
        ERR_peek_error() == 0)
        generate(w);
    if (previous && OSSL_LIB_CTX_set0_default(previous) != w->context)
        discard_work(w);
    ERR_clear_error();
}

static void *worker(void *arg) {
    random_work *w = arg;
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
    execute_in_context(w);
    OPENSSL_thread_stop_ex(w->context);
    OPENSSL_thread_stop();
    pthread_mutex_lock(&w->mutex);
    w->done = 1;
    pthread_cond_signal(&w->condition);
    pthread_mutex_unlock(&w->mutex);
    return NULL;
}

static void run(random_work *w) {
    pthread_t thread;
    int old_cancel_state;
    w->status = K_SECURE_RANDOM_OPERATION;
    /* ASYNC jobs may be cancelled inside provider work; refuse before entering it. */
    if (ASYNC_get_current_job() != NULL) {
        discard_work(w);
        return;
    }
    if (pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old_cancel_state) != 0) {
        discard_work(w);
        return;
    }
    pthread_cleanup_push(discard_work, w);
    w->context = OSSL_LIB_CTX_set0_default(NULL);
    if (!w->context) goto done;
    /* An empty caller queue cannot lose entries: work inline, clear only new errors. */
    if (!ERR_peek_error()) {
        execute_in_context(w);
        goto done;
    }
    /* A nonempty queue is isolated on a worker so provider errors cannot evict it. */
    if (pthread_mutex_init(&w->mutex, NULL) != 0) goto done;
    if (pthread_cond_init(&w->condition, NULL) != 0) {
        pthread_mutex_destroy(&w->mutex);
        goto done;
    }
    if (pthread_create(&thread, NULL, worker, w) != 0) {
        pthread_cond_destroy(&w->condition);
        pthread_mutex_destroy(&w->mutex);
        goto done;
    }
    if (pthread_join(thread, NULL) != 0) {
        pthread_mutex_lock(&w->mutex);
        while (!w->done) pthread_cond_wait(&w->condition, &w->mutex);
        pthread_mutex_unlock(&w->mutex);
        pthread_detach(thread);
        discard_work(w);
    }
    pthread_cond_destroy(&w->condition);
    pthread_mutex_destroy(&w->mutex);
done:
    if (w->status != K_SECURE_RANDOM_OK) discard_work(w);
    pthread_setcancelstate(old_cancel_state, NULL);
    if (old_cancel_state == PTHREAD_CANCEL_ENABLE) pthread_testcancel();
    pthread_cleanup_pop(0);
}

int __k_secure_random_fill(unsigned char *out, uint64_t length, int purpose) {
    if ((purpose != 0 && purpose != 1) || (length && !out) || length > SIZE_MAX)
        return K_SECURE_RANDOM_INVALID;
    if (!length) return K_SECURE_RANDOM_OK;
    random_work w;
    memset(&w, 0, sizeof(w));
    w.out = out;
    w.length = (size_t)length;
    w.purpose = purpose;
    run(&w);
    return w.status;
}
