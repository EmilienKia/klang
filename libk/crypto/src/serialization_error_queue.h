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
#ifndef K_CRYPTO_SERIALIZATION_ERROR_QUEUE_H
#define K_CRYPTO_SERIALIZATION_ERROR_QUEUE_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Scheduler status, deliberately separate from the status of the native operation:
 * the operation reports its own result through its argument block.
 */
enum { K_ERRQ_STARTED = 0, K_ERRQ_NOT_STARTED = -1, K_ERRQ_FAILED_AFTER_RUN = -2 };

/*
 * Runs `call(arg)` so that OpenSSL errors it raises can never evict, change or unmark
 * the caller's error queue.
 *
 * - Empty caller queue: just calls `call(arg)` inline. Errors it adds are left for the
 *   consumer, which owns its error policy (keep diagnostics or clear them itself).
 * - Non-empty caller queue: runs on a short-lived worker thread (own empty queue) under
 *   the caller's default OSSL_LIB_CTX, then stops the thread-local OpenSSL state. The worker's own
 *   queue is always dropped; the caller's queue is untouched. The
 *   caller blocks until the worker is done, so `arg` may live on the stack.
 *
 * `call` must not throw or longjmp. Results:
 * - K_ERRQ_STARTED: `call` ran and scheduling/restoration was clean; results stand.
 * - K_ERRQ_NOT_STARTED: `call` never ran (ASYNC job, no default context, mutex/condition/
 *   thread creation or cancel-state failure).
 * - K_ERRQ_FAILED_AFTER_RUN: `call` ran to completion but pthread_join failed (the thread
 *   is detached; it is already done, so `arg` is safe), or a required context, cancel-state
 *   or synchronisation-object restoration failed. Its outputs must not be published.
 * In both failure cases `rollback(arg)`, when not NULL, runs on the calling thread so the
 * caller can discard anything `call` produced. The operation's own status stays in `arg`.
 */
int k_serialization_error_queue_run(void (*call)(void *), void (*rollback)(void *), void *arg);

#ifdef __cplusplus
}
#endif

#endif
