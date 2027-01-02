/*
 * K Language standard library — managed task stress tests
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

/*
 * Bounded, randomised runs of managed tasks.  Every program takes a seed which
 * drives its choices (scheduling still varies between runs); every wait is
 * timed so that a lost wake-up is reported instead of hanging.  Reproduce a
 * failure with K_STRESS_SEED=<seed>.
 */

#include <catch2/catch_all.hpp>

#include "../../klang/tests/helpers.hpp"

#include <cstdlib>
#include <string>
#include <sys/socket.h>
#include <vector>

#ifndef LIBK_KDI_DIR
#error "LIBK_KDI_DIR not defined — set via CMake target_compile_definitions"
#endif
#ifndef LIBK_LIB_DIR
#error "LIBK_LIB_DIR not defined — set via CMake target_compile_definitions"
#endif

namespace {

int g_socket_fds[2] = {-1, -1};

std::vector<int> stress_seeds() {
    const char* env = std::getenv("K_STRESS_SEED");
    if (env && *env) return {std::atoi(env)};
    return {1, 42, 20270102};
}

const std::string stress_prelude = R"K(
    next(state: int) : int {
        return (int) (((long) state * 1103515245L + 12345L) % 2147483648L);
    }

    roll(state: int, bound: int) : int {
        return (state / 65536) % bound;
    }

    // Nothing, a yield or a short sleep.
    pause(state: int) : void {
        kind : int = roll(state, 3);
        if (kind == 1) {
            Thread::yield();
        }
        if (kind == 2) {
            try {
                Thread::sleep(Duration::ofMillis((long) roll(state / 7, 3)));
            } catch (e: ThreadInterruptionException&) {
            }
        }
    }
)K";

void run_stress(const std::string& module, const std::string& body) {
    auto jit = gen_jit_with_stdlib("module " + module + ";\n" + body + stress_prelude,
                                   LIBK_KDI_DIR, LIBK_LIB_DIR);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)(int)>("test");
    REQUIRE(fn);
    for (int seed : stress_seeds()) {
        INFO("K_STRESS_SEED=" << seed);
        REQUIRE(fn(seed) == 0);
    }
}

} // anonymous namespace

extern "C" int stress_socketpair() noexcept {
    return socketpair(AF_UNIX, SOCK_STREAM, 0, g_socket_fds);
}
extern "C" int stress_socket(int end) noexcept {
    return g_socket_fds[end];
}

TEST_CASE("Fiber stress: nested spawning and waiting on two carriers", "[libk][fiber][stress]") {
    run_stress("__stress_nested__", R"K(
        g_exec : k::lowlevel::FiberPoolExecutor* = null;

        // Number of leaves of a binary tree of tasks, each waiting for its children.
        node(depth: int, seed: int) : int {
            pause(seed);
            if (depth == 0) return 1;
            try {
                a : int = next(seed);
                b : int = next(a);
                d : int = depth - 1;
                left : Future<int>! = execute<int>(*g_exec, [d, a]() : int { return node(d, a); });
                right : Future<int>! = execute<int>(*g_exec, [d, b]() : int { return node(d, b); });
                return left->get(Duration::ofSeconds(30L)) + right->get(Duration::ofSeconds(30L));
            } catch (e: Throwable&) {
                return -100000;
            }
            return -100000;
        }

        test(seed: int) : int throws(Throwable) {
            exec : k::lowlevel::FiberPoolExecutor(2);
            g_exec = &exec;
            total : int = 0;
            s : int = seed;
            i : int = 0;
            while (i < 4) {
                s = next(s);
                w : int = s;
                root : Future<int>! = execute<int>(exec, [w]() : int { return node(4, w); });
                total = total + root->get(Duration::ofSeconds(60L));
                ++i;
            }
            exec.shutdown();
            if (!exec.awaitTermination(Duration::ofSeconds(10L))) return -1;
            g_exec = null;
            return total - 64;
        }
    )K");
}

TEST_CASE("Fiber stress: synchronisation primitives keep their invariants", "[libk][fiber][stress]") {
    run_stress("__stress_sync__", R"K(
        g_mutex     : Mutex;
        g_semaphore : Semaphore(3);
        g_rw        : ReadWriteLock;
        g_count     : Mutex;
        g_qlock     : Mutex;
        g_qready    : Condition! = null;
        g_done      : Semaphore(0);
        g_inside    : int = 0;
        g_permits   : int = 0;
        g_readers   : int = 0;
        g_writers   : int = 0;
        g_items     : int = 0;
        g_consumed  : int = 0;
        g_errors    : int = 0;

        fail() : void {
            locker : MutexLocker(g_count);
            g_errors = g_errors + 1;
        }

        exclusive(s: int) : void {
            locker : MutexLocker(g_mutex);
            g_inside = g_inside + 1;
            if (g_inside != 1) fail();
            pause(s);
            g_inside = g_inside - 1;
        }

        permits(delta: int) : void {
            locker : MutexLocker(g_count);
            g_permits = g_permits + delta;
            if (g_permits > 3) g_errors = g_errors + 1;
        }

        limited(s: int) : void {
            try {
                g_semaphore.acquire();
                permits(1);
                pause(s);
                permits(-1);
                g_semaphore.release();
            } catch (e: ThreadInterruptionException&) {
                fail();
            }
        }

        holders(readers: int, writers: int) : void {
            locker : MutexLocker(g_count);
            g_readers = g_readers + readers;
            g_writers = g_writers + writers;
            if (g_writers > 1) g_errors = g_errors + 1;
            if (g_writers == 1 && g_readers != 0) g_errors = g_errors + 1;
        }

        shared(s: int) : void {
            g_rw.readLock();
            holders(1, 0);
            pause(s);
            holders(-1, 0);
            try { g_rw.readUnlock(); } catch (e: IllegalMonitorStateException&) { fail(); }
        }

        unique(s: int) : void {
            g_rw.writeLock();
            holders(0, 1);
            pause(s);
            holders(0, -1);
            try { g_rw.writeUnlock(); } catch (e: IllegalMonitorStateException&) { fail(); }
        }

        produce() : void {
            locker : MutexLocker(g_qlock);
            g_items = g_items + 1;
            try { g_qready->signal(); } catch (e: IllegalMonitorStateException&) { fail(); }
        }

        consume() : void {
            locker : MutexLocker(g_qlock);
            try {
                while (g_items == 0) {
                    if (!g_qready->await(Duration::ofSeconds(20L))) {
                        fail();
                        return;
                    }
                }
                g_items = g_items - 1;
                g_consumed = g_consumed + 1;
            } catch (e: Throwable&) {
                fail();
            }
        }

        worker(seed: int, index: int) : void {
            s : int = seed;
            i : int = 0;
            while (i < 6) {
                s = next(s);
                kind : int = roll(s, 4);
                if (kind == 0) exclusive(next(s));
                if (kind == 1) limited(next(s));
                if (kind == 2) shared(next(s));
                if (kind == 3) unique(next(s));
                ++i;
            }
            // Consumers may be admitted before their producers.
            if (index % 2 == 0) consume();
            else produce();
            g_done.release();
        }

        test(seed: int) : int throws(Throwable) {
            g_consumed = 0;
            g_errors = 0;
            g_qready = g_qlock.newCondition();
            exec : k::lowlevel::FiberPoolExecutor(3);
            i : int = 0;
            while (i < 48) {
                w : int = next(seed + i);
                n : int = i;
                exec.execute([w, n]() { worker(w, n); });
                ++i;
            }
            // The calling thread contends too.
            j : int = 0;
            while (j < 10) {
                exclusive(next(seed + j));
                ++j;
            }
            if (!g_done.tryAcquire(48, Duration::ofSeconds(60L))) return -1;
            exec.shutdown();
            if (!exec.awaitTermination(Duration::ofSeconds(10L))) return -2;
            if (g_errors != 0) return -3;
            if (g_consumed != 24) return -4;
            return g_items;
        }
    )K");
}

TEST_CASE("Fiber stress: timed Future waits race completion and cancellation", "[libk][fiber][stress]") {
    run_stress("__stress_future__", R"K(
        g_exec      : k::lowlevel::FiberPoolExecutor* = null;
        g_lock      : Mutex;
        g_done      : Semaphore(0);
        g_completed : int = 0;
        g_errors    : int = 0;

        finish(ok: bool) : void {
            {
                locker : MutexLocker(g_lock);
                if (ok) g_completed = g_completed + 1;
                else g_errors = g_errors + 1;
            }
            g_done.release();
        }

        produce(millis: int, value: int) : int {
            try {
                Thread::sleep(Duration::ofMillis((long) millis));
            } catch (e: ThreadInterruptionException&) {
            }
            return value;
        }

        waiter(seed: int, index: int) : void {
            millis : int = roll(seed, 6);
            limit : int = roll(next(seed), 6);
            cancelled : bool = false;
            try {
                f : Future<int>! = execute<int>(*g_exec,
                    [millis, index]() : int { return produce(millis, index); });
                try {
                    early : int = f->get(Duration::ofMillis((long) limit));
                    finish(early == index);
                    return;
                } catch (e: TimeoutException&) {
                }
                if (roll(next(next(seed)), 3) == 0) cancelled = f->cancel();
                try {
                    // A completion cannot be lost by an earlier timeout.
                    late : int = f->get(Duration::ofSeconds(20L));
                    finish(!cancelled && late == index);
                } catch (e: CancellationException&) {
                    finish(cancelled);
                }
            } catch (e: Throwable&) {
                finish(false);
            }
        }

        test(seed: int) : int throws(Throwable) {
            g_completed = 0;
            g_errors = 0;
            exec : k::lowlevel::FiberPoolExecutor(2);
            g_exec = &exec;
            s : int = seed;
            i : int = 0;
            while (i < 64) {
                s = next(s);
                w : int = s;
                n : int = i;
                exec.execute([w, n]() { waiter(w, n); });
                ++i;
            }
            if (!g_done.tryAcquire(64, Duration::ofSeconds(60L))) return -1;
            exec.shutdown();
            if (!exec.awaitTermination(Duration::ofSeconds(10L))) return -2;
            g_exec = null;
            if (g_errors != 0) return -3;
            return g_completed - 64;
        }
    )K");
}

TEST_CASE("Fiber stress: cancelAll races starting and waiting tasks", "[libk][fiber][stress][interrupt]") {
    run_stress("__stress_cancel__", R"K(
        g_lock    : Mutex;
        g_never   : CountDownLatch(1L);
        g_empty   : Semaphore(0);
        g_started : int = 0;
        g_ended   : int = 0;
        g_missed  : int = 0;

        // Wait in random ways until interrupted.
        spin(seed: int) : void {
            {
                locker : MutexLocker(g_lock);
                g_started = g_started + 1;
            }
            s : int = seed;
            i : int = 0;
            running : bool = true;
            while (running && i < 5000) {
                s = next(s);
                kind : int = roll(s, 4);
                try {
                    if (kind == 0) Thread::sleep(Duration::ofMillis((long) roll(next(s), 3)));
                    if (kind == 1) g_empty.tryAcquire(Duration::ofMillis(1L));
                    if (kind == 2) g_never.await(Duration::ofMillis(2L));
                    if (kind == 3) {
                        Thread::yield();
                        if (Thread::interrupted()) running = false;
                    }
                } catch (e: ThreadInterruptionException&) {
                    running = false;
                }
                ++i;
            }
            locker : MutexLocker(g_lock);
            if (running) g_missed = g_missed + 1;
            g_ended = g_ended + 1;
        }

        test(seed: int) : int throws(Throwable) {
            exec : ApplicationExecutor& = Application::executor();
            s : int = seed;
            round : int = 0;
            while (round < 8) {
                i : int = 0;
                while (i < 32) {
                    w : int = next(s + i);
                    exec.execute([w]() { spin(w); });
                    ++i;
                }
                s = next(s);
                Thread::sleep(Duration::ofMillis((long) roll(s, 5)));
                exec.cancelAll();
                if (!exec.awaitIdle(Duration::ofSeconds(30L))) return -1;
                if (exec.pendingTaskCount() != 0u) return -2;
                if (g_started != g_ended) return -3;
                ++round;
            }
            return g_missed;
        }
    )K");
}

TEST_CASE("Fiber stress: interrupts reach their task only, also late ones", "[libk][fiber][stress][interrupt]") {
    run_stress("__stress_interrupt__", R"K(
        g_victim  : Thread! = null;
        g_ready   : Semaphore(0);
        g_done    : Semaphore(0);
        g_never   : CountDownLatch(1L);
        g_empty   : Semaphore(0);
        g_outcome : int = 0;
        g_leaks   : int = 0;

        victim(seed: int) : void {
            g_victim = Thread::current();
            g_ready.release();
            try {
                kind : int = roll(seed, 3);
                if (kind == 0) Thread::sleep(Duration::ofSeconds(10L));
                if (kind == 1) g_empty.tryAcquire(Duration::ofSeconds(10L));
                if (kind == 2) g_never.await(Duration::ofSeconds(10L));
                g_outcome = 1;
            } catch (e: ThreadInterruptionException&) {
                g_outcome = 2;
            }
            g_done.release();
        }

        // Runs on the recycled fiber of the previous task.
        checker() : void {
            if (Thread::interrupted()) g_leaks = g_leaks + 1;
            try {
                Thread::sleep(Duration::ofMillis(1L));
            } catch (e: ThreadInterruptionException&) {
                g_leaks = g_leaks + 1;
            }
            g_done.release();
        }

        test(seed: int) : int throws(Throwable) {
            g_leaks = 0;
            exec : k::lowlevel::FiberPoolExecutor(1);
            s : int = seed;
            i : int = 0;
            while (i < 30) {
                s = next(s);
                w : int = s;
                g_outcome = 0;
                exec.execute([w]() { victim(w); });
                if (!g_ready.tryAcquire(Duration::ofSeconds(10L))) return -1;
                pause(next(s));
                g_victim->interrupt();
                if (!g_done.tryAcquire(Duration::ofSeconds(20L))) return -2;
                if (g_outcome != 2) return -3;
                g_victim->interrupt();
                exec.execute(checker);
                g_victim->interrupt();
                if (!g_done.tryAcquire(Duration::ofSeconds(10L))) return -4;
                g_victim->interrupt();
                g_victim = null;
                ++i;
            }
            return g_leaks;
        }
    )K");
}

TEST_CASE("Fiber stress: executors shut down under load", "[libk][fiber][stress][shutdown]") {
    run_stress("__stress_shutdown__", R"K(
        g_lock  : Mutex;
        g_never : CountDownLatch(1L);
        g_ran   : int = 0;

        step(seed: int) : void {
            pause(seed);
            if (roll(next(seed), 4) == 0) {
                try {
                    g_never.await(Duration::ofMillis(3L));
                } catch (e: ThreadInterruptionException&) {
                }
            }
            locker : MutexLocker(g_lock);
            g_ran = g_ran + 1;
        }

        value(seed: int) : int {
            pause(seed);
            return 1;
        }

        idle() : void {}

        test(seed: int) : int throws(Throwable) {
            s : int = seed;
            round : int = 0;
            while (round < 12) {
                s = next(s);
                carriers : unsigned int = (unsigned int) (1 + roll(s, 3));
                exec : k::lowlevel::FiberPoolExecutor(carriers);
                before : int = g_ran;
                i : int = 0;
                while (i < 24) {
                    w : int = next(s + i);
                    exec.execute([w]() { step(w); });
                    ++i;
                }
                v : int = next(s);
                result : Future<int>! = execute<int>(exec, [v]() : int { return value(v); });
                now : bool = roll(next(v), 2) == 0;
                pause(next(next(v)));
                if (now) exec.shutdownNow();
                else exec.shutdown();
                rejected : bool = false;
                try {
                    exec.execute(idle);
                } catch (e: RejectedExecutionException&) {
                    rejected = true;
                }
                if (!rejected) return -1;
                if (!exec.awaitTermination(Duration::ofSeconds(10L))) return -2;
                // A dropped task cancels its Future: none stays pending.
                try {
                    if (result->get(Duration::ofSeconds(1L)) != 1) return -3;
                } catch (e: CancellationException&) {
                    if (!now) return -4;
                } catch (e: Throwable&) {
                    return -5;
                }
                if (!now && g_ran - before != 24) return -6;
                if (g_ran - before > 24) return -7;
                ++round;
            }
            return 0;
        }
    )K");
}

TEST_CASE("Fiber stress: socket reads race data, interrupt, close and timeout", "[libk][fiber][stress][io]") {
    run_stress("__stress_io__", R"K(
        @ffi::Extern("C") stress_socketpair() : int;
        @ffi::Extern("C") stress_socket(end: int) : int;

        g_a       : k::io::SocketChannel! = null;
        g_b       : k::io::SocketChannel! = null;
        g_reader  : Thread! = null;
        g_ready   : Semaphore(0);
        g_done    : Semaphore(0);
        g_acted   : Semaphore(0);
        g_outcome : int = 0;
        g_timeout : long = 0L;

        reader() : void {
            g_reader = Thread::current();
            g_ready.release();
            buffer : k::io::ByteBuffer! = k::io::ByteBuffer::allocate(4u);
            try {
                n : int = g_a->readSync(buffer, g_timeout);
                g_outcome = 1;
            } catch (e: ThreadInterruptionException&) {
                g_outcome = 2;
            } catch (e: k::io::ClosedChannelException&) {
                g_outcome = 3;
            } catch (e: CancellationException&) {
                g_outcome = 3;
            } catch (e: TimeoutException&) {
                g_outcome = 4;
            } catch (e: Throwable&) {
                g_outcome = 5;
            }
            g_done.release();
        }

        writer() : void {
            buffer : k::io::ByteBuffer! = k::io::ByteBuffer::allocate(4u);
            try {
                n : int = g_b->writeSync(buffer, 5000000000L);
            } catch (e: Throwable&) {
            }
            g_acted.release();
        }

        closer() : void {
            try {
                g_a->close();
            } catch (e: Throwable&) {
            }
            g_acted.release();
        }

        test(seed: int) : int throws(Throwable) {
            // One carrier: a read blocking it would starve the writer and closer.
            exec : k::lowlevel::FiberPoolExecutor(1);
            s : int = seed;
            i : int = 0;
            while (i < 40) {
                s = next(s);
                action : int = roll(s, 4);
                if (stress_socketpair() != 0) return -1;
                g_a = new k::io::SocketChannel(stress_socket(0));
                g_b = new k::io::SocketChannel(stress_socket(1));
                g_outcome = 0;
                g_timeout = 10000000000L;
                if (action == 3) g_timeout = 5000000L;
                exec.execute(reader);
                if (!g_ready.tryAcquire(Duration::ofSeconds(10L))) return -2;
                pause(next(s));
                if (action == 0) exec.execute(writer);
                if (action == 1) g_reader->interrupt();
                if (action == 2) exec.execute(closer);
                if (!g_done.tryAcquire(Duration::ofSeconds(20L))) return -3;
                if (action == 0 || action == 2) {
                    if (!g_acted.tryAcquire(Duration::ofSeconds(20L))) return -4;
                }
                if (g_outcome != action + 1) return -100 - 10 * action - g_outcome;
                try {
                    g_a->close();
                    g_b->close();
                } catch (e: Throwable&) {
                    return -5;
                }
                g_a = null;
                g_b = null;
                g_reader = null;
                ++i;
            }
            return 0;
        }
    )K");
}
