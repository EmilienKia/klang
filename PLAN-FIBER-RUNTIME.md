# Fiber runtime — architecture, development and test plan (transient)

> Transient file: remove once the feature is developed and stabilized.
> Branch: `feature/fiber-runtime`.

## 1. Goal

Give libk a cooperative, fiber-based execution substrate so that every
*suspending* operation (Future waits, sync primitives, sleep, I/O Sync
adapters, join, ...) executed inside a **managed task** suspends the task
instead of blocking its carrier OS thread. Executor capacity can then no longer
be starved or deadlocked by blocking variants called from executor callbacks
(including proactor I/O callbacks). Later phases add compiler safe-point polls
for cooperative time slicing of CPU-bound K code.

Reference prototype: `testaio` `2a07226` (fibers) on top of `4f3a1dc`
(callback → Future → Sync layers). We port the stackful model, not its
scheduler (see the design analysis for the prototype's defects: ignored
timeouts, notify/switch race, unpinned migration, no parked-task shutdown).

## 2. Guarantees and non-goals

- **Managed wait guarantee**: a supported blocking operation in a managed task
  suspends the task, never its carrier; another admitted task can run, even on
  a one-carrier pool. Outside managed tasks behavior is unchanged.
- **Progress guarantee**: kernel completion, Future publication, timers,
  cancellation and waking an admitted waiter never depend on free capacity in a
  bounded user queue and never run user callbacks inline.
- **Fairness** (phase 5): opt-in compiler polls at loop back-edges / function
  entries; cooperative, not signal preemption.
- **Non-goals**: breaking true dependency cycles, pumping a caller-driven
  EventLoop nobody runs, preempting foreign native code.

## 3. Architecture

### 3.1 Fiber core (`runtime/fiber_runtime.[ch]`)

- Context backend, chosen once per process behind a private interface:
  - assembly (`fiber_context.[hS]`, x86_64 and aarch64 Linux): callee-saved
    registers, stack pointer and FP control words, no system call;
  - `ucontext` fallback: other architectures, active shadow stack (x86 CET,
    aarch64 GCS), or `K_FIBER_CONTEXT=ucontext`.
  With the assembly backend the signal mask is the carrier's (not per fiber) and
  the x87 status word is not switched.
- Stacks: `mmap` reservation (default `ulimit -s` as for threads, 8 MiB if
  unlimited, at most 64 MiB; `K_FIBER_STACK_SIZE` override,
  `MAP_NORESERVE`, demand-paged) with a 64 KiB `PROT_NONE` guard region at the
  low end (K code has no stack probes). Stacks are pooled per scheduler and
  released when the scheduler is destroyed.
- **Pinning**: a started fiber only ever resumes on the carrier that started
  it. TLS addresses cached by compiled code stay valid across a suspension.
- **Logical thread record**: each *task* gets a fresh, refcounted
  `KRuntimeThread` record (own interrupt token / futex word / state). While the
  fiber runs, `k_current_thread` points to it, so `Thread.current()`,
  `Thread.interrupted()`, `Thread.sleep()`, interruptible waits and
  `Thread.current().interrupt()` all act on the *task*, like virtual threads.
  `Thread.current()` in a task returns an owned handle retaining the record;
  when the task ends the record becomes TERMINATED (join returns) and is
  detached from the fiber under its `fiber_mutex`, so stale interrupts are
  harmless and never reach a recycled fiber.
- **Per-switch state** saved/restored by the scheduler:
  - `k_current_thread` (logical record),
  - sync ownership identity (`k_sync_current_thread_id` → fiber id),
  - Itanium C++ ABI `__cxa_eh_globals` (`caughtExceptions`,
    `uncaughtExceptions`; layout fixed by the Itanium ABI §2.2.2 — both
    libstdc++ and libc++abi on non-ARM-EABI targets), so a fiber may suspend
    inside a `catch` body or a cleanup pad without corrupting another fiber's
    catch stack,
  - K thrown-typeinfo slots (`__k_thrown_typeinfo_chain_addr/addr`),
  - the I/O callback execution context and callback-cleanup flag
    (`io_operation.c`),
  - `errno`.
- Native K `thread_local` and runtime TLS destructors remain **carrier**
  scoped (documented).

### 3.2 Park word abstraction

All runtime blocking already funnels into "wait while my token futex word
equals the sampled generation" (`park_lot.c`, `runtime_thread.c` sleep) and
"bump word + futex wake" (`k_park_lot_wake_all`, `k_thread_interrupt`).
Introduce:

- `k_park_word_wait(self, expected, rel_timeout)`: futex wait for OS threads,
  fiber park for fiber records.
- `k_park_word_wake(t)`: futex wake for OS threads, fiber unpark for fiber
  records.

Fiber park protocol (no lost wake-up, no double resume):

1. fiber samples `gen` under the primitive lock (unchanged), releases it, calls
   `k_park_word_wait` → marks `PARKING`, switches to the scheduler stack;
2. scheduler (own stack) takes the scheduler lock, re-reads the word: changed →
   `READY` (requeued), else `PARKED` (+ deadline in the timer heap);
3. waker bumps the word (release) *then* takes the scheduler lock: `PARKED` →
   `READY` + enqueue + signal; `PARKING` → nothing (step 2 sees the bump);
   `READY`/`RUNNING` → nothing.

Timeouts: the carrier keeps a min-heap of parked deadlines and sleeps until the
earliest; an expired fiber becomes `READY` and its wait loop re-evaluates (same
semantics as `ETIMEDOUT` from the futex).

### 3.3 Managed executor endpoints (`executor_runtime.c`)

- Endpoint lock becomes a raw `pthread_mutex` + monotonic `pthread_cond`
  (scheduler-internal locks must never park a fiber).
- A managed endpoint runs each dequeued task in a fiber; each carrier has a
  local ready list of resumed fibers (pinned) and an idle wait covering: shared
  queue, local ready list, earliest park deadline, close.
- Worker loop keeps the K `WorkerRunnable` shape; `dequeue_and_run` performs
  one scheduling step; `__k_native_queue_drain_carrier` finishes resident
  fibers after `shutdownNow()` stopped the worker loop (a parked task is an
  active task; stacks are never abandoned).
- Public surface: `FiberPoolExecutor(poolSize)` (opt-in). Defaults unchanged
  until phase 6.
- `FiberEventLoop` (opt-in `EventLoop` subclass): the run()/runOnce() caller is
  the only carrier. `runOnce` is one scheduling step. Suspended tasks pin the
  loop to that thread and keep the endpoint referenced; pumping from a managed
  task is rejected (no nested pumping). The first stop() drops queued work and
  interrupts suspended tasks; run(), or the destructor, ends them. Leased I/O
  callbacks are ordinary loop tasks.

### 3.4 I/O, lifecycle, time slicing

See the design analysis (session artifact) — phases 3–5 below.

## 4. Development plan

- [x] **0. Baseline and repro**
  - [x] Feature branch, transient plan
  - [x] Baseline build + executor/thread-io tests
  - [x] Characterization test: nested same-executor Future wait times out on
        `SingleThreadExecutor` (blocking semantics preserved for unmanaged,
        since 5e `SingleThreadExecutor(false)`)
- [x] **1. Fiber core and pinned scheduler**
  - [x] `fiber_runtime.[ch]`: context backend, guarded stacks, fiber records,
        per-switch state save/restore, scheduler-side lock/cond
  - [x] Managed endpoint mode in `executor_runtime.c` (pthread lock, fiber
        per task, local ready list, yield, drain)
  - [x] `Thread.yield()` yields a managed task
  - [x] `FiberPoolExecutor` in `executor.k`
  - [x] Native tests (switch integrity, yield ordering, exceptions across
        switches, identity, drain, guard page in a child process)
  - [x] K tests (FiberPoolExecutor basic, Future, yield interleaving,
        shutdownNow, exceptions in tasks)
- [x] **2. Fiber-aware park, deadlines, identity**
  - [x] `k_park_word_wait/wake` used by `park_lot.c`, sleep and interrupt
  - [x] Fiber deadline heap; sync identity per fiber
  - [x] Regressions: nested same-executor Future wait on a one-carrier
        `FiberPoolExecutor`; mutex/condition between fibers of one carrier;
        mutex stress fibers+threads; interrupt of a parked task; timed wait;
        catch-body suspension (K and C++)
- [x] **3. Managed I/O dispatch and shutdown**
  - [x] System dispatch executor managed (carriers drain resident fibers)
  - [x] `KWaitCond`: `waitQuiescent` and callback-drop waits park fibers
  - [x] I/O execution context switched per fiber; refcounted task records
        (review findings)
  - [x] `getIoSync` quiescence inside catch handlers: no longer an issue, the
        C++ caught-exception stack is switched per fiber (kept as is)
  - [x] Regressions: 8 blocking system callbacks rendezvous (> 4 carriers);
        waitQuiescent + Sync in a one-carrier managed task
  - [x] Shutdown from managed tasks: coordinator marker switched per fiber,
        concurrent callers park instead of blocking their carrier
  - [x] Regressions: shutdown with callbacks parked in fibers, including new
        I/O submitted during shutdown; interrupted/closed `readFullySync` in a
        one-carrier task (partial bytes, quiescence); blocking Direct-lease
        callbacks from managed dispatch
- [x] **4. Whole-runtime suspension and blocking isolation**
  - [x] 4a. `Thread.join` (plain/timed) and thread destruction suspend managed
        tasks (joiners wait on a per-record park lot); Future publication lock
        parks instead of holding a pthread mutex across K payload assignment
  - [x] 4a. Fixes found on the way: interrupt did not wake `join`; timed join
        deadline restarted on every wake-up (wall clock); non-positive join
        timeout waited forever; park lot could lose an interrupt and overflowed
        on huge timeouts; destroying a never-created runtime thread crashed
  - [x] 4b. Opt-in `FiberEventLoop` (default `EventLoop` unchanged): suspension
        of loop tasks, join/condition waits, stop/shutdown, leased callbacks
  - [x] 4c. Blocking lane (`runtime/blocking_lane.[ch]`) for legacy
        stdio/file streams, path/directory operations, mapped-buffer calls, time
        zone data and crypto serialization files
  - [x] 4c. Resolver: separate DNS and control lanes
  - [x] 4c. Shutdown parks in managed tasks during the kernel drain and pumps
        `FiberEventLoop`s owned by its thread
  - [x] 4c. Blocking-call inventory (section 5)
  - [x] Review fixes: close() detaches first; stream ordering no longer depends
        on fiber resumption; non-blocking writes stay inline; buffered adapters
        locked; no suspension around the loader; shutdown rejects stranded
        callbacks from a task; destroying an uncompletable FiberEventLoop aborts
- [x] **Compiler safe-point polls** (opt-in): implemented and tested, then parked
      on `feature/safepoint-polls` (not part of the default plan; measured
      overhead up to x8.5). See `PLAN-SAFEPOINT-POLLS.md` on that branch.
- [x] **5. Default application executor, hidden fiber engine**
  - [x] 5a. Hide the engine: `FiberPoolExecutor`/`FiberEventLoop` move to
        `k::lowlevel` (no root alias), removed from the stdlib user docs and
        documented for library implementors (`doc/howtos/fiber-runtime.md`)
  - [x] 5b. Default application executor: one managed pool
        (`max(4, CPUs)` carriers, lazily started) that also delivers I/O
        callbacks (`ExecutorLease::system()`), public `Application::executor()`
        with `cancelAll()`, `awaitIdle(timeout)` and pending-task count;
        `ThreadPoolExecutor` tasks run in fibers
        - User tasks (`Application::executor()`, `ExecutorLease::system()`) are
          tracked in the system endpoint, with their own 1024 queue capacity
  - [x] 5c. `main` runs as a task pinned to the main thread, on its native stack
        (unchanged stack size, TLS, exception propagation, no compiler change)
        - A fiber-less task record set by `__k_application_activate`; the main
          thread serves no tasks (they would be stranded while `main` computes)
        - I/O deliveries have 4 reserved carriers, apart from the user ones
  - [x] 5d. Leftover tasks when `main` returns or throws are a program error:
        diagnostic (after a 50 ms grace), then cancel (drop queued, interrupt
        started, cancelling in-flight I/O without stopping the runtime) and wait
        with periodic warnings, rejecting new tasks, before
        I/O shutdown, stream flush and `Application` destruction
  - [x] 5e. `SingleThreadExecutor` runs managed tasks by default;
        `SingleThreadExecutor(false)` keeps the platform worker thread and its
        one-task-at-a-time guarantee
  - Decided (user): `EventLoop` is unchanged, and a `ThreadPoolExecutor(1)` does
        not serialise its tasks
- [ ] **6. Stabilization, performance, stress tests, docs**
  - [x] 6a. Assembly context switch instead of `swapcontext` (x86_64, aarch64),
        `ucontext` fallback, both backends tested (`libk-tests-fiber[-ucontext]`),
        hidden benchmark `[.bench]`. The aarch64 path is not built or run here.
  - [x] 6b. Lazy initialization: enum tables and `threadlocal` initializers
        that suspend make contenders wait without blocking their carrier (weak
        `__k_guard_*` / `__k_tls_once_*` hooks, C++ guards without libk)
  - [x] 6b. Seeded stress tests (`libk-tests-fiber-stress`)
  - [ ] 6c. Final documentation, remove this file

## 5. Blocking-call inventory and known limitations

Classification of the blocking waits and system calls made by libk from a managed
task:

| Calls | Class |
|-------|-------|
| Park lot, sync primitives, Future, sleep, join, `KWaitCond` (`waitQuiescent`, callback drop, shutdown, kernel drain) | managed-safe (parks) |
| io_uring operations; resolver DNS and control jobs on their own workers | managed-safe |
| Legacy file/stdio streams (direct when the buffer suffices or the descriptor cannot block) | offloaded |
| Path, metadata and directory operations | offloaded |
| Mapped-buffer open, `msync`, load | offloaded |
| Leap-second, tzdb and system-zone file reads | offloaded |
| Crypto serialization open/read/save | offloaded |
| Runtime pthread mutexes around C-only sections | short internal lock |
| `getcwd`, `socket`/`bind`/`listen`/`getsockname`/`fcntl`/`close`, unix-path `lstat`/`unlink`, uuid `socket`/`ioctl`, reaping a terminated thread, `dlopen(NULL)`/`dlsym` of the application anchor, ICU | short (local, non-waiting) |
| `getrandom` | short (blocks only before the entropy pool is initialised) |
| Module loading (`dlopen`/`dlclose`, suspension forbidden) | unsupported (blocks the carrier) |
| `ffi` and other foreign calls | unsupported |
| Runtime diagnostics written to `stderr` (may block on a full pipe) | unsupported |
| Page faults on mapped memory | unsupported |
| Default `EventLoop.run()` / `runOnce()` | unsupported (blocks the carrier) |

Known limitations:

- A task blocked in an offloaded call cannot be interrupted. Beyond 512
  simultaneously blocked calls (or on thread creation failure) the call runs on
  the carrier, which can deadlock if all those calls depend on a queued task.
- A small write judged non-blocking can still block if another thread or
  process fills the pipe between the `poll` and the `write`.
- A module constructor or destructor waiting for a task of its own carrier
  deadlocks (suspension is forbidden there).
- On kernels without `IORING_OP_OPENAT`, opening FIFOs through the async API
  occupies control workers until a peer opens them.
- The module registry pthread mutex (`application.k`) is held across libk K
  code only; that code never suspends today, but safe-point polls must not be
  emitted inside it.
- Code built by an older compiler keeps the plain C++ guards for enum tables,
  whose suspending initializers can then still block a carrier.
- `FiberEventLoop` cannot be pumped from a managed task.
- A `FiberEventLoop` pumped with `runOnce()` whose owner stops pumping leaves
  suspended tasks stranded. Runtime shutdown resumes them only when called on the
  owning thread: fibers are pinned, so no other thread can drive them.
- Shutdown only requests cooperative interruption of running callbacks: one
  waiting without deadline for an event nobody signals keeps shutdown waiting.
- `k_io_runtime_promote` pumps per carrier: a capture destructor suspending
  inside a rejected delivery would leave later promotions of that carrier
  queued until it resumes.

## 6. Test commands

```bash
ninja -C cmake-build-debug -j3 libk_stdlib libk-tests-executor libk-tests-fiber libk-thread-io-tests
/usr/bin/ctest --test-dir cmake-build-debug -j1 -R "^(libk-tests-executor|libk-tests-fiber(-ucontext)?|libk-thread-io-tests-shard-[0-9]+)$" --output-on-failure
# Context switch benchmark, once per backend
./cmake-build-debug/libk/libk/libk-tests-fiber "[.bench]"
K_FIBER_CONTEXT=ucontext ./cmake-build-debug/libk/libk/libk-tests-fiber "[.bench]"
```

Step 4c changes file, I/O, time and shutdown code: replay the whole libk set
(`libk/AGENTS.md`) and the crypto serialization tests.
