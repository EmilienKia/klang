/*
 * K Language standard library — EventLoop tests (Phase 6)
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

TEST_CASE("EventLoop: submit executes task and stop exits loop", "[libk][io][event-loop]") {
    auto jit = jit_k(R"SRC(
        module __eventloop_submit__;

        hits : int = 0;

        class LoopRunner : public Runnable {
            _loop : k::io::EventLoop*;
        public:
            LoopRunner(loop: k::io::EventLoop*) : _loop(loop) {}
            override run() : void { _loop->run(); }
        }

        class HitTask : public Runnable {
            _loop : k::io::EventLoop*;
        public:
            HitTask(loop: k::io::EventLoop*) : _loop(loop) {}
            override run() : void {
                ++hits;
                _loop->stop();
            }
        }

        test() : int throws(RejectedExecutionException, ThreadInterruptionException) {
            loop : k::io::EventLoop! = new k::io::EventLoop();
            runner : LoopRunner! = new LoopRunner(loop);
            tr : Thread! = new Thread(runner);
            tr->start();

            task : HitTask! = new HitTask(loop);
            loop->submit(task);
            tr->join();

            res : int = hits;
            delete task;
            delete tr;
            delete runner;
            delete loop;
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("EventLoop: scheduleAfter executes delayed task", "[libk][io][event-loop]") {
    auto jit = jit_k(R"SRC(
        module __eventloop_schedule__;

        done : int = 0;

        class LoopRunner : public Runnable {
            _loop : k::io::EventLoop*;
        public:
            LoopRunner(loop: k::io::EventLoop*) : _loop(loop) {}
            override run() : void { _loop->run(); }
        }

        class DelayedTask : public Runnable {
            _loop : k::io::EventLoop*;
        public:
            DelayedTask(loop: k::io::EventLoop*) : _loop(loop) {}
            override run() : void {
                done = 1;
                _loop->stop();
            }
        }

        test() : int throws(ThreadInterruptionException) {
            loop : k::io::EventLoop! = new k::io::EventLoop();
            runner : LoopRunner! = new LoopRunner(loop);
            tr : Thread! = new Thread(runner);
            tr->start();

            task : DelayedTask! = new DelayedTask(loop);
            loop->scheduleAfter(Duration::ofMillis(60L), task);
            tr->join();

            res : int = done;
            delete task;
            delete tr;
            delete runner;
            delete loop;
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(fn() == 1);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    REQUIRE(elapsed >= std::chrono::milliseconds(40));
    REQUIRE(elapsed < std::chrono::seconds(5));
}

TEST_CASE("EventLoop: stop wakes idle loop", "[libk][io][event-loop]") {
    auto jit = jit_k(R"SRC(
        module __eventloop_stop_idle__;

        class LoopRunner : public Runnable {
            _loop : k::io::EventLoop*;
        public:
            LoopRunner(loop: k::io::EventLoop*) : _loop(loop) {}
            override run() : void { _loop->run(); }
        }

        test() : int throws(ThreadInterruptionException) {
            loop : k::io::EventLoop! = new k::io::EventLoop();
            runner : LoopRunner! = new LoopRunner(loop);
            tr : Thread! = new Thread(runner);
            tr->start();
            Thread::sleep(Duration::ofMillis(40L));
            loop->stop();
            tr->join();

            res : int = loop->isRunning() ? 0 : 1;
            delete tr;
            delete runner;
            delete loop;
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("EventLoop: FIFO execution order", "[libk][io][event-loop]") {
    auto jit = jit_k(R"SRC(
        module __eventloop_fifo__;

        result : int = 0;

        class LoopRunner : public Runnable {
            _loop : k::io::EventLoop*;
        public:
            LoopRunner(loop: k::io::EventLoop*) : _loop(loop) {}
            override run() : void { _loop->run(); }
        }

        class OrderTask : public Runnable {
            _val : int;
            _loop : k::io::EventLoop*;
        public:
            OrderTask(val: int, loop: k::io::EventLoop*) : _val(val), _loop(loop) {}
            override run() : void {
                result = result * 10 + _val;
                if (_val == 3) {
                    _loop->stop();
                }
            }
        }

        test() : int throws(RejectedExecutionException, ThreadInterruptionException) {
            loop : k::io::EventLoop! = new k::io::EventLoop();
            task1 : OrderTask! = new OrderTask(1, loop);
            task2 : OrderTask! = new OrderTask(2, loop);
            task3 : OrderTask! = new OrderTask(3, loop);

            loop->execute(task1);
            loop->execute(task2);
            loop->execute(task3);

            runner : LoopRunner! = new LoopRunner(loop);
            tr : Thread! = new Thread(runner);
            tr->start();
            tr->join();

            res : int = result;
            delete task1;
            delete task2;
            delete task3;
            delete tr;
            delete runner;
            delete loop;
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 123);
}

TEST_CASE("EventLoop: runOnce processes task", "[libk][io][event-loop]") {
    auto jit = jit_k(R"SRC(
        module __eventloop_run_once__;

        step : int = 0;

        class StepTask : public Runnable {
            _val : int;
        public:
            StepTask(val: int) : _val(val) {}
            override run() : void {
                step = _val;
            }
        }

        test() : int throws(RejectedExecutionException) {
            loop : k::io::EventLoop! = new k::io::EventLoop();
            task : StepTask! = new StepTask(42);
            loop->execute(task);

            ran : bool = loop->runOnce(Duration::ofMillis(50L));
            res : int = 0;
            if (ran && step == 42) {
                res = 1;
            }

            delete task;
            delete loop;
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("EventLoop: timers ordered in min-heap", "[libk][io][event-loop]") {
    auto jit = jit_k(R"SRC(
        module __eventloop_timer_min_heap__;

        order : int = 0;

        class LoopRunner : public Runnable {
            _loop : k::io::EventLoop*;
        public:
            LoopRunner(loop: k::io::EventLoop*) : _loop(loop) {}
            override run() : void { _loop->run(); }
        }

        class TimerOrderTask : public Runnable {
            _id : int;
            _loop : k::io::EventLoop*;
        public:
            TimerOrderTask(id: int, loop: k::io::EventLoop*) : _id(id), _loop(loop) {}
            override run() : void {
                order = order * 10 + _id;
                if (_id == 3) {
                    _loop->stop();
                }
            }
        }

        test() : int throws(ThreadInterruptionException) {
            loop : k::io::EventLoop! = new k::io::EventLoop();

            runner : LoopRunner! = new LoopRunner(loop);
            tr : Thread! = new Thread(runner);
            tr->start();

            t3 : TimerOrderTask! = new TimerOrderTask(3, loop);
            t1 : TimerOrderTask! = new TimerOrderTask(1, loop);
            t2 : TimerOrderTask! = new TimerOrderTask(2, loop);

            // Schedule t3 with largest delay, t1 with smallest delay, t2 in middle
            loop->scheduleAfter(Duration::ofMillis(120L), t3);
            loop->scheduleAfter(Duration::ofMillis(30L), t1);
            loop->scheduleAfter(Duration::ofMillis(70L), t2);

            tr->join();

            res : int = order;
            delete t3;
            delete t2;
            delete t1;
            delete tr;
            delete runner;
            delete loop;
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 123);
}

TEST_CASE("EventLoop: acquireLease executes tasks through lease", "[libk][io][event-loop]") {
    auto jit = jit_k(R"SRC(
        module __eventloop_lease__;

        count : int = 0;

        class LoopRunner : public Runnable {
            _loop : k::io::EventLoop*;
        public:
            LoopRunner(loop: k::io::EventLoop*) : _loop(loop) {}
            override run() : void { _loop->run(); }
        }

        class LeaseTask : public Runnable {
            _loop : k::io::EventLoop*;
        public:
            LeaseTask(loop: k::io::EventLoop*) : _loop(loop) {}
            override run() : void {
                count = count + 1;
                _loop->stop();
            }
        }

        test() : int throws(RejectedExecutionException, ThreadInterruptionException) {
            loop : k::io::EventLoop! = new k::io::EventLoop();
            lease : ExecutorLease! = loop->acquireLease();

            runner : LoopRunner! = new LoopRunner(loop);
            tr : Thread! = new Thread(runner);
            tr->start();

            task : LeaseTask! = new LeaseTask(loop);
            lease->execute(task);

            tr->join();
            res : int = count;

            delete task;
            delete lease;
            delete tr;
            delete runner;
            delete loop;
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

TEST_CASE("EventLoop: rejection and task cleanup after stop", "[libk][io][event-loop]") {
    auto jit = jit_k(R"SRC(
        module __eventloop_rejection__;

        cleanedUp : int = 0;

        cleanupHandler() : void {
            cleanedUp = cleanedUp + 1;
        }

        class DummyTask : public Runnable {
        public:
            DummyTask() {}
            override run() : void {}
        }

        test() : int {
            loop : k::io::EventLoop! = new k::io::EventLoop();
            loop->stop();

            task : DummyTask! = new DummyTask();
            rejected : int = 0;
            try {
                loop->execute(task, cleanupHandler);
            } catch (e: RejectedExecutionException&) {
                rejected = 1;
            }

            res : int = 0;
            if (rejected == 1 && cleanedUp == 1 && loop->isShutdown()) {
                res = 1;
            }

            delete task;
            delete loop;
            return res;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 1);
}

// =============================================================================
// FiberEventLoop — blocking waits suspend the loop task, not the loop
// =============================================================================

// Every wait below is bounded: a blocked loop shows up as a wrong result.

TEST_CASE("FiberEventLoop: a waiting task lets queued tasks and timers progress", "[libk][io][event-loop][fiber]") {
    auto jit = jit_k(R"SRC(
        module __fiberloop_progress__;

        g_loop    : k::lowlevel::FiberEventLoop* = null;
        g_promise : Promise<int>* = null;
        g_log     : int = 0;

        waiter() : void {
            g_log = g_log * 10 + 1;
            try {
                f : Future<int>! = g_promise->future();
                value : int = f->get(Duration::ofSeconds(3L));
                g_log = g_log * 10 + value;
            } catch (e: Throwable&) {
                g_log = g_log * 10 + 9;
            }
            g_loop->stop();
        }

        other() : void {
            g_log = g_log * 10 + 2;
        }

        publisher() : void {
            g_promise->trySuccess(3);
        }

        test() : int throws(Throwable) {
            p : Promise<int>;
            g_promise = &p;
            loop : k::lowlevel::FiberEventLoop;
            g_loop = &loop;
            loop.execute(waiter);
            loop.execute(other);
            loop.scheduleAfter(Duration::ofMillis(20L), publisher);
            loop.run();
            g_loop = null;
            g_promise = null;
            return g_log;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 123);
}

TEST_CASE("FiberEventLoop: runOnce starts and resumes tasks, nested pumping is rejected", "[libk][io][event-loop][fiber]") {
    auto jit = jit_k(R"SRC(
        module __fiberloop_run_once__;

        g_loop   : k::lowlevel::FiberEventLoop* = null;
        g_nested : int = 0;
        g_done   : int = 0;

        sleeper() : void {
            try {
                g_loop->runOnce(Duration::ofMillis(0L));
            } catch (e: IllegalStateException&) {
                g_nested = g_nested + 1;
            }
            try {
                g_loop->run();
            } catch (e: IllegalStateException&) {
                g_nested = g_nested + 1;
            }
            try {
                Thread::sleep(Duration::ofMillis(100L));
            } catch (e: ThreadInterruptionException&) {
            }
            g_done = 1;
        }

        test() : int throws(Throwable) {
            loop : k::lowlevel::FiberEventLoop;
            g_loop = &loop;
            loop.execute(sleeper);
            if (!loop.runOnce()) return -1;
            if (g_done != 0) return -2;
            if (loop.runOnce(Duration::ofMillis(0L))) return -3;
            if (!loop.runOnce(Duration::ofSeconds(3L))) return -4;
            g_loop = null;
            return g_nested * 10 + g_done;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 21);
}

TEST_CASE("FiberEventLoop: stop interrupts suspended tasks and run ends them", "[libk][io][event-loop][fiber][shutdown]") {
    auto jit = jit_k(R"SRC(
        module __fiberloop_stop__;

        g_loop        : k::lowlevel::FiberEventLoop* = null;
        g_promise     : Promise<int>* = null;
        g_interrupted : int = 0;
        g_slept       : int = 0;
        g_dropped     : int = 0;

        futureWaiter() : void {
            try {
                f : Future<int>! = g_promise->future();
                value : int = f->get(Duration::ofSeconds(5L));
            } catch (e: ThreadInterruptionException&) {
                g_interrupted = g_interrupted + 1;
            } catch (other: Throwable&) {
            }
        }

        sleeper() : void {
            try {
                Thread::sleep(Duration::ofSeconds(5L));
            } catch (e: ThreadInterruptionException&) {
                g_interrupted = g_interrupted + 1;
            }
        }

        stopper() : void {
            g_loop->stop();
            try {
                // The stopping task itself is not interrupted.
                Thread::sleep(Duration::ofMillis(10L));
                g_slept = 1;
            } catch (e: ThreadInterruptionException&) {
            }
        }

        queued() : void {
            g_dropped = 1;
        }

        test() : int throws(Throwable) {
            p : Promise<int>;
            g_promise = &p;
            loop : k::lowlevel::FiberEventLoop;
            g_loop = &loop;
            loop.execute(futureWaiter);
            loop.execute(sleeper);
            loop.execute(stopper);
            loop.execute(queued);
            loop.run();
            g_loop = null;
            g_promise = null;
            if (!loop.isShutdown()) return -1;
            return g_interrupted * 100 + g_slept * 10 + g_dropped;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 210);
}

TEST_CASE("FiberEventLoop: suspended tasks stay on their thread until destruction ends them", "[libk][io][event-loop][fiber][shutdown]") {
    auto jit = jit_k(R"SRC(
        module __fiberloop_owner__;

        g_loop    : k::lowlevel::FiberEventLoop* = null;
        g_foreign : int = 0;
        g_ended   : int = 0;

        sleeper() : void {
            try {
                Thread::sleep(Duration::ofSeconds(5L));
            } catch (e: ThreadInterruptionException&) {
                g_ended = 1;
            }
        }

        class Foreign : public Runnable {
        public:
            override run() : void {
                try {
                    g_loop->runOnce(Duration::ofMillis(0L));
                } catch (e: IllegalStateException&) {
                    g_foreign = 1;
                }
            }
        }

        test() : int throws(Throwable) {
            loop : k::lowlevel::FiberEventLoop! = new k::lowlevel::FiberEventLoop();
            g_loop = loop;
            loop->execute(sleeper);
            if (!loop->runOnce(Duration::ofSeconds(1L))) return -1;
            r : Foreign! = new Foreign();
            t : Thread! = new Thread(r);
            t.start();
            t.join();
            delete t;
            delete r;
            g_loop = null;
            delete loop;
            return g_foreign * 10 + g_ended;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 11);
}

TEST_CASE("FiberEventLoop: Thread.join and Condition waits suspend the loop task", "[libk][io][event-loop][fiber]") {
    auto jit = jit_k(R"SRC(
        module __fiberloop_join_condition__;

        g_loop      : k::lowlevel::FiberEventLoop* = null;
        g_release   : CountDownLatch(1L);
        g_lock      : Mutex;
        g_cond      : Condition* = null;
        g_ready     : int = 0;
        g_seen      : int = 0;
        g_result    : int = 0;
        g_remaining : int = 2;

        class LatchTask : public Runnable {
        public:
            override run() : void throws(Throwable) {
                if (g_release.await(Duration::ofSeconds(3L))) {
                    g_seen = 1;
                }
            }
        }

        finish() : void {
            g_remaining = g_remaining - 1;
            if (g_remaining == 0) {
                g_loop->stop();
            }
        }

        joiner() : void {
            try {
                r : LatchTask! = new LatchTask();
                t : Thread! = new Thread(r);
                t.start();
                t.join(Duration::ofSeconds(5L));
                g_result = g_result + 10 * g_seen;
                delete t;
                delete r;
            } catch (e: Throwable&) {
                g_result = -100;
            }
            finish();
        }

        waiter() : void {
            try {
                g_lock.lock();
                signalled : bool = true;
                while (g_ready == 0 && signalled) {
                    signalled = g_cond->await(Duration::ofSeconds(3L));
                }
                g_result = g_result + g_ready;
                g_lock.unlock();
            } catch (e: Throwable&) {
                g_result = -100;
            }
            finish();
        }

        signaller() : void {
            try {
                g_lock.lock();
                g_ready = 1;
                g_cond->signal();
                g_lock.unlock();
            } catch (e: Throwable&) {
                g_result = -100;
            }
            g_release.countDown();
        }

        test() : int throws(Throwable) {
            condition : Condition! = g_lock.newCondition();
            g_cond = condition;
            loop : k::lowlevel::FiberEventLoop;
            g_loop = &loop;
            loop.execute(joiner);
            loop.execute(waiter);
            loop.execute(signaller);
            loop.run();
            g_loop = null;
            g_cond = null;
            delete condition;
            return g_result;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 11);
}

TEST_CASE("FiberEventLoop: an I/O callback reaches its lease while a loop task waits", "[libk][io][event-loop][fiber][callback]") {
    auto jit = jit_k(R"SRC(
        module __fiberloop_io_callback__;

        g_loop      : k::lowlevel::FiberEventLoop* = null;
        g_delivered : CountDownLatch(1L);
        g_opened    : int = 0;
        g_result    : int = 0;

        opener() : void {
            try {
                lease : ExecutorLease! = g_loop->acquireLease();
                path : k::io::file::Path("/dev/null");
                completion : k::io::IoCompletion<k::io::file::FileChannel> =
                    [](r: k::io::IoResult<k::io::file::FileChannel>) {
                        if (r.hasResult()) g_opened = 1;
                        g_delivered.countDown();
                    };
                operation : k::io::IoOperation! = k::io::file::FileChannel::open(
                    path, k::io::file::OPEN_READ, completion, *lease);
                if (g_delivered.await(Duration::ofSeconds(3L))) {
                    g_result = 10 + g_opened;
                }
            } catch (e: Throwable&) {
                g_result = -1;
            }
            g_loop->stop();
        }

        test() : int throws(Throwable) {
            loop : k::lowlevel::FiberEventLoop;
            g_loop = &loop;
            loop.execute(opener);
            loop.run();
            g_loop = null;
            return g_result;
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    REQUIRE(fn() == 11);
}
