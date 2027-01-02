/*
 * K Language standard library — Executor and Thread Pool Implementations
 *
 * Copyright 2023-2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

module k;

// ═════════════════════════════════════════════════════════════════════════════
// TaskPromiseRunner — internal task runner bridging !():R to Promise<R>
// ═════════════════════════════════════════════════════════════════════════════

template<typename R>
struct TaskPromiseRunner {
    _task    : !():R;
    _promise : Promise<R>;

    TaskPromiseRunner(task: !():R) {
        _task = task;
    }
    ~TaskPromiseRunner() {
        _promise.tryCancel();
        _task = null;
    }

    future() : Future<R>! {
        return _promise.future();
    }

    run() {
        try {
            res : R = _task();
            _promise.trySuccess(res);
        } catch (e: Throwable&) {
            err : Throwable! = new Exception(e.getCode());
            _promise.tryFailure(err);
        }
    }

    static invokeAndDestroy(ptr: byte*) {
        runner : TaskPromiseRunner<R>! = (TaskPromiseRunner<R>!) ptr;
        runner.run();
        delete runner;
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// Native FFI declarations for ExecutorLease and Task Queue
// ═════════════════════════════════════════════════════════════════════════════

public struct NativeExecutorLease {
}

struct NativeTaskQueue {
}

@ffi::Extern("C") private __k_executor_lease_retain(lease: NativeExecutorLease*) : void;
@ffi::Extern("C") private __k_executor_lease_release(lease: NativeExecutorLease*) : void;
@ffi::Extern("C") private __k_executor_lease_create_direct() : NativeExecutorLease*;
@ffi::Extern("C") private __k_executor_lease_submit(lease: NativeExecutorLease*, run: *(byte*), drop: *(byte*), arg: byte*) : int;
@ffi::Extern("C") private __k_io_system_lease() : NativeExecutorLease*;
@ffi::Extern("C") private __k_application_executor_submit(run: *(byte*), drop: *(byte*), arg: byte*, priority: int) : int;
@ffi::Extern("C") private __k_application_executor_cancel_all() : void;
@ffi::Extern("C") private __k_application_executor_await_idle(timeout: long) : int;
@ffi::Extern("C") private __k_application_executor_pending() : unsigned int;
/**
 * Non-throwing native stderr diagnostic for failures contained at a C boundary.
 * Origins: 1 task run, 2 task drop, 3 I/O decode, 4 I/O callback,
 * 5 callback drop, 6 Future publication, 7 Future drop, 8 worker dispatch,
 * 9 fiber creation (task degraded to run on its carrier).
 */
@ffi::Extern("C") private __k_executor_report_failure(origin: int, code: int) : void;

@ffi::Extern("C") private __k_native_queue_create() : NativeTaskQueue*;
@ffi::Extern("C") private __k_native_queue_create_managed() : NativeTaskQueue*;
@ffi::Extern("C") private __k_native_queue_drain_carrier(q: NativeTaskQueue*) : void;
@ffi::Extern("C") private __k_native_queue_retain(q: NativeTaskQueue*) : void;
@ffi::Extern("C") private __k_native_queue_release(q: NativeTaskQueue*) : void;
@ffi::Extern("C") private __k_native_queue_enqueue(q: NativeTaskQueue*, run: *(byte*), drop: *(byte*), arg: byte*, priority: int) : int;
@ffi::Extern("C") private __k_native_queue_dequeue_and_run(q: NativeTaskQueue*) : int;
@ffi::Extern("C") private __k_native_queue_clear(q: NativeTaskQueue*) : void;
@ffi::Extern("C") private __k_native_queue_close(q: NativeTaskQueue*) : void;
@ffi::Extern("C") private __k_native_queue_size(q: NativeTaskQueue*) : int;
@ffi::Extern("C") private __k_native_queue_is_closed(q: NativeTaskQueue*) : int;
@ffi::Extern("C") private __k_native_queue_get_lease(q: NativeTaskQueue*) : NativeExecutorLease*;

struct KTaskCarrier {
    _task : !();

    KTaskCarrier(task: !()) {
        _task = task;
    }
    ~KTaskCarrier() { _task = null; }

    static runAndDestroy(ptr: byte*) {
        carrier : KTaskCarrier* = (KTaskCarrier*) ptr;
        try {
            if (carrier->_task != null) carrier->_task();
        } catch (e: Throwable&) {
            __k_executor_report_failure(1, e.getCode());
        }
    }

    static dropAndDestroy(ptr: byte*) {
        carrier : KTaskCarrier! = (KTaskCarrier!) ptr;
        try {
            delete carrier;
        } catch (e: Throwable&) {
            __k_executor_report_failure(2, e.getCode());
        }
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// ExecutorLease — refcounted lease to an executor
// ═════════════════════════════════════════════════════════════════════════════

/**
 * ExecutorLease — encapsulates a refcounted native handle to an executor
 * endpoint that remains valid even if the originating K wrapper is destroyed.
 * Task and cleanup failures cannot unwind through C: they are diagnosed on
 * native stderr with their boundary origin and Throwable code.
 */
public class ExecutorLease {
private:
    _native : NativeExecutorLease*;

public:
    ExecutorLease() {
        _native = null;
    }

    ExecutorLease(native: NativeExecutorLease*) {
        _native = native;
    }

    ~ExecutorLease() {
        if (_native != null) {
            __k_executor_lease_release(_native);
            _native = null;
        }
    }

    const native() : NativeExecutorLease* {
        return _native;
    }

    share() : ExecutorLease! {
        if (_native != null) {
            __k_executor_lease_retain(_native);
        }
        return new ExecutorLease(_native);
    }

    static system() : ExecutorLease! {
        n : NativeExecutorLease* = __k_io_system_lease();
        if (n == null) throw RejectedExecutionException();
        return new ExecutorLease(n);
    }

    execute(command: Runnable+) : void throws(RejectedExecutionException) {
        cmd : Runnable* = &(*command);
        task : !() = [cmd]() {
            try {
                cmd->run();
            } catch (e: Throwable&) {
                __k_executor_report_failure(1, e.getCode());
            }
        };
        execute(task);
    }

    execute(task: !()) : void throws(RejectedExecutionException) {
        carrier : KTaskCarrier* = new KTaskCarrier(task);
        runFn : *(byte*) = KTaskCarrier::runAndDestroy;
        dropFn : *(byte*) = KTaskCarrier::dropAndDestroy;
        if (__k_executor_lease_submit(_native, runFn, dropFn, (byte*) carrier) != 0)
            throw RejectedExecutionException();
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// Executor — common interface for task execution
// ═════════════════════════════════════════════════════════════════════════════

/**
 * Executor — an object that executes submitted callable tasks.
 *
 * Decouples task submission from the mechanics of how each task will be run,
 * including details of thread use, scheduling, etc.
 */
public interface Executor {
    /**
     * Executes the given task with default priority (0).
     *
     * @param task The owned task callable to execute.
     * @throws RejectedExecutionException if the executor cannot accept the task.
     */
    const execute(task: !()) : void throws(RejectedExecutionException);

    /**
     * Executes the given task with an explicit priority.
     * Higher integer values indicate higher priority.
     *
     * @param task The owned task callable to execute.
     * @param priority Task priority level.
     * @throws RejectedExecutionException if the executor cannot accept the task.
     */
    default const execute(task: !(), priority: int) : void throws(RejectedExecutionException) {
        execute(task);
    }

    /**
     * Executes the given Runnable command.
     *
     * @param command The Runnable command to execute.
     * @throws RejectedExecutionException if the executor cannot accept the task.
     */
    default execute(command: Runnable+) : void throws(RejectedExecutionException) {
        cmd : Runnable* = &(*command);
        task : !() = [cmd]() {
            try {
                cmd->run();
            } catch (e: Throwable&) {
                __k_executor_report_failure(1, e.getCode());
            }
        };
        execute(task);
    }

    /**
     * Acquires a lease to this executor.
     *
     * @return A valid ExecutorLease.
     */
    acquireLease() : ExecutorLease! throws(RejectedExecutionException);
}

/**
 * Submits a value-returning task with an explicit priority and returns a Future
 * representing the pending result of the task.
 *
 * @param executor The executor to execute the task on.
 * @param task The owned value-returning task callable to execute.
 * @param priority Task priority level.
 * @return A Future observing the produced result or failure.
 * @throws RejectedExecutionException if the executor cannot accept the task.
 */
template<typename R>
execute(executor: const Executor&, task: !():R, priority: int) : Future<R>! throws(RejectedExecutionException) {
    runner : TaskPromiseRunner<R>! = new TaskPromiseRunner<R>(task);
    fut : Future<R>! = runner->future();
    taskWrapper : !() = [runner]() {
        runner->run();
    };

    executor.execute(taskWrapper, priority);
    return fut;
}

/**
 * Submits a value-returning task with default priority (0) and returns a Future
 * representing the pending result of the task.
 *
 * @param executor The executor to execute the task on.
 * @param task The owned value-returning task callable to execute.
 * @return A Future observing the produced result or failure.
 * @throws RejectedExecutionException if the executor cannot accept the task.
 */
template<typename R>
execute(executor: const Executor&, task: !():R) : Future<R>! throws(RejectedExecutionException) {
    return execute<R>(executor, task, 0);
}

// ═════════════════════════════════════════════════════════════════════════════
// DirectExecutor — synchronous inline execution
// ═════════════════════════════════════════════════════════════════════════════

/**
 * DirectExecutor — executes each submitted task synchronously in the calling thread.
 */
public class DirectExecutor : public Executor {
public:
    DirectExecutor() -> default;

    /**
     * Run the task immediately in the caller's thread.
     */
    override const execute(task: !()) : void throws(RejectedExecutionException) {
        if (task != null) {
            task();
        }
    }

    /**
     * Run the task immediately in the caller's thread (priority is ignored).
     */
    override const execute(task: !(), priority: int) : void throws(RejectedExecutionException) {
        execute(task);
    }

    override acquireLease() : ExecutorLease! throws(RejectedExecutionException) {
        return new ExecutorLease(__k_executor_lease_create_direct());
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// Internal Priority Task Queue
// ═════════════════════════════════════════════════════════════════════════════

/**
 * TaskNode — internal singly-linked list node holding an owned priority task.
 */
struct TaskNode {
    _task     : !();
    _priority : int;
    _seq      : unsigned long;
    _next     : TaskNode! = null;

    TaskNode(task: !(), priority: int, seq: unsigned long) {
        _task = task;
        _priority = priority;
        _seq = seq;
        _next = null;
    }
}

/**
 * PriorityTaskQueue — thread-safe priority blocking queue for tasks.
 *
 * Tasks are ordered by descending priority (higher priority first).
 * Equal priority tasks are ordered FIFO based on submission sequence number.
 */
class PriorityTaskQueue {
private:
    _mutex    : Mutex;
    _notEmpty : Condition!;
    _head     : TaskNode! = null;
    _count    : unsigned int = 0;
    _seqCount : unsigned long = 0L;
    _closed   : bool = false;

public:
    PriorityTaskQueue() {
        _notEmpty = _mutex.newCondition();
    }

    ~PriorityTaskQueue() {
        clear();
        if (_notEmpty != null) {
            delete _notEmpty;
            _notEmpty = null;
        }
    }

    enqueue(task: !(), priority: int) : bool {
        if (task == null) {
            return false;
        }
        locker : MutexLocker(_mutex);
        if (_closed) {
            return false;
        }
        _seqCount = _seqCount + 1L;
        node : TaskNode! = new TaskNode(task, priority, _seqCount);

        if (_head == null || priority > _head->_priority) {
            node._next = _head;
            _head = node;
        } else {
            curr : TaskNode* = _head;
            while (curr->_next != null && curr->_next->_priority >= priority) {
                curr = curr->_next;
            }
            node._next = curr->_next;
            curr->_next = node;
        }
        _count = _count + 1;
        try {
            _notEmpty->signal();
        } catch (e: IllegalMonitorStateException&) {
        }
        return true;
    }

    dequeue() : !() {
        locker : MutexLocker(_mutex);
        while (_head == null && !_closed) {
            try {
                _notEmpty->await();
            } catch (e: ThreadInterruptionException&) {
                if (_closed) {
                    break;
                }
            } catch (e2: IllegalMonitorStateException&) {
                break;
            }
        }
        if (_head == null) {
            return null;
        }
        task : !() = _head->_task;
        next : TaskNode! = _head._next;
        _head = next;
        _count = _count - 1;
        return task;
    }

    close() : void {
        locker : MutexLocker(_mutex);
        _closed = true;
        try {
            _notEmpty->signalAll();
        } catch (e: IllegalMonitorStateException&) {
        }
    }

    clear() : void {
        locker : MutexLocker(_mutex);
        curr : TaskNode! = _head;
        _head = null;
        _count = 0;
        while (curr != null) {
            next : TaskNode! = curr._next;
            curr._next = null;
            delete curr;
            curr = next;
        }
    }

    size() : unsigned int {
        locker : MutexLocker(_mutex);
        return _count;
    }

    isEmpty() : bool {
        locker : MutexLocker(_mutex);
        return _count == 0;
    }

    isClosed() : bool {
        locker : MutexLocker(_mutex);
        return _closed;
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// WorkerRunnable — thread loop for pool workers
// ═════════════════════════════════════════════════════════════════════════════

class WorkerRunnable : public Runnable {
private:
    _queue       : NativeTaskQueue*;
    _lock        : Mutex*;
    _termCond    : Condition*;
    _activeCount : unsigned int*;
    _running     : bool;

public:
    WorkerRunnable(queue: NativeTaskQueue*, lock: Mutex*, termCond: Condition*, activeCount: unsigned int*) {
        _queue = queue;
        _lock = lock;
        _termCond = termCond;
        _activeCount = activeCount;
        _running = true;
    }

    override run() : void throws(Throwable) {
        while (_running) {
            try {
                if (__k_native_queue_dequeue_and_run(_queue) == 0) {
                    break;
                }
            } catch (e: Throwable&) {
                __k_executor_report_failure(8, e.getCode());
            }
        }
        // A suspended managed task is still an active task: finish the fibers
        // this carrier started (no-op for unmanaged queues).
        __k_native_queue_drain_carrier(_queue);

        {
            locker : MutexLocker(*_lock);
            if (*_activeCount > 0) {
                *_activeCount = *_activeCount - 1;
            }
            if (*_activeCount == 0) {
                try {
                    _termCond->signalAll();
                } catch (e: IllegalMonitorStateException&) {
                }
            }
        }
    }

    stop() : void {
        _running = false;
    }
}

/**
 * WorkerNode — internal singly-linked list node holding a worker thread and runnable.
 */
struct WorkerNode {
    _worker : WorkerRunnable!;
    _thread : Thread!;
    _next   : WorkerNode! = null;

    WorkerNode(worker: WorkerRunnable!, thread: Thread!) {
        _worker = worker;
        _thread = thread;
        _next = null;
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// ThreadPoolExecutor — pool of worker threads executing queued priority tasks
// ═════════════════════════════════════════════════════════════════════════════

/**
 * ThreadPoolExecutor — manages a pool of worker threads to execute tasks.
 *
 * Submitted tasks are held in an internal thread-safe priority queue.
 * Each task is a managed task: a blocking wait suspends it instead of its
 * worker thread, which then runs other tasks. A task always resumes on the
 * worker that started it.
 *
 * Hence a pool of one worker does not serialise its tasks across waits: use
 * SingleThreadExecutor(false) for that.
 */
public class ThreadPoolExecutor : public Executor {
protected:
    _queue         : NativeTaskQueue*;
    _workersHead   : WorkerNode! = null;
    _lock          : Mutex;
    _termCond      : Condition!;
    _activeThreads : unsigned int;
    _poolSize      : unsigned int;

public:
    /**
     * Create a thread pool with the specified number of worker threads.
     *
     * @param poolSize Number of worker threads to maintain in the pool.
     */
    ThreadPoolExecutor(poolSize: unsigned int) {
        initPool(poolSize, true);
    }

    /**
     * Shut down and join all worker threads, releasing all resources.
     */
    ~ThreadPoolExecutor() {
        shutdown();
        curr : WorkerNode* = _workersHead;
        while (curr != null) {
            try {
                curr->_thread->join();
            } catch (e: ThreadInterruptionException&) {
            }
            curr = curr->_next;
        }
        _workersHead = null;
        if (_queue != null) {
            __k_native_queue_release(_queue);
            _queue = null;
        }
        if (_termCond != null) {
            delete _termCond;
            _termCond = null;
        }
    }

protected:
    /** With `managed` false, tasks run directly on the worker threads. */
    ThreadPoolExecutor(poolSize: unsigned int, managed: bool) {
        initPool(poolSize, managed);
    }

private:
    initPool(poolSize: unsigned int, managed: bool) : void {
        if (poolSize == 0) {
            poolSize = 1;
        }
        _poolSize = poolSize;
        _activeThreads = poolSize;
        _termCond = _lock.newCondition();
        if (managed) {
            _queue = __k_native_queue_create_managed();
        } else {
            _queue = __k_native_queue_create();
        }

        i : unsigned int = 0;
        while (i < poolSize) {
            worker : WorkerRunnable! = new WorkerRunnable(_queue, &_lock, _termCond, &_activeThreads);
            wPtr : WorkerRunnable* = worker;
            thread : Thread! = new Thread(wPtr);
            tPtr : Thread* = thread;
            tPtr->start();

            node : WorkerNode! = new WorkerNode(worker, thread);
            node._next = _workersHead;
            _workersHead = node;
            ++i;
        }
    }

public:

    /**
     * Execute a task with default priority (0).
     *
     * @throws RejectedExecutionException if the executor has been shut down.
     */
    override const execute(task: !()) : void throws(RejectedExecutionException) {
        execute(task, 0);
    }

    /**
     * Execute a task with an explicit priority.
     * Higher integer values indicate higher priority.
     *
     * @throws RejectedExecutionException if the executor has been shut down.
     */
    override const execute(task: !(), priority: int) : void throws(RejectedExecutionException) {
        if (task == null) {
            return;
        }
        if (isShutdown()) {
            throw RejectedExecutionException();
        }
        carrier : KTaskCarrier* = new KTaskCarrier(task);
        ptr : byte* = (byte*) carrier;
        runFn : *(byte*) = KTaskCarrier::runAndDestroy;
        dropFn : *(byte*) = KTaskCarrier::dropAndDestroy;
        if (__k_native_queue_enqueue(_queue, runFn, dropFn, ptr, priority) != 0) {
            throw RejectedExecutionException();
        }
    }

    /**
     * Acquires a lease to this executor.
     */
    override acquireLease() : ExecutorLease! throws(RejectedExecutionException) {
        if (isShutdown()) {
            throw RejectedExecutionException();
        }
        n : NativeExecutorLease* = __k_native_queue_get_lease(_queue);
        if (n == null) {
            throw RejectedExecutionException();
        }
        return new ExecutorLease(n);
    }

    /**
     * Initiate an orderly shutdown in which previously submitted tasks are
     * executed, but no new tasks will be accepted.
     */
    shutdown() : void {
        if (_queue != null) {
            __k_native_queue_close(_queue);
        }
    }

    /**
     * Attempt to stop all actively executing tasks and halt the processing
     * of waiting tasks.
     */
    shutdownNow() : void {
        if (_queue != null) {
            __k_native_queue_close(_queue);
            __k_native_queue_clear(_queue);
        }
        curr : WorkerNode* = _workersHead;
        while (curr != null) {
            curr->_worker->stop();
            curr = curr->_next;
        }
    }

    /**
     * Return true if this executor has been shut down.
     */
    isShutdown() : bool {
        if (_queue == null) return true;
        return __k_native_queue_is_closed(_queue) != 0;
    }

    /**
     * Return true if all tasks have completed following shut down.
     */
    isTerminated() : bool {
        locker : MutexLocker(_lock);
        return isShutdown() && _activeThreads == 0;
    }

    /**
     * Block until all tasks have completed execution after a shutdown request,
     * or the timeout occurs, or the current thread is interrupted, whichever happens first.
     *
     * @param timeout Maximum duration to wait.
     * @return true if this executor terminated, false if the timeout elapsed before termination.
     * @throws ThreadInterruptionException if interrupted while waiting.
     */
    awaitTermination(timeout: Duration&) : bool throws(ThreadInterruptionException) {
        locker : MutexLocker(_lock);
        while (_activeThreads > 0) {
            try {
                if (!_termCond->await(timeout)) {
                    return _activeThreads == 0;
                }
            } catch (e: IllegalMonitorStateException&) {
                return false;
            }
        }
        return true;
    }

    /**
     * Return the configured number of worker threads.
     */
    getPoolSize() : unsigned int {
        return _poolSize;
    }

    /**
     * Return the number of pending tasks currently in the priority queue.
     */
    getQueueSize() : unsigned int {
        if (_queue == null) return 0;
        return (unsigned int) __k_native_queue_size(_queue);
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// SingleThreadExecutor — executor using a single worker thread
// ═════════════════════════════════════════════════════════════════════════════

/**
 * SingleThreadExecutor — an executor that uses a single worker thread operating
 * off an internal priority queue. Tasks are started one by one, by priority and
 * then in submission order.
 *
 * By default each task is a managed task, as in any ThreadPoolExecutor: while it
 * waits, the worker thread runs the next ones. Created with `managed` false, a
 * task blocks the worker thread until it returns, so that no more than one task
 * is in progress at any time.
 */
public class SingleThreadExecutor : public ThreadPoolExecutor {
public:
    /**
     * Create a single-worker executor running managed tasks.
     */
    SingleThreadExecutor() : ThreadPoolExecutor(1, true) {}

    /**
     * Create a single-worker executor.
     *
     * @param managed false to run one task at a time, waits included.
     */
    SingleThreadExecutor(managed: bool) : ThreadPoolExecutor(1, managed) {}
}

// ═════════════════════════════════════════════════════════════════════════════
// ApplicationExecutor — the process-wide default executor
// ═════════════════════════════════════════════════════════════════════════════

/**
 * ApplicationExecutor — access to the default executor of the process, obtained
 * from Application::executor().
 *
 * It is one pool, started by the first submission: max(4, CPUs) threads run the
 * *user tasks*, submitted through it or ExecutorLease::system(), and other
 * threads deliver I/O callbacks, which user tasks therefore never delay. All
 * are managed tasks: a blocking wait suspends the task instead of its thread.
 * It cannot be shut down.
 *
 * User tasks must end before main does: leftovers are reported and cancelled,
 * and further submissions rejected.
 */
public final class ApplicationExecutor : public Executor {
public:
    ApplicationExecutor() -> default;

    override const execute(task: !()) : void throws(RejectedExecutionException) {
        execute(task, 0);
    }

    /**
     * @throws RejectedExecutionException when too many user tasks are queued,
     *         the Application is exiting or the runtime is shut down.
     */
    override const execute(task: !(), priority: int) : void throws(RejectedExecutionException) {
        if (task == null) {
            return;
        }
        carrier : KTaskCarrier* = new KTaskCarrier(task);
        runFn : *(byte*) = KTaskCarrier::runAndDestroy;
        dropFn : *(byte*) = KTaskCarrier::dropAndDestroy;
        if (__k_application_executor_submit(runFn, dropFn, (byte*) carrier, priority) != 0) {
            throw RejectedExecutionException();
        }
    }

    override acquireLease() : ExecutorLease! throws(RejectedExecutionException) {
        return ExecutorLease::system();
    }

    /**
     * Drop queued user tasks and interrupt started ones, except the calling
     * task. Does not wait for them; new tasks are still accepted.
     */
    const cancelAll() : void {
        __k_application_executor_cancel_all();
    }

    /**
     * Wait until no user task is queued or unfinished. Called from a user task,
     * wait until every other one has finished or is also waiting here.
     *
     * @param timeout Maximum wait; a non-positive duration polls once.
     * @return false if the timeout elapsed first.
     * @throws ThreadInterruptionException if interrupted while waiting.
     */
    const awaitIdle(timeout: const Duration&) : bool throws(ThreadInterruptionException) {
        result : int = __k_application_executor_await_idle(timeout.toNanos());
        if (result == 1) {
            throw ThreadInterruptionException();
        }
        return result == 0;
    }

    /** Number of user tasks queued or unfinished. */
    const pendingTaskCount() : unsigned int {
        return __k_application_executor_pending();
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// Low-level surface for library implementors (doc/howtos/fiber-runtime.md)
// ═════════════════════════════════════════════════════════════════════════════

namespace lowlevel {

/**
 * FiberPoolExecutor — a thread pool whose worker threads are *carriers*: each
 * task runs in its own fiber, pinned to the carrier that started it.
 *
 * ThreadPoolExecutor currently behaves the same way; this type states that
 * fiber execution is required.
 *
 * A managed task that yields (Thread::yield()) lets the other runnable tasks
 * of its carrier run. While running in a managed task, Thread::current(),
 * interruption and sleep refer to the task itself, not to its carrier.
 * Native `threadlocal` storage remains carrier-scoped: tasks interleaved on
 * one carrier share it.
 */
public class FiberPoolExecutor : public ThreadPoolExecutor {
public:
    /**
     * Create a managed pool with the given number of carrier threads.
     *
     * @param poolSize Number of carrier threads (at least one).
     */
    FiberPoolExecutor(poolSize: unsigned int) : ThreadPoolExecutor(poolSize) {}
}
}
