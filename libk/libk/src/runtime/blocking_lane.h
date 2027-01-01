/*
 * K Language runtime — blocking lane for native calls of managed tasks
 * Copyright 2026 Emilien Kia
 * Licensed under the Apache License, Version 2.0.
 */

/*
 * A managed task must not block its carrier in a native call.  The lane runs
 * such calls on helper threads while the task is suspended.
 *
 * Deadlock safety: an unordered call is never queued behind a busy helper,
 * since it may be what would unblock that helper (e.g. the two ends of a FIFO).
 * Helpers are started on demand and only a few stay idle.  Their number is
 * bounded by the suspended callers and by a hard cap, beyond which (or if a
 * thread cannot be created) the call runs on the carrier.
 *
 * Ordered calls of one key form a queue that a single helper drains.  No task
 * ever holds the key, so a suspended task that is not resumed (an EventLoop
 * nobody pumps) delays neither other tasks nor threads.
 */

#ifndef KLANG_BLOCKING_LANE_H
#define KLANG_BLOCKING_LANE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Run fn(arg) without blocking a carrier, carrying errno both ways.  Outside a
 * managed task, or while suspension is forbidden, it is a direct call.  fn must
 * be plain C: no K code and no fiber-local state.  The wait is not
 * interruptible, as fn borrows arg.
 */
void k_blocking_call(void (*fn)(void* arg), void* arg);

/**
 * k_blocking_call() for calls sharing a handle (e.g. a FILE*): managed callers
 * of the same `key` reach it one at a time, in call order.
 */
void k_blocking_call_serial(const void* key, void (*fn)(void* arg), void* arg);

/** Whether ordered calls of `key` are pending or running. */
bool k_blocking_serial_busy(const void* key);

#ifdef __cplusplus
}
#endif

#endif /* KLANG_BLOCKING_LANE_H */
