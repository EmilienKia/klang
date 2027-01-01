# Executors and Thread Pools

> **Status:** Working Draft — 2026
> **Module:** `k` (base standard library, auto-imported)
> **Sources:** `libk/libk/src/executor.k`, `libk/libk/src/thread_exceptions.k`,
> `libk/libk/src/io/event_loop.k`

This document describes the **Executor framework** in the K standard library.
Executors decouple task submission from the mechanics of how and when each task will be run,
including thread creation, scheduling, and lifecycle management.

All these types live directly at the root of the standard library namespace (`::k`),
so they are usable without qualification or `using` directives.

Related documents: [Threading and Time](threading.md), [Synchronisation Primitives](synchronization.md).

---

## 1. Overview

| Type | Kind | Description |
|------|------|-------------|
| [`Executor`](#2-executor) | `interface` | Common contract for submitting callable tasks. |
| [`DirectExecutor`](#3-directexecutor) | `class` | Executes submitted tasks synchronously in the caller's thread. |
| [`ThreadPoolExecutor`](#4-threadpoolexecutor) | `class` | Manages a fixed pool of worker threads executing priority-queued tasks. |
| [`SingleThreadExecutor`](#5-singlethreadexecutor) | `class` | Manages a single worker thread executing tasks sequentially in priority/FIFO order. |
| [`FiberPoolExecutor`](#10-fiberpoolexecutor) | `class` | Thread pool whose tasks run in fibers, so blocking waits suspend the task instead of its thread. |
| [`RejectedExecutionException`](#6-rejectedexecutionexception) | `class` | Thrown when a task cannot be accepted for execution. |
| [`ExecutorLease`](#8-executorlease) | `class` | Strong, shareable endpoint for task and I/O callback delivery. |
| [`EventLoop`](#9-eventloop) | `class` | Serial FIFO executor with monotonic timers and blocking wakeup. |
| [`FiberEventLoop`](#fibereventloop) | `class` | `EventLoop` whose tasks run in fibers, so blocking waits suspend only the task. |

---

## 2. `Executor`

The base interface for task execution.

```k
public interface Executor {
    const execute(task: !()) : void throws(RejectedExecutionException);
    default const execute(task: !(), priority: int) : void throws(RejectedExecutionException) {
        execute(task);
    }
    acquireLease() : ExecutorLease! throws(RejectedExecutionException);
}
```

### Methods

| Method | Description |
|--------|-------------|
| `execute(task: !()) : void throws(RejectedExecutionException)` | Submits an owned callable task for execution with default priority (0). |
| `execute(task: !(), priority: int) : void throws(RejectedExecutionException)` | Submits an owned callable task with an explicit integer priority (higher value = higher priority). |
| `acquireLease() : ExecutorLease! throws(RejectedExecutionException)` | Retains an executor endpoint independently of the original K wrapper. A stopped endpoint rejects new work. |

The default `execute(command: Runnable+)` adapter contains exceptions from
`command.run()` and reports each failure once to standard error with
`origin=task.run` and the exception code. This applies when the adapter submits
to `DirectExecutor` too; the `Runnable` failure does not propagate to its caller.

---

## 3. `DirectExecutor`

Executes each submitted task synchronously within the calling thread.

Its raw callable overloads retain inline execution behavior. Execution through
an `ExecutorLease` contains task and cleanup failures at the native boundary
and reports them to standard error.

```k
public class DirectExecutor : public Executor {
public:
    DirectExecutor() -> default;
    override const execute(task: !()) : void throws(RejectedExecutionException);
    override const execute(task: !(), priority: int) : void throws(RejectedExecutionException);
    override acquireLease() : ExecutorLease! throws(RejectedExecutionException);
}
```

---

## 4. `ThreadPoolExecutor`

Manages a pool of $N$ worker threads that process tasks from an internal thread-safe priority queue.

- **Priority ordering:** Tasks with higher priority integers are dequeued before lower-priority tasks.
- **FIFO guarantee:** Tasks with identical priority are executed in the order they were submitted.
- **Fault isolation:** An uncaught exception within a task does not terminate the worker thread.

```k
public class ThreadPoolExecutor : public Executor {
public:
    ThreadPoolExecutor(poolSize: unsigned int);
    ~ThreadPoolExecutor();

    override const execute(task: !()) : void throws(RejectedExecutionException);
    override const execute(task: !(), priority: int) : void throws(RejectedExecutionException);
    override acquireLease() : ExecutorLease! throws(RejectedExecutionException);

    shutdown() : void;
    shutdownNow() : void;
    isShutdown() : bool;
    isTerminated() : bool;
    awaitTermination(timeout: Duration&) : bool throws(ThreadInterruptionException);

    getPoolSize() : unsigned int;
    getQueueSize() : unsigned int;
}
```

### Lifecycle Methods

| Method | Description |
|--------|-------------|
| `shutdown() : void` | Initiates an orderly shutdown: previously submitted tasks are executed, but new tasks are rejected. |
| `shutdownNow() : void` | Closes the executor and drops waiting tasks. Running tasks are not interrupted. |
| `isShutdown() : bool` | Returns `true` if the executor has been shut down. |
| `isTerminated() : bool` | Returns `true` if all tasks have completed following shutdown. |
| `awaitTermination(timeout: Duration&) : bool` | Blocks until all tasks complete or the timeout elapses. |

---

## 5. `SingleThreadExecutor`

A convenience subclass of `ThreadPoolExecutor` initialized with a pool size of 1.

```k
public class SingleThreadExecutor : public ThreadPoolExecutor {
public:
    SingleThreadExecutor() : ThreadPoolExecutor(1) {}
}
```

Guarantees sequential execution of tasks with at most one active task at any time.

---

## 6. `RejectedExecutionException`

Derived from `IllegalStateException` (checked exception with default error code 107).
Thrown by `execute()` when a task cannot be accepted (for example after `shutdown()`).

---

## 7. Example

```k
exec : SingleThreadExecutor;

exec.execute([]() {
    // Background work
}, 10); // Priority 10

exec.shutdown();
exec.awaitTermination(Duration::ofSeconds(5L));
```

---

## 8. `ExecutorLease`

An owning lease retains a native executor endpoint, not the K wrapper's address.
Destroying the originating wrapper must not leave a dangling callback target;
if destruction stops that executor, surviving leases reject new submissions.

| Method | Description |
|--------|-------------|
| `share() : ExecutorLease!` | Create another owning lease to the same endpoint. |
| `static system() : ExecutorLease!` | Acquire the process system callback executor; throws `RejectedExecutionException` if unavailable or permanently stopped. |
| `execute(task: !()) : void throws(RejectedExecutionException)` | Submit an owned task through this endpoint. |
| `execute(command: Runnable+) : void throws(RejectedExecutionException)` | Submit a borrowed Runnable adapter; the command must outlive execution. |

The default constructor creates an inactive lease; it must not be used as a
successful substitute when system acquisition fails. A lease consumes an owned
task on both acceptance and rejection. Its cleanup runs exactly once after
execution or task drop, including queue clearing; task/cleanup exceptions at
the native boundary are diagnosed rather than unwinding through C.

[Channel callbacks](io-async.md) accept `ExecutorLease&`. Explicit leases select
delivery, and omitted callback executors acquire `ExecutorLease::system()`.
There is no silent fallback to another executor. Later rejection is observable
through the `IoOperation` and still drops the completion capture once.
Future publication is independent of user callback dispatch.

A DirectExecutor lease runs inline on the thread dispatching that native task,
which need not be the original I/O caller. System leases use the callback pool;
EventLoop leases enqueue serial delivery. None performs the channel's transport
or DNS work. A callback must not block the native completion thread.

## 9. `EventLoop`

`k::io::EventLoop` is also available as the root alias `k::EventLoop`.
`EventLoopLease` extends `ExecutorLease` and has the corresponding root alias.
An EventLoop is an executor, not a readiness selector or a second I/O backend.

| Method | Description |
|--------|-------------|
| `acquireLease() : ExecutorLease!` | Retain the serial delivery endpoint. |
| `execute(task: !())` / `execute(task: !(), priority: int)` | Enqueue FIFO work; this executor ignores priority. |
| `execute(command: Runnable+)` / `execute(command: Runnable*)` / `submit(command: Runnable*)` | Enqueue a borrowed command. |
| `execute(command: Runnable*, cleanup: !())` | Enqueue a borrowed command with owned cleanup, including on drop. |
| `scheduleAfter(delay: const Duration&, task: !())` | Enqueue an owned timer task using a monotonic deadline. |
| `scheduleAfter(delay, command)` / `scheduleAfter(delay, command, cleanup)` | Timer equivalents for borrowed Runnable commands. |
| `runOnce() : bool` | Wait for and execute at most one ready task; return whether a task ran. |
| `runOnce(timeout: const Duration&) : bool` | Limit the wait; negative durations become zero. |
| `run()` | Run serially until stopped, waiting without active polling when idle. |
| `stop()` / `shutdown()` | Permanently close the endpoint, drop queued work and wake its waiter. |
| `const isRunning() : bool` / `const isShutdown() : bool` | Inspect execution and terminal shutdown state. |

Borrowed commands must outlive execution or their cleanup. Stop is not a reset:
surviving leases stay valid but reject further work. Task and cleanup failures
are contained and diagnosed like other native lease delivery.

I/O Futures can publish while an EventLoop task waits for them, because the
proactor does not need that loop to run a callback first. Such a wait still
blocks other tasks on the loop; use [`FiberEventLoop`](#fibereventloop) to avoid
that. [Application exit](application.md#exit-lifecycle)
suppresses queued I/O callbacks and awaits running callback cleanup; application
code remains responsible for unrelated tasks and external workers.

### `FiberEventLoop`

```k
public class FiberEventLoop : public EventLoop {
public:
    FiberEventLoop();
}
```

`k::io::FiberEventLoop` (root alias `k::FiberEventLoop`) is an opt-in
`EventLoop` whose tasks are [managed tasks](#10-fiberpoolexecutor): each task,
timer task and leased I/O callback runs in its own fiber on the thread calling
`run()` or `runOnce()`. It has the `EventLoop` methods, with these differences.

- **Suspension:** a blocking wait (`Future::get`, synchronisation primitives,
  `Thread::sleep`, `Thread::join`, I/O waits) suspends only the waiting task.
  Queued tasks, timers, callbacks and other suspended tasks keep progressing.
  Tasks start in FIFO order but may finish in another order.
- **No atomicity across suspension:** other loop tasks may run whenever a task
  waits or calls `Thread::yield()`. State shared across such a point must be
  protected, for example by a `Mutex`.
- **Task identity:** `Thread::current()`, interruption and lock ownership refer
  to the task. `threadlocal` variables belong to the pumping thread.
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
  the same thread to end them.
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
- **Runtime shutdown:** shutdown waits for started callbacks. When it is called
  outside a task on the thread owning the loop (including at application exit),
  it pumps the loop itself until they end. **This also runs the loop's queued
  tasks and due timers.** Called from a task of the same thread, which cannot
  pump, while another loop of that thread holds a suspended callback, it throws
  `IllegalStateException` instead of hanging. A callback suspended in a loop
  owned by another thread still needs that thread to keep pumping.

---

## 10. `FiberPoolExecutor`

A `ThreadPoolExecutor` whose worker threads are **carriers**: every task runs in
its own cooperative fiber (a *managed task*).

```k
public class FiberPoolExecutor : public ThreadPoolExecutor {
public:
    FiberPoolExecutor(poolSize: unsigned int);
}
```

- **Suspension instead of blocking:** in a managed task, `Future::get`, the
  [synchronisation primitives](synchronization.md), `Thread::sleep`,
  `Thread::join` and I/O waits suspend the task. Its carrier keeps running other
  tasks, so a task may wait for work queued on the same pool without deadlock.
- **Cooperative scheduling:** a task runs until it waits, calls
  `Thread::yield()` or returns. A task is resumed only by the carrier that
  started it.
- **Task identity:** `Thread::current()` refers to the task, so interruption and
  joining act on the task rather than on its carrier. Lock ownership is also per
  task.
- **Thread-local storage:** `threadlocal` variables belong to the carrier and are
  shared by the tasks interleaved on it.
- **Shutdown:** `shutdownNow()` drops queued tasks; tasks already started finish.
- **Stacks:** each task has a guarded stack of 2 MiB by default; the
  `K_FIBER_STACK_SIZE` environment variable overrides it.
- **Blocking system calls:** legacy [file streams](io-file.md), standard
  streams and path operations do not block the carrier; see
  [below](#blocking-system-calls-in-managed-tasks).
- **Limits:** code that blocks without going through the runtime (for example a
  foreign function, or loading a module) blocks its carrier. Fibers do not break
  a genuine dependency cycle between tasks.

The system executor used for default I/O callback delivery runs callbacks as
managed tasks too.

```k
exec : FiberPoolExecutor(1);
result : Future<int>! = exec.execute<int>([]() : int { return 42; });
value : int = result->get(Duration::ofSeconds(1L));
```

### Blocking system calls in managed tasks

Calls that may block in the operating system run on separate runtime threads
while the task is suspended. This covers legacy file and standard stream reads,
writes, flushes, opening and closing (including pipes and FIFOs), file system
path and directory operations, mapped-buffer open, `force` and `load`, time zone
data loading and cryptographic serialization files. Outside managed tasks these
calls are made directly, as before.

- **Results:** results, `errno`, exceptions and end-of-stream are unchanged.
- **Without suspension:** calls served by the stream buffer, and small writes to
  a descriptor that cannot block (a file, or a pipe, terminal or socket whose
  reader keeps up), such as unbuffered standard error, run directly.
- **Ordering:** calls on the same stream are executed in the order they were
  made, even if the caller is not resumed (a `FiberEventLoop` nobody pumps).
- **Sharing:** a stream call may suspend the task, so other tasks of the same
  carrier can run between the calls of a sequence. As between threads, guard a
  stream shared by several tasks with a `Mutex`. The buffered adapters
  (`BufferedInputStream`, `BufferedOutputStream`, `BufferedReader`,
  `BufferedWriter`) lock each call, so a suspension inside one loses or
  duplicates no data. The application's standard output and error write each
  string in one call.
- **Interruption:** as on a thread, a task blocked in such a call is not woken
  by interruption. A `FiberEventLoop` stop waits for the call to return.
- **Module loading:** loading and unloading shared modules never suspends: waits
  in their constructors and destructors block the carrier.
- **Capacity:** at most 512 calls can be blocked this way at once; beyond that
  (or if no thread can be created) a call blocks its carrier.

---

## See Also

- [Threading and Time](threading.md)
- [Synchronisation Primitives](synchronization.md)
- [Proactive I/O and Runtime Lifecycle](io-async.md)
- [Standard Library Index](index.md)
