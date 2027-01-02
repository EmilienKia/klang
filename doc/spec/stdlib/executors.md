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
| [`SingleThreadExecutor`](#5-singlethreadexecutor) | `class` | Manages a single worker thread starting tasks in priority/FIFO order, optionally one at a time. |
| [`ApplicationExecutor`](#11-application-executor) | `class` | The process-wide default executor, returned by `Application::executor()`. |
| [`RejectedExecutionException`](#6-rejectedexecutionexception) | `class` | Thrown when a task cannot be accepted for execution. |
| [`ExecutorLease`](#8-executorlease) | `class` | Strong, shareable endpoint for task and I/O callback delivery. |
| [`EventLoop`](#9-eventloop) | `class` | Serial FIFO executor with monotonic timers and blocking wakeup. |

See also [managed tasks](#10-managed-tasks), whose blocking operations do not
occupy a thread.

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
- **FIFO guarantee:** Tasks with identical priority are started in the order they were submitted.
- **Managed tasks:** every task is a [managed task](#10-managed-tasks). A task
  that waits leaves its worker free to start the next one, so tasks may finish in
  another order and more than $N$ tasks may be unfinished at once. It may also
  wait for work queued on the same pool.
- **Fault isolation:** An uncaught exception within a task does not terminate the worker thread.

> **A `ThreadPoolExecutor(1)` does not serialise its tasks.** While a task waits
> (a lock, a Future, `Thread::sleep`, I/O, `Thread::yield()`), the single worker
> runs other tasks, which can observe and modify the state the waiting task was
> working on. Use [`SingleThreadExecutor(false)`](#5-singlethreadexecutor) when
> at most one task must be in progress at a time, or protect the state with a
> `Mutex`.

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

A `ThreadPoolExecutor` with a single worker. Tasks are started one by one, by
priority and then in submission order.

```k
public class SingleThreadExecutor : public ThreadPoolExecutor {
public:
    SingleThreadExecutor();
    SingleThreadExecutor(managed: bool);
}
```

| Constructor | Tasks | While a task waits |
|-------------|-------|--------------------|
| `SingleThreadExecutor()`, `SingleThreadExecutor(true)` | [Managed tasks](#10-managed-tasks), the default. | The worker starts or resumes other tasks, so tasks may finish in another order and several may be unfinished at once. A task may wait for work queued on the same executor. |
| `SingleThreadExecutor(false)` | Plain calls on the worker thread. | The worker is blocked: the next task starts only once the current one has returned. A task must not wait for work queued on the same executor. |

Only `SingleThreadExecutor(false)` guarantees that at most one task is in
progress at any time. The default mode, like a `ThreadPoolExecutor(1)`, never
runs two tasks in parallel but interleaves them at their waits: protect state
shared across a wait with a `Mutex`.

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
| `static system() : ExecutorLease!` | Acquire the [application executor](#11-application-executor); throws `RejectedExecutionException` if unavailable or permanently stopped. |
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
which need not be the original I/O caller. System leases use the application executor;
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
blocks other tasks on the loop.
[Application exit](application.md#exit-lifecycle)
suppresses queued I/O callbacks and awaits running callback cleanup; application
code remains responsible for unrelated tasks and external workers.

---

## 10. Managed tasks

A **managed task** is a task whose blocking operations suspend the task instead
of blocking the thread running it. The tasks of a `ThreadPoolExecutor`, of a
`SingleThreadExecutor` unless created with `false`, and of the
[application executor](#11-application-executor), including the I/O callbacks it
delivers, are managed tasks. The tasks of a `SingleThreadExecutor(false)` or an
`EventLoop` are not.

- **Suspension:** in a managed task, `Future::get`, the
  [synchronisation primitives](synchronization.md), `Thread::sleep`,
  `Thread::join` and I/O waits suspend the task. Other tasks keep running, so a
  task may wait for work queued on the same executor.
- **Scheduling:** a task runs until it waits, calls `Thread::yield()` or returns,
  and is always resumed on the same thread.
- **No atomicity across suspension:** protect shared state, for example with a
  `Mutex`.
- **Task identity:** `Thread::current()` refers to the task, so interruption and
  joining act on the task. Lock ownership is also per task.
- **Thread-local storage:** `threadlocal` variables belong to the thread and are
  shared by the tasks running on it.
- **Lazy initialization:** while one task runs the initializer of a
  `threadlocal` variable or of a typed enum table, other tasks using it wait,
  suspended if the initializer is. A failed initialization is retried by the
  next user.
- **Stack:** each task has a stack as large as a thread's by default
  (`ulimit -s`, 8 MiB if unlimited, at most 64 MiB).
- **Blocking system calls:** legacy [file streams](io-file.md), standard
  streams and path operations do not block the thread; see
  [below](#blocking-system-calls-in-managed-tasks).
- **Limits:** code that blocks without going through the runtime (for example a
  foreign function, or loading a module) blocks its thread. A genuine dependency
  cycle between tasks still deadlocks.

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
  made, even if the caller is not resumed.
- **Sharing:** a stream call may suspend the task, so other tasks of the same
  thread can run between the calls of a sequence. As between threads, guard a
  stream shared by several tasks with a `Mutex`. The buffered adapters
  (`BufferedInputStream`, `BufferedOutputStream`, `BufferedReader`,
  `BufferedWriter`) lock each call, so a suspension inside one loses or
  duplicates no data. The application's standard output and error write each
  string in one call.
- **Interruption:** as on a thread, a task blocked in such a call is not woken
  by interruption.
- **Module loading:** loading and unloading shared modules never suspends: waits
  in their constructors and destructors block the thread.
- **Capacity:** at most 512 calls can be blocked this way at once; beyond that
  (or if no thread can be created) a call blocks its thread.

---

## 11. Application executor

[`Application::executor()`](application.md#executor--applicationexecutor) returns
the default executor of the process.

```k
public final class ApplicationExecutor : public Executor {
public:
    override const execute(task: !()) : void throws(RejectedExecutionException);
    override const execute(task: !(), priority: int) : void throws(RejectedExecutionException);
    override acquireLease() : ExecutorLease! throws(RejectedExecutionException);

    const cancelAll() : void;
    const awaitIdle(timeout: const Duration&) : bool throws(ThreadInterruptionException);
    const pendingTaskCount() : unsigned int;
}
```

- **Pool:** one pool, started by the first submission. `max(4, CPUs)` threads run
  tasks; other threads of the pool deliver I/O callbacks, so that tasks, even
  computing or blocked in foreign code, never delay them.
  `ExecutorLease::system()` designates the same executor.
- **Tasks:** they are [managed tasks](#10-managed-tasks). Scheduling is
  cooperative: a task that computes without ever waiting or yielding keeps its
  thread, delaying other tasks.
- **Lifetime:** it cannot be shut down by user code. It needs no `Application`
  instance. In an application, tasks must end before `main` does:
  [application exit](application.md#exit-lifecycle) reports and cancels
  leftovers, and rejects further submissions. An explicit runtime shutdown runs
  the remaining tasks and then rejects new ones.
- **Capacity:** at most 1024 user tasks can be waiting to start; further
  submissions throw `RejectedExecutionException`. I/O callbacks have a separate
  capacity.

### User tasks

The *user tasks* are those submitted through the application executor or a lease
returned by `ExecutorLease::system()`. I/O callbacks dispatched by the runtime
are not user tasks: the following methods ignore them.

| Method | Description |
|--------|-------------|
| `pendingTaskCount() : unsigned int` | Number of user tasks queued or started and not finished, including suspended ones. |
| `cancelAll() : void` | Drop queued user tasks, releasing their captures (their Futures are cancelled), and interrupt started ones. It does not wait for them to end, and later submissions are accepted. |
| `awaitIdle(timeout) : bool` | Wait until no user task is pending. Returns `false` if the timeout elapses first; a non-positive timeout polls once. Throws `ThreadInterruptionException` if the caller is interrupted, even when the executor is idle. |

Both may be called from a user task:

- `cancelAll()` does not drop or interrupt the calling task.
- `awaitIdle()` does not wait for the calling task, nor for other user tasks also
  waiting in `awaitIdle()`: it returns once every other user task has finished.
  A task must not wait for idleness *through* another thread or executor, which
  would be a dependency cycle.

```k
executor : ApplicationExecutor& = Application::executor();
result : Future<int>! = executor.execute<int>([]() : int { return 42; });
if (!executor.awaitIdle(Duration::ofSeconds(5L))) {
    executor.cancelAll();
}
```

---

## See Also

- [Threading and Time](threading.md)
- [Synchronisation Primitives](synchronization.md)
- [Proactive I/O and Runtime Lifecycle](io-async.md)
- [Standard Library Index](index.md)
