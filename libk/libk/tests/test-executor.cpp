/*
 * K Language standard library — Executor and Thread Pool tests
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

/**
 * Tests for k::Executor, k::DirectExecutor, k::SingleThreadExecutor,
 * and k::ThreadPoolExecutor.
 *
 * Coverage:
 *  - DirectExecutor: synchronous execution in caller thread, null safety
 *  - SingleThreadExecutor: asynchronous execution, FIFO sequential order
 *  - SingleThreadExecutor: priority-based task scheduling
 *  - SingleThreadExecutor: exception isolation (worker thread survives thrown exceptions)
 *  - SingleThreadExecutor: shutdown lifecycle and RejectedExecutionException
 *  - ThreadPoolExecutor: concurrent execution across multiple worker threads
 *  - ThreadPoolExecutor: priority task scheduling among workers
 *  - ThreadPoolExecutor: awaitTermination and shutdownNow
 *  - ThreadPoolExecutor: batch processing under load
 */

#include <catch2/catch_all.hpp>

#include "../../klang/tests/helpers.hpp"

#include <chrono>

#ifndef LIBK_KDI_DIR
#error "LIBK_KDI_DIR not defined — set via CMake target_compile_definitions"
#endif
#ifndef LIBK_LIB_DIR
#error "LIBK_LIB_DIR not defined — set via CMake target_compile_definitions"
#endif

namespace {

std::unique_ptr<k::model::gen::jit> jit_k(std::string_view src) {
    return gen_jit_with_stdlib(src, LIBK_KDI_DIR, LIBK_LIB_DIR);
}

} // anonymous namespace

// =============================================================================
// DirectExecutor tests
// =============================================================================

TEST_CASE("DirectExecutor: synchronous execution in calling thread", "[libk][executor][direct]") {
    auto jit = jit_k(R"SRC(
        module __test_direct_exec_sync__;

        g_value : int = 0;
        task() : void {
            g_value = 42;
        }

        test() : int throws(RejectedExecutionException) {
            g_value = 0;
            exec : DirectExecutor;
            exec.execute(task);
            return g_value;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

TEST_CASE("DirectExecutor: priority overload executes synchronously", "[libk][executor][direct]") {
    auto jit = jit_k(R"SRC(
        module __test_direct_exec_prio__;

        g_value : int = 0;
        task() : void {
            g_value = 100;
        }

        test() : int throws(RejectedExecutionException) {
            g_value = 0;
            exec : DirectExecutor;
            exec.execute(task, 10);
            return g_value;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 100);
}

TEST_CASE("DirectExecutor: null task is safely ignored", "[libk][executor][direct]") {
    auto jit = jit_k(R"SRC(
        module __test_direct_exec_null__;

        test() : int throws(RejectedExecutionException) {
            exec : DirectExecutor;
            dummy : int = 0;
            f1 : !() = [dummy]() {};
            f2 : !() = f1; // f1 is now null after move
            exec.execute(f1);
            return 1;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

// =============================================================================
// SingleThreadExecutor tests
// =============================================================================

TEST_CASE("SingleThreadExecutor: executes task in worker thread", "[libk][executor][single]") {
    auto jit = jit_k(R"SRC(
        module __test_single_exec_basic__;

        g_lock  : Mutex;
        g_latch : CountDownLatch(1L);
        g_value : int = 0;

        task() : void {
            g_lock.lock();
            g_value = 42;
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
                g_value = -1;
            }
            g_latch.countDown();
        }

        test() : int throws(RejectedExecutionException, ThreadInterruptionException, IllegalMonitorStateException) {
            g_value = 0;
            exec : SingleThreadExecutor;
            exec.execute(task);

            g_latch.await();
            g_lock.lock();
            res : int = g_value;
            g_lock.unlock();

            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(2L));
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

TEST_CASE("SingleThreadExecutor: executes tasks in FIFO order for equal priority", "[libk][executor][single]") {
    auto jit = jit_k(R"SRC(
        module __test_single_exec_fifo__;

        g_lock    : Mutex;
        g_latch   : CountDownLatch(3L);
        g_order   : int = 0;
        g_success : bool = true;

        task1() : void {
            g_lock.lock();
            if (g_order != 0) { g_success = false; }
            g_order = 1;
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
                g_success = false;
            }
            g_latch.countDown();
        }

        task2() : void {
            g_lock.lock();
            if (g_order != 1) { g_success = false; }
            g_order = 2;
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
                g_success = false;
            }
            g_latch.countDown();
        }

        task3() : void {
            g_lock.lock();
            if (g_order != 2) { g_success = false; }
            g_order = 3;
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
                g_success = false;
            }
            g_latch.countDown();
        }

        test() : int throws(RejectedExecutionException, ThreadInterruptionException, IllegalMonitorStateException) {
            exec : SingleThreadExecutor;

            exec.execute(task1);
            exec.execute(task2);
            exec.execute(task3);

            g_latch.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(2L));

            g_lock.lock();
            res : int = (g_success && g_order == 3) ? 1 : 0;
            g_lock.unlock();
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("SingleThreadExecutor: priority-based task scheduling", "[libk][executor][single][priority]") {
    auto jit = jit_k(R"SRC(
        module __test_single_exec_prio__;

        g_blocker : CountDownLatch(1L);
        g_done    : CountDownLatch(4L);
        g_lock    : Mutex;
        g_history : int = 0;

        blockingTask() : void {
            // Block the single worker until all queued tasks are submitted
            try {
                g_blocker.await();
            } catch (e: ThreadInterruptionException&) {
                g_history = -1000;
            }
            g_done.countDown();
        }

        lowPrioTask() : void {
            g_lock.lock();
            g_history = g_history * 10 + 1; // 1 represents low priority task
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
                g_history = -1000;
            }
            g_done.countDown();
        }

        mediumPrioTask() : void {
            g_lock.lock();
            g_history = g_history * 10 + 2; // 2 represents medium priority task
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
                g_history = -1000;
            }
            g_done.countDown();
        }

        highPrioTask() : void {
            g_lock.lock();
            g_history = g_history * 10 + 3; // 3 represents high priority task
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
                g_history = -1000;
            }
            g_done.countDown();
        }

        test() : int throws(RejectedExecutionException, ThreadInterruptionException, IllegalMonitorStateException) {
            exec : SingleThreadExecutor;

            // First task blocks the worker thread
            exec.execute(blockingTask);

            // Queue up tasks with varying priorities while the worker is blocked
            exec.execute(lowPrioTask, 1);
            exec.execute(highPrioTask, 10);
            exec.execute(mediumPrioTask, 5);

            // Unblock the worker thread: high (3) then medium (2) then low (1) should execute
            g_blocker.countDown();
            g_done.await();

            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(2L));

            g_lock.lock();
            res : int = g_history;
            g_lock.unlock();

            // Expected order: 3 (high), then 2 (medium), then 1 (low) => history = 321
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 321);
}

TEST_CASE("SingleThreadExecutor: exception in task does not kill worker thread", "[libk][executor][single][exception]") {
    auto jit = jit_k(R"SRC(
        module __test_single_exec_exc__;

        public class CustomException : public Exception {
        public:
            CustomException() : Exception(999) {}
        }

        g_latch : CountDownLatch(2L);
        g_lock  : Mutex;
        g_stage : int = 0;
        g_failed : CountDownLatch(1L);

        failingTask() : void {
            g_lock.lock();
            g_stage = 1;
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
                g_failed.countDown();
            }
            g_latch.countDown();
            throw CustomException();
        }

        succeedingTask() : void {
            g_lock.lock();
            g_stage = 2;
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
                g_failed.countDown();
            }
            g_latch.countDown();
        }

        test() : int throws(RejectedExecutionException, ThreadInterruptionException, IllegalMonitorStateException) {
            exec : SingleThreadExecutor;

            exec.execute(failingTask);
            exec.execute(succeedingTask);

            g_latch.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(2L));

            g_lock.lock();
            res : int = g_stage;
            g_lock.unlock();

            // Stage 2 must have completed despite task 1 throwing
            return g_failed.count() == 0L ? -1 : res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 2);
}

TEST_CASE("SingleThreadExecutor: RejectedExecutionException after shutdown", "[libk][executor][single][shutdown]") {
    auto jit = jit_k(R"SRC(
        module __test_single_exec_reject__;

        noop() : void {}

        test() : int {
            exec : SingleThreadExecutor;
            exec.shutdown();

            if (!exec.isShutdown()) {
                return 1;
            }

            try {
                exec.execute(noop);
                return 2; // Should not reach here
            } catch (e: RejectedExecutionException&) {
                return 42; // Correctly caught RejectedExecutionException
            } catch (o: Throwable&) {
                return 3;
            }
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

// =============================================================================
// ThreadPoolExecutor tests
// =============================================================================

TEST_CASE("ThreadPoolExecutor: concurrent execution with multiple workers", "[libk][executor][pool]") {
    auto jit = jit_k(R"SRC(
        module __test_pool_exec_concurrent__;

        g_startLatch : CountDownLatch(3L);
        g_allReady   : CountDownLatch(1L);
        g_doneLatch  : CountDownLatch(3L);
        g_lock       : Mutex;
        g_activeMax  : int = 0;
        g_current    : int = 0;
        g_failed     : CountDownLatch(1L);

        workerTask() : void {
            try {
                // Signal that this worker is running
                g_startLatch.countDown();
                // Wait for all 3 workers to reach this point simultaneously
                g_allReady.await();

                g_lock.lock();
                g_current = g_current + 1;
                if (g_current > g_activeMax) {
                    g_activeMax = g_current;
                }
                g_lock.unlock();

                Thread::sleep(Duration::ofMillis(20L));

                g_lock.lock();
                g_current = g_current - 1;
                g_lock.unlock();
            } catch (e: ThreadInterruptionException&) {
                g_failed.countDown();
            } catch (e: IllegalMonitorStateException&) {
                g_failed.countDown();
            }

            g_doneLatch.countDown();
        }

        test() : int throws(RejectedExecutionException, ThreadInterruptionException, IllegalMonitorStateException) {
            exec : ThreadPoolExecutor(3);

            exec.execute(workerTask);
            exec.execute(workerTask);
            exec.execute(workerTask);

            // Wait until all 3 workers started
            g_startLatch.await();
            // Release them simultaneously
            g_allReady.countDown();

            g_doneLatch.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(2L));

            g_lock.lock();
            maxConc : int = g_activeMax;
            g_lock.unlock();

            return g_failed.count() == 0L ? -1 : maxConc;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 3);
}

TEST_CASE("ThreadPoolExecutor: batch task processing", "[libk][executor][pool][stress]") {
    auto jit = jit_k(R"SRC(
        module __test_pool_exec_batch__;

        g_lock    : Mutex;
        g_counter : int = 0;
        g_latch   : CountDownLatch(60L);
        g_failed  : CountDownLatch(1L);

        increment() : void {
            g_lock.lock();
            g_counter = g_counter + 1;
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
                g_failed.countDown();
            }
            g_latch.countDown();
        }

        test() : int throws(RejectedExecutionException, ThreadInterruptionException, IllegalMonitorStateException) {
            exec : ThreadPoolExecutor(4);

            i : int = 0;
            while (i < 60) {
                exec.execute(increment);
                ++i;
            }

            g_latch.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));

            g_lock.lock();
            res : int = g_counter;
            g_lock.unlock();

            return g_failed.count() == 0L ? -1 : res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 60);
}

TEST_CASE("ThreadPoolExecutor: shutdownNow clears pending tasks", "[libk][executor][pool][shutdownNow]") {
    auto jit = jit_k(R"SRC(
        module __test_pool_exec_shutdown_now__;

        g_blocker  : CountDownLatch(1L);
        g_executed : int = 0;
        g_lock     : Mutex;

        blockingTask() : void {
            try {
                g_blocker.await();
            } catch (e: ThreadInterruptionException&) {
            }
        }

        pendingTask() : void {
            g_lock.lock();
            g_executed = g_executed + 1;
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
                g_executed = -1;
            }
        }

        test() : int throws(RejectedExecutionException, ThreadInterruptionException, IllegalMonitorStateException) {
            exec : SingleThreadExecutor;

            // Worker blocked
            exec.execute(blockingTask);

            // Queue pending tasks
            exec.execute(pendingTask);
            exec.execute(pendingTask);

            // shutdownNow() clears pending tasks and interrupts worker
            exec.shutdownNow();

            // Release blocker in case worker is still waiting
            g_blocker.countDown();

            exec.awaitTermination(Duration::ofSeconds(2L));

            g_lock.lock();
            res : int = g_executed;
            g_lock.unlock();

            // Pending tasks should not have executed
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 0);
}

// =============================================================================
// Executor template execute<R> with Future<R> return tests (UCS)
// =============================================================================

TEST_CASE("Executor: template execute<R> returns Future on DirectExecutor", "[libk][executor][future]") {
    auto jit = jit_k(R"SRC(
        module __test_exec_future_direct__;

        test() : int throws(Throwable) {
            exec : DirectExecutor;
            f : Future<int>! = exec.execute<int>([]() : int { return 42; });
            res : int = 0;
            if (f != null && f->isDone() && f->isSuccess()) {
                try {
                    res = f->get();
                } catch (e: Throwable&) {
                    res = -1;
                }
            }
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

TEST_CASE("Executor: template execute<R> returns Future on SingleThreadExecutor", "[libk][executor][future][single]") {
    auto jit = jit_k(R"SRC(
        module __test_exec_future_single__;

        test() : int throws(Throwable) {
            exec : SingleThreadExecutor;
            f : Future<int>! = exec.execute<int>([]() : int {
                try {
                    Thread::sleep(Duration::ofMillis(20L));
                } catch (e: ThreadInterruptionException&) {
                    return -1;
                }
                return 100;
            });
            res : int = 0;
            try {
                res = f->get(Duration::ofSeconds(2L));
            } catch (e: Throwable&) {
                res = -1;
            }
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(2L));
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 100);
}

TEST_CASE("Executor: template execute<R> with priority on SingleThreadExecutor", "[libk][executor][future][priority]") {
    auto jit = jit_k(R"SRC(
        module __test_exec_future_prio__;

        g_blocker : CountDownLatch(1L);
        g_failed : CountDownLatch(1L);

        blockingTask() : void {
            try {
                g_blocker.await();
            } catch (e: ThreadInterruptionException&) {
                g_failed.countDown();
            }
        }

        test() : int throws(Throwable) {
            exec : SingleThreadExecutor;

            // Block worker
            exec.execute(blockingTask);

            // Queue low and high priority value tasks
            fLow : Future<int>! = exec.execute<int>([]() : int { return 1; }, 1);
            fHigh : Future<int>! = exec.execute<int>([]() : int { return 2; }, 10);

            // Unblock worker
            g_blocker.countDown();

            resHigh : int = 0;
            resLow : int = 0;
            try {
                resHigh = fHigh->get(Duration::ofSeconds(2L));
                resLow = fLow->get(Duration::ofSeconds(2L));
            } catch (e: Throwable&) {
            }

            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(2L));

            return g_failed.count() == 0L ? -1 : resHigh * 10 + resLow; // 21
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 21);
}

TEST_CASE("Executor: template execute<R> propagates task exception through Future", "[libk][executor][future][exception]") {
    auto jit = jit_k(R"SRC(
        module __test_exec_future_exc__;

        public class CustomErr : public Exception {
        public:
            CustomErr() : Exception(789) {}
        }

        test() : int throws(Throwable) {
            exec : SingleThreadExecutor;
            f : Future<int>! = exec.execute<int>([]() : int {
                throw CustomErr();
                return 0;
            });
            res : int = 0;
            try {
                v : int = f->get(Duration::ofSeconds(5L));
                res = 1; // Should not reach
            } catch (e: ExecutionException&) {
                c : Throwable* = e.getCause();
                if (c != null && c->getCode() == 789) {
                    res = 42; // Correct exception code
                } else {
                    res = 2;
                }
            } catch (o: Throwable&) {
                res = 3;
            }
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

TEST_CASE("Executor: template execute<R> on ThreadPoolExecutor concurrent futures", "[libk][executor][future][pool]") {
    auto jit = jit_k(R"SRC(
        module __test_exec_future_pool__;

        test() : int throws(Throwable) {
            exec : ThreadPoolExecutor(3);

            f1 : Future<int>! = exec.execute<int>([]() : int {
                try {
                    Thread::sleep(Duration::ofMillis(10L));
                } catch (e: ThreadInterruptionException&) {
                    return -1;
                }
                return 10;
            });
            f2 : Future<int>! = exec.execute<int>([]() : int {
                try {
                    Thread::sleep(Duration::ofMillis(10L));
                } catch (e: ThreadInterruptionException&) {
                    return -1;
                }
                return 20;
            });
            f3 : Future<int>! = exec.execute<int>([]() : int {
                try {
                    Thread::sleep(Duration::ofMillis(10L));
                } catch (e: ThreadInterruptionException&) {
                    return -1;
                }
                return 30;
            });

            total : int = 0;
            try {
                total = f1->get(Duration::ofSeconds(2L))
                      + f2->get(Duration::ofSeconds(2L))
                      + f3->get(Duration::ofSeconds(2L));
            } catch (e: Throwable&) {
                total = -1;
            }

            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(2L));

            return total; // 60
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 60);
}

// =============================================================================
// Nested same-executor waits (fiber runtime baseline)
// =============================================================================

TEST_CASE("SingleThreadExecutor: nested wait on same executor blocks its only worker", "[libk][executor][single][nested-wait]") {
    // Characterization of the unmanaged (platform thread) executor: a task
    // waiting for a task queued behind it on the same single worker cannot
    // make progress, so the inner wait times out. Managed executors must not
    // exhibit this starvation.
    auto jit = jit_k(R"SRC(
        module __test_single_exec_nested_wait__;

        g_exec : SingleThreadExecutor* = null;

        inner() : int {
            return 7;
        }

        outer() : int {
            try {
                f : Future<int>! = execute<int>(*g_exec, inner);
                return f->get(Duration::ofMillis(200L));
            } catch (e: TimeoutException&) {
                return -2;
            } catch (e: Throwable&) {
                return -3;
            }
            return -4;
        }

        test() : int throws(Throwable) {
            exec : SingleThreadExecutor;
            g_exec = &exec;
            f : Future<int>! = execute<int>(exec, outer);
            res : int = f->get(Duration::ofSeconds(5L));
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            g_exec = null;
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == -2);
}

// =============================================================================
// FiberPoolExecutor tests (managed pool: one fiber per task)
// =============================================================================

TEST_CASE("FiberPoolExecutor: executes tasks and terminates", "[libk][executor][fiber]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_basic__;

        g_latch : CountDownLatch(8L);
        g_count : int = 0;
        g_lock  : Mutex;

        task() : void {
            g_lock.lock();
            g_count = g_count + 1;
            try {
                g_lock.unlock();
            } catch (e: IllegalMonitorStateException&) {
            }
            g_latch.countDown();
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(2);
            i : int = 0;
            while (i < 8) {
                exec.execute(task);
                ++i;
            }
            g_latch.await();
            exec.shutdown();
            if (!exec.awaitTermination(Duration::ofSeconds(5L))) return -1;
            return g_count;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 8);
}

TEST_CASE("FiberPoolExecutor: execute<R> publishes the task result", "[libk][executor][fiber][future]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_future__;

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            f : Future<int>! = exec.execute<int>([]() : int { return 42; });
            res : int = f->get(Duration::ofSeconds(5L));
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 42);
}

TEST_CASE("FiberPoolExecutor: Thread::yield interleaves tasks of one carrier", "[libk][executor][fiber][yield]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_yield__;

        g_log   : int[16];
        g_size  : int = 0;
        g_latch : CountDownLatch(2L);

        record(id: int) : void {
            g_log[g_size] = id;
            g_size = g_size + 1;
        }

        taskA() : void {
            i : int = 0;
            while (i < 3) {
                record(1);
                Thread::yield();
                ++i;
            }
            g_latch.countDown();
        }

        taskB() : void {
            i : int = 0;
            while (i < 3) {
                record(2);
                Thread::yield();
                ++i;
            }
            g_latch.countDown();
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            exec.execute(taskA);
            exec.execute(taskB);
            g_latch.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            // Number of A records before the first B record: 3 means no interleaving.
            before : int = 0;
            while (before < g_size && g_log[before] == 1) {
                ++before;
            }
            if (g_size != 6) return -1;
            return before;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    auto before = fn();
    REQUIRE(before >= 1);
    REQUIRE(before < 3);
}

TEST_CASE("FiberPoolExecutor: a throwing task does not stop its carrier", "[libk][executor][fiber][exception]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_throw__;

        public class FiberErr : public Exception {
        public:
            FiberErr() : Exception(31) {}
        }

        g_latch : CountDownLatch(1L);
        g_value : int = 0;

        failing() : void {
            Thread::yield();
            throw FiberErr();
        }

        ok() : void {
            try {
                throw FiberErr();
            } catch (e: FiberErr&) {
                Thread::yield();
                g_value = e.getCode();
            }
            g_latch.countDown();
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            exec.execute(failing);
            exec.execute(ok);
            g_latch.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            return g_value;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 31);
}

TEST_CASE("FiberPoolExecutor: shutdownNow finishes started tasks", "[libk][executor][fiber][shutdown]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_shutdown_now__;

        g_started : CountDownLatch(1L);
        g_steps   : int = 0;

        longTask() : void {
            g_started.countDown();
            i : int = 0;
            while (i < 50) {
                g_steps = g_steps + 1;
                Thread::yield();
                ++i;
            }
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            exec.execute(longTask);
            g_started.await();
            exec.shutdownNow();
            if (!exec.awaitTermination(Duration::ofSeconds(5L))) return -1;
            return g_steps;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 50);
}

// =============================================================================
// FiberPoolExecutor: blocking waits suspend the task, not its carrier
// =============================================================================

TEST_CASE("FiberPoolExecutor: nested wait on same one-carrier executor completes", "[libk][executor][fiber][nested-wait]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_nested_wait__;

        g_exec : FiberPoolExecutor* = null;

        inner() : int {
            return 7;
        }

        outer() : int {
            try {
                f : Future<int>! = execute<int>(*g_exec, inner);
                return f->get(Duration::ofSeconds(5L));
            } catch (e: TimeoutException&) {
                return -2;
            } catch (e: Throwable&) {
                return -3;
            }
            return -4;
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            g_exec = &exec;
            f : Future<int>! = execute<int>(exec, outer);
            res : int = f->get(Duration::ofSeconds(10L));
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            g_exec = null;
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 7);
}

TEST_CASE("FiberPoolExecutor: interrupting a parked task wakes only that task", "[libk][executor][fiber][interrupt]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_interrupt__;

        g_parked  : Thread! = null;
        g_started : CountDownLatch(1L);
        g_done    : CountDownLatch(2L);
        g_result  : int = 0;
        g_other   : int = 0;

        parked() : void {
            g_parked = Thread::current();
            p : Promise<int>;
            f : Future<int>! = p.future();
            g_started.countDown();
            try {
                v : int = f->get();
                g_result = 1;
            } catch (e: ThreadInterruptionException&) {
                g_result = 2;
            } catch (e: Throwable&) {
                g_result = 3;
            }
            g_done.countDown();
        }

        other() : void {
            g_other = 5;
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            exec.execute(parked);
            g_started.await();
            exec.execute(other);
            Thread::sleep(Duration::ofMillis(50L));
            if (g_other != 5) return -1;
            g_parked->interrupt();
            g_done.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            g_parked = null;
            return g_result * 10 + (Thread::interrupted() ? 1 : 0);
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 20);
}

TEST_CASE("FiberPoolExecutor: timed wait in a task times out without blocking others", "[libk][executor][fiber][timeout]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_timeout__;

        g_done   : CountDownLatch(2L);
        g_result : int = 0;
        g_ticks  : int = 0;

        waiter() : void {
            p : Promise<int>;
            f : Future<int>! = p.future();
            try {
                v : int = f->get(Duration::ofMillis(100L));
                g_result = 1;
            } catch (e: TimeoutException&) {
                g_result = 2;
            } catch (e: Throwable&) {
                g_result = 3;
            }
            g_done.countDown();
        }

        ticker() : void {
            i : int = 0;
            while (i < 5) {
                g_ticks = g_ticks + 1;
                try {
                    Thread::sleep(Duration::ofMillis(5L));
                } catch (e: ThreadInterruptionException&) {
                }
                ++i;
            }
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            exec.execute(waiter);
            exec.execute(ticker);
            g_done.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            return g_result * 10 + g_ticks;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 25);
}

TEST_CASE("FiberPoolExecutor: tasks suspended inside catch keep their own exception", "[libk][executor][fiber][exception]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_catch_suspend__;

        public class ErrA : public Exception {
        public:
            ErrA() : Exception(11) {}
        }
        public class ErrB : public Exception {
        public:
            ErrB() : Exception(22) {}
        }

        g_done : CountDownLatch(2L);
        g_a    : int = 0;
        g_b    : int = 0;

        nap(ms: long) : void {
            try {
                Thread::sleep(Duration::ofMillis(ms));
            } catch (e: ThreadInterruptionException&) {
            }
        }

        taskA() : void {
            try {
                try {
                    throw ErrA();
                } catch (e: ErrA&) {
                    nap(40L);
                    throw;
                }
            } catch (e: ErrA&) {
                g_a = e.getCode();
            } catch (e: Throwable&) {
                g_a = -e.getCode();
            }
            g_done.countDown();
        }

        taskB() : void {
            try {
                try {
                    throw ErrB();
                } catch (e: ErrB&) {
                    nap(10L);
                    throw;
                }
            } catch (e: ErrB&) {
                g_b = e.getCode();
            } catch (e: Throwable&) {
                g_b = -e.getCode();
            }
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            exec.execute(taskA);
            exec.execute(taskB);
            g_done.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            return g_a * 100 + g_b;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1122);
}

// =============================================================================
// FiberPoolExecutor: join, destroy and Future publication suspend the task
// =============================================================================

// The threads and waits below are bounded: a blocked carrier shows up as a
// wrong result once they expire.

TEST_CASE("FiberPoolExecutor: Thread.join in a task suspends it, not its carrier", "[libk][executor][fiber][join]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_join_thread__;

        g_release : CountDownLatch(1L);
        g_done    : CountDownLatch(2L);
        g_seen    : int = 0;
        g_result  : int = 0;

        class LatchTask : public Runnable {
        public:
            override run() : void throws(Throwable) {
                if (g_release.await(Duration::ofSeconds(3L))) {
                    g_seen = 1;
                }
            }
        }

        joiner() : void {
            try {
                r : LatchTask! = new LatchTask();
                t : Thread! = new Thread(r);
                t.start();
                t.join(Duration::ofSeconds(5L));
                g_result = 1;
                delete t;
                delete r;
            } catch (e: Throwable&) {
                g_result = 2;
            }
            g_done.countDown();
        }

        releaser() : void {
            g_release.countDown();
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            exec.execute(joiner);
            exec.execute(releaser);
            g_done.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            return g_result * 10 + g_seen;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 11);
}

TEST_CASE("FiberPoolExecutor: destroying a running Thread suspends the task", "[libk][executor][fiber][join]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_destroy_thread__;

        g_release : CountDownLatch(1L);
        g_done    : CountDownLatch(2L);
        g_seen    : int = 0;
        g_result  : int = 0;

        class LatchTask : public Runnable {
        public:
            override run() : void throws(Throwable) {
                if (g_release.await(Duration::ofSeconds(3L))) {
                    g_seen = 1;
                }
            }
        }

        dropper() : void {
            r : LatchTask! = new LatchTask();
            t : Thread! = new Thread(r);
            t.start();
            delete t; // waits for the thread to terminate
            g_result = 1 + g_seen;
            delete r;
            g_done.countDown();
        }

        releaser() : void {
            g_release.countDown();
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            exec.execute(dropper);
            exec.execute(releaser);
            g_done.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            return g_result;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 2);
}

TEST_CASE("FiberPoolExecutor: a task joins another task of its carrier", "[libk][executor][fiber][join]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_join_task__;

        g_peer     : Thread! = null;
        g_ready    : CountDownLatch(1L);
        g_done     : CountDownLatch(1L);
        g_finished : int = 0;
        g_result   : int = 0;

        joiner() : void {
            try {
                g_ready.await();
                g_peer->join(Duration::ofSeconds(3L));
                g_result = 10 + g_finished;
            } catch (e: Throwable&) {
                g_result = 2;
            }
            g_done.countDown();
        }

        peer() : void {
            g_peer = Thread::current();
            g_ready.countDown();
            try {
                Thread::sleep(Duration::ofMillis(30L));
            } catch (e: ThreadInterruptionException&) {
            }
            g_finished = 1;
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            exec.execute(joiner);
            exec.execute(peer);
            g_done.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            g_peer = null;
            return g_result;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 11);
}

TEST_CASE("FiberPoolExecutor: interrupt wakes a task suspended in join", "[libk][executor][fiber][join][interrupt]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_join_interrupt__;

        g_self    : Thread! = null;
        g_release : CountDownLatch(1L);
        g_started : CountDownLatch(1L);
        g_done    : CountDownLatch(1L);
        g_result  : int = 0;

        class LatchTask : public Runnable {
        public:
            override run() : void throws(Throwable) {
                released : bool = g_release.await(Duration::ofSeconds(3L));
            }
        }

        joiner() : void {
            try {
                r : LatchTask! = new LatchTask();
                t : Thread! = new Thread(r);
                t.start();
                g_self = Thread::current();
                g_started.countDown();
                try {
                    t.join();
                    g_result = 1;
                } catch (e: ThreadInterruptionException&) {
                    g_result = 2;
                }
                g_release.countDown();
                delete t;
                delete r;
            } catch (e: Throwable&) {
                g_result = 3;
            }
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            exec : FiberPoolExecutor(1);
            exec.execute(joiner);
            g_started.await();
            Thread::sleep(Duration::ofMillis(50L));
            g_self->interrupt();
            g_done.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            g_self = null;
            return g_result;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 2);
}

TEST_CASE("FiberPoolExecutor: a suspending payload assignment does not block contenders", "[libk][executor][fiber][future]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_publication__;

        g_assigning : int = 0;
        g_contended : int = 0;
        g_first     : int = 0;
        g_second    : int = 0;
        g_done      : CountDownLatch(2L);

        struct Slow {
            value : int;
            Slow() { value = 0; }
            Slow(v: int) { value = v; }
            Slow(other: const Slow&) { value = other.value; }
            operator =(const other: Slow&) : Slow& {
                g_assigning = 1;
                i : int = 0;
                while (i < 5) {
                    Thread::yield();
                    ++i;
                }
                value = other.value;
                g_assigning = 0;
                return this;
            }
        }

        g_promise : Promise<Slow>* = null;

        publishFirst() : void {
            if (g_promise->trySuccess(Slow(1))) {
                g_first = 1;
            }
            g_done.countDown();
        }

        publishSecond() : void {
            g_contended = g_assigning;
            if (!g_promise->trySuccess(Slow(2))) {
                g_second = 1;
            }
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            p : Promise<Slow>;
            g_promise = &p;
            exec : FiberPoolExecutor(1);
            exec.execute(publishFirst);
            exec.execute(publishSecond);
            if (!g_done.await(Duration::ofSeconds(5L))) return -1;
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            g_promise = null;
            return g_first * 100 + g_contended * 10 + g_second;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 111);
}
