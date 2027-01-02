# How-To: Use the Fiber Runtime in a Low-Level Library

This guide is for library implementors who need to control where
[managed tasks](../spec/stdlib/executors.md#10-managed-tasks) run. Application
code must use the high-level executors, threads, synchronisation primitives and
I/O APIs instead.

The types below live in `::k::lowlevel` and have no root alias. They expose the
fiber engine directly and may change as the runtime evolves. Do not make them
part of a library's public API.

| Type | Use it to |
|------|-----------|
| `k::lowlevel::FiberPoolExecutor` | Run tasks in fibers over a dedicated pool of threads. |
| `k::lowlevel::FiberEventLoop` | Run tasks in fibers on a thread that you drive. |

## 1. Execution model

A managed task runs in its own cooperative fiber. The threads running fibers are
**carriers**.

- A task runs until it waits, calls `Thread::yield()` or returns. There is no
  preemption.
- A blocking wait (`Future::get`, the
  [synchronisation primitives](../spec/stdlib/synchronization.md),
  `Thread::sleep`, `Thread::join`, I/O waits) suspends the task, not its carrier.
- A task is only ever resumed by the carrier that started it.
- `Thread::current()`, interruption and lock ownership refer to the task.
- `threadlocal` variables belong to the carrier and are shared by the tasks
  interleaved on it.
- Initializers of `threadlocal` variables and typed enum tables may suspend.
  Compiled code calls the weak `__k_tls_once_*` and `__k_guard_*` hooks, which
  make other tasks wait without holding a lock across the initializer; without
  libk it falls back to the C++ guards.
- Nothing is atomic across a suspension: protect state shared between tasks, even
  on a single carrier.
- Each task has a guarded stack as large as a thread's by default (`ulimit -s`,
  8 MiB if unlimited, at most 64 MiB); the `K_FIBER_STACK_SIZE` environment
  variable, in bytes, overrides it.

On x86_64 and aarch64 Linux, fibers are switched without any system call. The
runtime uses `ucontext` instead on other architectures, when a hardware shadow
stack is active, or when the `K_FIBER_CONTEXT` environment variable is set to
`ucontext`. Foreign code must not rely on a per-task signal mask: by default the
mask belongs to the carrier, so a change made by a task stays in effect for the
other tasks of that carrier (with `ucontext`, each task has its own mask).
Floating-point control modes (rounding, exception masks) belong to the task.

Code that blocks without going through the runtime (a foreign function, loading a
module) blocks the carrier and every task pinned to it. Fibers do not break a
genuine dependency cycle between tasks. See
[blocking system calls](../spec/stdlib/executors.md#blocking-system-calls-in-managed-tasks)
for the calls handled by the runtime.

### Application executor and main

The default [application executor](../spec/stdlib/executors.md#11-application-executor)
is one fiber endpoint with two lanes: `max(4, CPUs)` carriers run user tasks and
four reserved carriers run only runtime deliveries (I/O callbacks), so a task
that does not suspend never delays them. A callback stays on its delivery carrier
across suspensions.

The application's `main` is a task without a fiber: it keeps the main thread and
its native stack, but has its own record for `Thread::current()` and
interruption. The main thread is not a carrier: a fiber started there would be
stranded whenever `main` computes or blocks in foreign code. `main` may drive a
`FiberEventLoop`.

## 2. `FiberPoolExecutor`

A [`ThreadPoolExecutor`](../spec/stdlib/executors.md#4-threadpoolexecutor) whose
worker threads are carriers. `ThreadPoolExecutor` currently behaves the same way;
use this type when a library depends on fiber execution.

```k
public class FiberPoolExecutor : public ThreadPoolExecutor {
public:
    FiberPoolExecutor(poolSize: unsigned int);
}
```

A task may wait for work queued on the same pool without deadlock, even with a
single carrier. `shutdownNow()` drops queued tasks; tasks already started finish.

```k
answer() : int throws(Throwable) {
    exec : k::lowlevel::FiberPoolExecutor(1);
    result : Future<int>! = exec.execute<int>([]() : int { return 42; });
    return result->get(Duration::ofSeconds(1L));
}
```

## 3. `FiberEventLoop`

An opt-in [`EventLoop`](../spec/stdlib/executors.md#9-eventloop) whose tasks are
managed tasks: each task, timer task and leased I/O callback runs in its own
fiber on the thread calling `run()` or `runOnce()`.

```k
public class FiberEventLoop : public k::io::EventLoop {
public:
    FiberEventLoop();
}
```

It has the `EventLoop` methods, with these differences.

- **Suspension:** a blocking wait suspends only the waiting task. Queued tasks,
  timers, callbacks and other suspended tasks keep progressing. Tasks start in
  FIFO order but may finish in another order.
- **`runOnce`:** starts one queued task or resumes one suspended task, until it
  ends or suspends again, and returns `true`. With nothing ready it waits like
  `EventLoop`; a timeout returns `false` and keeps tasks suspended.
- **No nested pumping:** `run()` and `runOnce()` called from a loop task, or
  from any other managed task, throw `IllegalStateException`.
- **Thread affinity:** while tasks are suspended, only the thread that started
  them may pump the loop; `run()` and `runOnce()` on another thread throw
  `IllegalStateException`. Suspended tasks progress only while it pumps.
- **`stop` / `shutdown`:** queued tasks, timers and later submissions are dropped
  or rejected as for `EventLoop`. Suspended tasks are never abandoned: the first
  stop interrupts each of them, except the task calling it, so interruptible
  waits throw `ThreadInterruptionException`. `run()` returns once all have ended.
  If the loop was pumped with `runOnce()`, call `run()` or `runOnce()` again on
  the same thread to end them. A stop also waits for
  [offloaded system calls](../spec/stdlib/executors.md#blocking-system-calls-in-managed-tasks)
  to return.
- **Destruction:** the destructor stops the loop and, on the owning thread,
  waits for suspended tasks to end. A task waiting uninterruptibly for an event
  that never happens keeps `run()` or the destructor waiting. Destroy the loop
  on the thread that pumps it: destroying it where suspended tasks can never end
  (on another thread while no `run()` serves the loop, or from another task of
  the owning thread) aborts the program with a diagnostic, as returning would
  leave their locks held forever.
- **Leased callbacks:** a callback delivered while a loop task waits runs during
  that wait. After `stop()`, delivery is rejected as for `EventLoop`, and Future
  publication is unaffected.
- **Runtime shutdown:** [shutdown](../spec/stdlib/io-async.md) waits for started
  callbacks. When it is called outside a task on the thread owning the loop
  (including at application exit), it pumps the loop itself until they end.
  **This also runs the loop's queued tasks and due timers.** Called from a task
  of the same thread, which cannot pump, while another loop of that thread holds
  a suspended callback, it throws `IllegalStateException` instead of hanging. A
  callback suspended in a loop owned by another thread still needs that thread to
  keep pumping.

## 4. Blocking calls in libk

How libk's blocking waits and system calls behave when made from a managed task.
A library that adds a blocking call must fit one of the first two rows.

| Calls | Behaviour |
|-------|-----------|
| Synchronisation primitives, `Future`, sleep, `join`, I/O operations, resolver, runtime shutdown | the task is suspended |
| Legacy file and standard streams, path and directory operations, mapped-buffer open/`force`/`load`, time zone data, cryptographic serialization files | run on a runtime helper thread while the task is suspended |
| Short local calls (`socket`, `bind`, `fcntl`, `close`, `getcwd`, `getrandom` once seeded, …) and C-only runtime locks | made directly |
| `ffi` and other foreign calls, module loading, page faults on mapped memory, runtime diagnostics on `stderr`, the default `EventLoop` | block the carrier |

The limitations of the runtime and the planned follow-ups are tracked in
`TODO.md`, section *Managed tasks (fiber runtime)*.
