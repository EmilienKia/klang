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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fcntl.h>
#include <mutex>
#include <sched.h>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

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
    const std::string declaration = GENERATE("exec : SingleThreadExecutor;",
                                             "exec : SingleThreadExecutor(false);");
    INFO(declaration);
    std::string source = R"SRC(
        module __test_single_exec_prio__;

        g_exec    : SingleThreadExecutor* = null;
        g_done    : CountDownLatch(4L);
        g_lock    : Mutex;
        g_history : int = 0;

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

        // Submits from the single worker, without waiting: the queue is built
        // before any of these tasks can start, whatever the mode.
        submittingTask() : void {
            try {
                g_exec->execute(lowPrioTask, 1);
                g_exec->execute(highPrioTask, 10);
                g_exec->execute(mediumPrioTask, 5);
            } catch (e: RejectedExecutionException&) {
                g_history = -1000;
            }
            g_done.countDown();
        }

        test() : int throws(RejectedExecutionException, ThreadInterruptionException, IllegalMonitorStateException) {
            @EXEC@
            g_exec = &exec;

            exec.execute(submittingTask);
            g_done.await();

            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(2L));
            g_exec = null;

            g_lock.lock();
            res : int = g_history;
            g_lock.unlock();

            // Expected order: 3 (high), then 2 (medium), then 1 (low) => history = 321
            return res;
        }
    )SRC";
    source.replace(source.find("@EXEC@"), 6, declaration);
    auto jit = jit_k(source);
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
            // Unmanaged: the waiting task keeps the following ones queued.
            exec : SingleThreadExecutor(false);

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
            exec : SingleThreadExecutor(false);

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
// SingleThreadExecutor modes: managed tasks (default) or one at a time
// =============================================================================

TEST_CASE("SingleThreadExecutor: only the unmanaged mode runs one task at a time",
          "[libk][executor][single][mode]") {
    struct Mode { const char* declaration; const char* timeout; int log; };
    // The first task waits for the second one: an unmanaged worker cannot start
    // it, so the wait times out before the second task runs.
    const Mode mode = GENERATE(
        Mode{"exec : SingleThreadExecutor;", "10000L", 132},
        Mode{"exec : SingleThreadExecutor(true);", "10000L", 132},
        Mode{"exec : SingleThreadExecutor(false);", "200L", 123});
    INFO(mode.declaration);
    std::string source = R"SRC(
        module __test_single_exec_modes__;

        g_second : CountDownLatch(1L);
        g_done   : CountDownLatch(2L);
        g_log    : int = 0;

        first() : void {
            g_log = g_log * 10 + 1;
            try {
                released : bool = g_second.await(Duration::ofMillis(@TIMEOUT@));
            } catch (e: ThreadInterruptionException&) {
                g_log = -1000;
            }
            g_log = g_log * 10 + 2;
            g_done.countDown();
        }

        second() : void {
            g_log = g_log * 10 + 3;
            g_second.countDown();
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            @EXEC@
            exec.execute(first);
            exec.execute(second);
            if (!g_done.await(Duration::ofSeconds(20L))) return -1;
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            return g_log;
        }
    )SRC";
    source.replace(source.find("@TIMEOUT@"), 9, mode.timeout);
    source.replace(source.find("@EXEC@"), 6, mode.declaration);
    auto jit = jit_k(source);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == mode.log);
}

TEST_CASE("SingleThreadExecutor: nested wait on same executor depends on the mode", "[libk][executor][single][nested-wait]") {
    // A task waiting for a task queued behind it on the same single worker:
    // a managed task is suspended and the inner one runs, whereas an unmanaged
    // task blocks the only worker, so that the inner wait times out.
    struct Mode { const char* declaration; const char* timeout; int result; };
    const Mode mode = GENERATE(
        Mode{"exec : SingleThreadExecutor;", "5000L", 7},
        Mode{"exec : SingleThreadExecutor(false);", "200L", -2});
    INFO(mode.declaration);
    std::string source = R"SRC(
        module __test_single_exec_nested_wait__;

        g_exec : SingleThreadExecutor* = null;

        inner() : int {
            return 7;
        }

        outer() : int {
            try {
                f : Future<int>! = execute<int>(*g_exec, inner);
                return f->get(Duration::ofMillis(@TIMEOUT@));
            } catch (e: TimeoutException&) {
                return -2;
            } catch (e: Throwable&) {
                return -3;
            }
            return -4;
        }

        test() : int throws(Throwable) {
            @EXEC@
            g_exec = &exec;
            f : Future<int>! = execute<int>(exec, outer);
            res : int = f->get(Duration::ofSeconds(10L));
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            g_exec = null;
            return res;
        }
    )SRC";
    source.replace(source.find("@TIMEOUT@"), 9, mode.timeout);
    source.replace(source.find("@EXEC@"), 6, mode.declaration);
    auto jit = jit_k(source);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == mode.result);
}

// =============================================================================
// ThreadPoolExecutor tasks are managed; Application::executor()
// =============================================================================

TEST_CASE("ThreadPoolExecutor: nested wait on the same one-thread pool completes", "[libk][executor][pool][nested-wait]") {
    auto jit = jit_k(R"SRC(
        module __test_pool_exec_nested_wait__;

        g_exec : ThreadPoolExecutor* = null;

        inner() : int {
            return 7;
        }

        outer() : int {
            try {
                f : Future<int>! = execute<int>(*g_exec, inner);
                return f->get(Duration::ofSeconds(5L));
            } catch (e: Throwable&) {
                return -2;
            }
            return -3;
        }

        test() : int throws(Throwable) {
            exec : ThreadPoolExecutor(1);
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

TEST_CASE("ThreadPoolExecutor: tasks have stacks as large as threads", "[libk][executor][pool][stack]") {
    rlimit limit{};
    REQUIRE(getrlimit(RLIMIT_STACK, &limit) == 0);
    if ((limit.rlim_cur != RLIM_INFINITY && limit.rlim_cur < 8u * 1024u * 1024u) ||
        std::getenv("K_FIBER_STACK_SIZE"))
        SKIP("needs the default stack of at least 8 MiB");
    // Over 1200 frames of 4 KiB: far more than 2 MiB.
    auto jit = jit_k(R"SRC(
        module __test_pool_exec_deep_stack__;

        recurse(depth: int, previous: int&) : int {
            frame : int[1024];
            slot : int = depth % 1024;
            frame[slot] = previous + 1;
            if (depth == 0) return frame[slot];
            deeper : int = recurse(depth - 1, frame[slot]);
            return deeper + frame[slot] - previous - 1;
        }

        deep() : int {
            start : int = 0;
            return recurse(1200, start);
        }

        test() : int throws(Throwable) {
            exec : ThreadPoolExecutor(1);
            f : Future<int>! = execute<int>(exec, deep);
            res : int = f->get(Duration::ofSeconds(10L));
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1201);
}

namespace {
std::mutex blocker_mutex;
std::condition_variable blocker_changed;
int blocker_arrived = 0;
bool blocker_released = false;
}
// Foreign calls block their thread, which a managed wait would not.
extern "C" void executor_test_block() noexcept {
    std::unique_lock lock(blocker_mutex);
    ++blocker_arrived;
    blocker_changed.notify_all();
    blocker_changed.wait_for(lock, std::chrono::seconds(20), [] { return blocker_released; });
}
extern "C" int executor_test_wait_blocked(int count) noexcept {
    std::unique_lock lock(blocker_mutex);
    return blocker_changed.wait_for(lock, std::chrono::seconds(10),
                                    [&] { return blocker_arrived >= count; });
}
extern "C" void executor_test_release() noexcept {
    std::lock_guard lock(blocker_mutex);
    blocker_released = true;
    blocker_changed.notify_all();
}
namespace {
int reset_blockers_and_count_carriers() {
    {
        std::lock_guard lock(blocker_mutex);
        blocker_arrived = 0;
        blocker_released = false;
    }
    cpu_set_t cpus;
    REQUIRE(sched_getaffinity(0, sizeof(cpus), &cpus) == 0);
    return std::max(4, CPU_COUNT(&cpus));
}
}

TEST_CASE("Application::executor: busy user tasks do not delay I/O callbacks",
          "[libk][executor][application-executor][callback]") {
    auto jit = jit_k(R"SRC(
        module __test_app_exec_io_lane__;

        @ffi::Extern("C") executor_test_block() : void;
        @ffi::Extern("C") executor_test_wait_blocked(count: int) : int;
        @ffi::Extern("C") executor_test_release() : void;

        g_delivered : CountDownLatch(1L);

        blocker() : void {
            executor_test_block();
        }

        test(carriers: int) : int throws(Throwable) {
            exec : ApplicationExecutor& = Application::executor();
            i : int = 0;
            while (i < carriers) {
                exec.execute(blocker);
                ++i;
            }
            delivered : bool = false;
            if (executor_test_wait_blocked(carriers) != 0) {
                path : k::io::file::Path("/dev/null");
                completion : k::io::IoCompletion<k::io::file::FileChannel> =
                    [](r: k::io::IoResult<k::io::file::FileChannel>) {
                        g_delivered.countDown();
                    };
                operation : k::io::IoOperation! = k::io::file::FileChannel::open(
                    path, k::io::file::OPEN_READ, completion);
                delivered = g_delivered.await(Duration::ofSeconds(5L));
            }
            executor_test_release();
            if (!exec.awaitIdle(Duration::ofSeconds(10L))) return -1;
            return delivered ? 1 : 0;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)(int)>("test");
    REQUIRE(fn);
    REQUIRE(fn(reset_blockers_and_count_carriers()) == 1);
}

TEST_CASE("Application::executor: max(4, CPUs) threads, cancelAll drops queued and interrupts started tasks",
          "[libk][executor][application-executor]") {
    auto jit = jit_k(R"SRC(
        module __test_app_exec_cancel__;

        @ffi::Extern("C") executor_test_block() : void;
        @ffi::Extern("C") executor_test_wait_blocked(count: int) : int;
        @ffi::Extern("C") executor_test_release() : void;

        g_lock        : Mutex;
        g_interrupted : int = 0;

        blocker() : void {
            executor_test_block();
            if (Thread::interrupted()) {
                g_lock.lock();
                g_interrupted = g_interrupted + 1;
                try { g_lock.unlock(); } catch (e: IllegalMonitorStateException&) {}
            }
        }

        finish(code: int) : int throws(Throwable) {
            executor_test_release();
            Application::executor().awaitIdle(Duration::ofSeconds(10L));
            return code;
        }

        test(carriers: int) : int throws(Throwable) {
            exec : ApplicationExecutor& = Application::executor();
            i : int = 0;
            while (i < carriers) {
                exec.execute(blocker);
                ++i;
            }
            // Every thread of the pool is now occupied.
            if (executor_test_wait_blocked(carriers) == 0) return finish(-1);
            queued : Future<int>! = exec.execute<int>([]() : int { return 1; });
            if (exec.pendingTaskCount() != (unsigned int) carriers + 1u) return finish(-2);
            exec.cancelAll();
            if (exec.pendingTaskCount() != (unsigned int) carriers) return finish(-3);
            dropped : int = 0;
            try {
                v : int = queued->get(Duration::ofSeconds(1L));
            } catch (e: CancellationException&) {
                dropped = 1;
            } catch (e: Throwable&) {
            }
            if (dropped != 1) return finish(-4);
            if (exec.awaitIdle(Duration::ofMillis(10L))) return finish(-5);
            executor_test_release();
            if (!exec.awaitIdle(Duration::ofSeconds(10L))) return -6;
            after : Future<int>! = exec.execute<int>([]() : int { return 7; });
            if (after->get(Duration::ofSeconds(5L)) != 7) return -7;
            if (!exec.awaitIdle(Duration::ofSeconds(5L))) return -8;
            if (exec.pendingTaskCount() != 0u) return -9;
            return g_interrupted;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)(int)>("test");
    REQUIRE(fn);
    const int carriers = reset_blockers_and_count_carriers();
    REQUIRE(fn(carriers) == carriers);
}

TEST_CASE("Application::executor: awaitIdle from tasks and from outside",
          "[libk][executor][application-executor]") {
    auto jit = jit_k(R"SRC(
        module __test_app_exec_await_idle__;

        g_gate    : CountDownLatch(1L);
        g_done    : CountDownLatch(2L);
        g_lock    : Mutex;
        g_awaited : int = 0;

        worker() : void {
            try {
                g_gate.await(Duration::ofSeconds(10L));
            } catch (e: ThreadInterruptionException&) {
            }
        }

        awaiter() : void {
            try {
                // Two tasks waiting here must not wait for each other.
                if (Application::executor().awaitIdle(Duration::ofSeconds(10L))) {
                    g_lock.lock();
                    g_awaited = g_awaited + 1;
                    g_lock.unlock();
                }
            } catch (e: Throwable&) {
            }
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            exec : ApplicationExecutor& = Application::executor();
            lease : ExecutorLease! = ExecutorLease::system();
            lease->execute(worker); // a user task too
            if (exec.pendingTaskCount() != 1u) return -1;
            if (exec.awaitIdle(Duration::ofMillis(20L))) return -2;
            exec.execute(awaiter);
            exec.execute(awaiter);
            early : bool = g_done.await(Duration::ofMillis(50L));
            g_gate.countDown();
            if (early) return -3;
            if (!g_done.await(Duration::ofSeconds(15L))) return -4;
            if (!exec.awaitIdle(Duration::ofSeconds(5L))) return -5;
            return g_awaited;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 2);
}

TEST_CASE("Application::executor: cancelAll from a task spares the caller",
          "[libk][executor][application-executor][interrupt]") {
    auto jit = jit_k(R"SRC(
        module __test_app_exec_cancel_self__;

        g_started : CountDownLatch(2L);
        g_sleeper : int = 0;
        g_waiter  : int = 0;
        g_self    : int = 0;

        sleeper() : void {
            g_started.countDown();
            try {
                Thread::sleep(Duration::ofSeconds(10L));
            } catch (e: ThreadInterruptionException&) {
                g_sleeper = 1;
            }
        }

        waiter() : void {
            g_started.countDown();
            try {
                Application::executor().awaitIdle(Duration::ofSeconds(10L));
            } catch (e: ThreadInterruptionException&) {
                g_waiter = 1;
            } catch (e: Throwable&) {
            }
        }

        canceller() : void {
            try {
                g_started.await(Duration::ofSeconds(5L));
                Thread::sleep(Duration::ofMillis(30L));
                Application::executor().cancelAll();
                if (!Thread::interrupted()) g_self = 1;
            } catch (e: Throwable&) {
            }
        }

        test() : int throws(Throwable) {
            exec : ApplicationExecutor& = Application::executor();
            exec.execute(sleeper);
            exec.execute(waiter);
            exec.execute(canceller);
            if (!exec.awaitIdle(Duration::ofSeconds(15L))) return -1;
            return g_sleeper * 100 + g_waiter * 10 + g_self;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 111);
}

TEST_CASE("Application::executor: a pending interrupt wins over idleness in awaitIdle",
          "[libk][executor][application-executor][interrupt]") {
    // The order cancelAll() produces when its target resumes late: interrupted
    // first, and nothing else left pending when it reaches the wait.
    auto jit = jit_k(R"SRC(
        module __test_app_exec_await_interrupted__;

        g_result : int = 0;

        waiter() : void {
            try {
                self : Thread! = Thread::current();
                self->interrupt();
                if (Application::executor().awaitIdle(Duration::ofSeconds(5L))) g_result = 2;
            } catch (e: ThreadInterruptionException&) {
                g_result = 1;
                if (Thread::interrupted()) g_result = 3;
            } catch (e: Throwable&) {
                g_result = 4;
            }
        }

        test() : int throws(Throwable) {
            exec : ApplicationExecutor& = Application::executor();
            exec.execute(waiter);
            if (!exec.awaitIdle(Duration::ofSeconds(10L))) return -1;
            return g_result;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

// =============================================================================
// FiberPoolExecutor tests (managed pool: one fiber per task)
// =============================================================================

TEST_CASE("FiberPoolExecutor: not visible outside k::lowlevel", "[libk][executor][fiber]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_hidden__;

        test() {
            exec : FiberPoolExecutor(1);
        }
    )SRC");
    REQUIRE_FALSE(jit);
}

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
            exec : k::lowlevel::FiberPoolExecutor(2);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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

        g_exec : k::lowlevel::FiberPoolExecutor* = null;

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
            exec : k::lowlevel::FiberPoolExecutor(1);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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
            exec : k::lowlevel::FiberPoolExecutor(1);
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

// =============================================================================
// Lazy initialization whose initializer suspends its task
// =============================================================================

TEST_CASE("FiberPoolExecutor: a suspending enum table initializer does not block contenders, who retry its failure",
          "[libk][executor][fiber][once]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_enum_init__;

        g_gate     : CountDownLatch(1L);
        g_done     : CountDownLatch(3L);
        g_attempts : int = 0;
        g_first    : int = 0;
        g_second   : int = 0;

        struct Value {
            id : int;
            Value(v: int) : id(v) {
                g_attempts = g_attempts + 1;
                if (v == 2) {
                    try {
                        g_gate.await(Duration::ofSeconds(5L));
                    } catch (e: ThreadInterruptionException&) {
                    }
                    if (g_attempts == 2) throw Exception(924);
                }
            }
        }

        enum E : Value { FIRST(1); SECOND(2); }

        read() : int {
            try {
                value : const Value& = E::SECOND;
                return value.id;
            } catch (e: Throwable&) {
                return e.getCode();
            }
            return -1;
        }

        first() : void {
            g_first = read();
            g_done.countDown();
        }

        second() : void {
            g_second = read();
            g_done.countDown();
        }

        release() : void {
            g_gate.countDown();
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            exec : k::lowlevel::FiberPoolExecutor(1);
            exec.execute(first);
            exec.execute(second);
            exec.execute(release);
            if (!g_done.await(Duration::ofSeconds(10L))) return -1;
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            if (g_first != 924) return -2;
            if (g_second != 2) return -3;
            if (read() != 2) return -4;
            return g_attempts;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 4);
}

TEST_CASE("FiberPoolExecutor: a suspending threadlocal initializer runs once for the tasks of a carrier",
          "[libk][executor][fiber][once]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_tls_init__;

        g_gate   : CountDownLatch(1L);
        g_done   : CountDownLatch(3L);
        g_inits  : int = 0;
        g_first  : int = 0;
        g_second : int = 0;

        struct Slot {
            value : int = 0;
            Slot() {
                g_inits = g_inits + 1;
                try {
                    g_gate.await(Duration::ofSeconds(5L));
                } catch (e: ThreadInterruptionException&) {
                }
                if (g_inits == 1) throw Exception(728);
                value = 5;
            }
            ~Slot() {}
        }

        touch() : int {
            threadlocal slot : Slot;
            return slot.value;
        }

        read() : int {
            try {
                return touch();
            } catch (e: Throwable&) {
                return e.getCode();
            }
            return -1;
        }

        first() : void {
            g_first = read();
            g_done.countDown();
        }

        second() : void {
            g_second = read();
            g_done.countDown();
        }

        release() : void {
            g_gate.countDown();
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            exec : k::lowlevel::FiberPoolExecutor(1);
            exec.execute(first);
            exec.execute(second);
            exec.execute(release);
            if (!g_done.await(Duration::ofSeconds(10L))) return -1;
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            if (g_first != 728) return -2;
            if (g_second != 5) return -3;
            return g_inits;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 2);
}

TEST_CASE("FiberEventLoop: its thread drives a task suspended in an initializer it needs",
          "[libk][executor][fiber][once]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_loop_enum_init__;

        g_gate  : CountDownLatch(1L);
        g_value : int = 0;

        struct Value {
            id : int;
            Value(v: int) : id(v) {
                try {
                    g_gate.await(Duration::ofSeconds(5L));
                } catch (e: ThreadInterruptionException&) {
                }
            }
        }

        enum E : Value { FIRST(1); SECOND(3); }

        read() : int {
            value : const Value& = E::SECOND;
            return value.id;
        }

        task() : void {
            g_value = read();
        }

        test() : int throws(Throwable) {
            loop : k::lowlevel::FiberEventLoop;
            loop.execute(task);
            if (!loop.runOnce()) return -1;
            g_gate.countDown();
            seen : int = read();
            loop.shutdown();
            return seen * 10 + g_value;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 33);
}

TEST_CASE("FiberPoolExecutor: opening and reading a FIFO suspends only the task", "[libk][executor][fiber][blocking]") {
    const std::string path = "klang_executor_fifo_" + std::to_string(getpid());
    unlink(path.c_str());
    REQUIRE(mkfifo(path.c_str(), 0600) == 0);
    std::string source = R"SRC(
        module __test_fiber_exec_fifo__;

        g_value : int = 0;
        g_done  : CountDownLatch(2L);

        reader() : void {
            try {
                path : k::io::file::Path("@FIFO@");
                input : k::io::file::FileInputStream(path);
                byte_read : Optional<byte> = input.read();
                if (byte_read.hasValue()) {
                    g_value = (int) byte_read.get();
                }
            } catch (e: Throwable&) {
                g_value = -1;
            }
            g_done.countDown();
        }

        writer() : void {
            try {
                path : k::io::file::Path("@FIFO@");
                output : k::io::file::FileOutputStream(path);
                output.write((byte) 97);
                output.close();
            } catch (e: Throwable&) {
                g_value = -2;
            }
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            exec : k::lowlevel::FiberPoolExecutor(1);
            exec.execute(reader);
            exec.execute(writer);
            g_done.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            return g_value;
        }
    )SRC";
    for (size_t at; (at = source.find("@FIFO@")) != std::string::npos;)
        source.replace(at, 6, path);
    auto jit = jit_k(source);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    std::atomic<bool> done{false}, rescued{false};
    // A blocked carrier would never let the writer open: open both ends for it.
    std::thread rescue([&] {
        for (int i = 0; i < 1000 && !done.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (done.load()) return;
        rescued = true;
        int fd = open(path.c_str(), O_RDWR | O_NONBLOCK);
        if (fd >= 0) {
            (void)!write(fd, "R", 1);
            while (!done.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            close(fd);
        }
    });
    const int value = fn();
    done = true;
    rescue.join();
    unlink(path.c_str());
    CHECK_FALSE(rescued.load());
    CHECK(value == 97);
}

TEST_CASE("FiberPoolExecutor: tasks closing one file stream close it once", "[libk][executor][fiber][blocking]") {
    const std::string path = "klang_executor_close_" + std::to_string(getpid());
    std::string source = R"SRC(
        module __test_fiber_exec_close__;

        g_out  : k::io::file::FileOutputStream! = null;
        g_done : CountDownLatch(2L);

        closer() : void {
            try {
                g_out->close(); // suspends while the file is closed
            } catch (e: Throwable&) {
            }
            g_done.countDown();
        }

        test() : int throws(Throwable) {
            path : k::io::file::Path("@PATH@");
            g_out = new k::io::file::FileOutputStream(path);
            g_out->write((byte) 97);
            exec : k::lowlevel::FiberPoolExecutor(1);
            exec.execute(closer);
            exec.execute(closer);
            g_done.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            result : int = 1;
            if (g_out->isOpen()) result = 0;
            delete g_out;
            return result;
        }
    )SRC";
    source.replace(source.find("@PATH@"), 6, path);
    auto jit = jit_k(source);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 1); // a second fclose of the same FILE would abort
    unlink(path.c_str());
}

TEST_CASE("FiberPoolExecutor: buffered streams keep their data when an underlying call suspends", "[libk][executor][fiber]") {
    auto jit = jit_k(R"SRC(
        module __test_fiber_exec_buffered__;

        g_a      : int = 0;
        g_b      : int = 0;
        g_count  : int = 0;
        g_sum    : int = 0;
        g_next   : int = 0;
        g_writes : CountDownLatch(2L);
        g_reads  : CountDownLatch(2L);

        class SlowSink : public k::io::FilterOutputStream<byte> {
            public SlowSink() : FilterOutputStream() {}

            public override write(buf: const byte[], off: unsigned int, len: unsigned int) : k::io::OutputStream<byte>& {
                try { Thread::sleep(Duration::ofMillis(10L)); }
                catch (e: ThreadInterruptionException&) {}
                i : unsigned int = 0u;
                while (i < len) {
                    if (buf[off + i] == (byte) 97) { ++g_a; } else { ++g_b; }
                    ++i;
                }
                return this;
            }

            public override flush() : k::io::OutputStream<byte>& { return this; }
        }

        class SlowSource : public k::io::FilterInputStream<byte> {
            public SlowSource() : FilterInputStream() {}

            public override read(buf: byte[], off: unsigned int, len: unsigned int)
                    : Expected<unsigned int, k::io::StreamOutOfData> {
                try { Thread::sleep(Duration::ofMillis(10L)); }
                catch (e: ThreadInterruptionException&) {}
                count : unsigned int = 0u;
                while (count < len && g_next < 20) {
                    buf[off + count] = (byte) g_next;
                    ++g_next;
                    ++count;
                }
                return Expected<unsigned int, k::io::StreamOutOfData>::expected(count);
            }
        }

        g_sink   : SlowSink! = null;
        g_source : SlowSource! = null;
        g_out    : k::io::BufferedOutputStream! = null;
        g_in     : k::io::BufferedInputStream! = null;

        writeA() : void {
            try {
                i : int = 0;
                while (i < 12) { g_out->write((byte) 97); ++i; }
            } catch (e: Throwable&) {
            }
            g_writes.countDown();
        }

        writeB() : void {
            try {
                Thread::sleep(Duration::ofMillis(2L)); // A is flushing by now
                i : int = 0;
                while (i < 12) { g_out->write((byte) 98); ++i; }
            } catch (e: Throwable&) {
            }
            g_writes.countDown();
        }

        readTen() : void {
            try {
                i : int = 0;
                while (i < 10) {
                    value : Optional<byte> = g_in->read();
                    if (value.hasValue()) {
                        g_sum = g_sum + (int) value.get();
                        ++g_count;
                    }
                    ++i;
                }
            } catch (e: Throwable&) {
            }
            g_reads.countDown();
        }

        test() : int throws(Throwable) {
            g_sink = new SlowSink();
            g_source = new SlowSource();
            g_out = new k::io::BufferedOutputStream((k::io::OutputStream<byte>*) &*g_sink, 4);
            g_in = new k::io::BufferedInputStream((k::io::InputStream<byte>*) &*g_source, 4);
            exec : k::lowlevel::FiberPoolExecutor(1);
            exec.execute(writeA);
            exec.execute(writeB);
            g_writes.await();
            exec.execute(readTen);
            exec.execute(readTen);
            g_reads.await();
            exec.shutdown();
            exec.awaitTermination(Duration::ofSeconds(5L));
            g_out->flush();
            delete g_out;
            delete g_in;
            delete g_sink;
            delete g_source;
            if (g_a != 12 || g_b != 12) return 1;
            if (g_count != 20 || g_sum != 190) return 2;
            return 0;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 0);
}
