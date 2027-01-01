/*
 * Native fiber runtime tests: managed endpoints driven directly through the
 * libk C ABI, without JIT-compiled K code.
 * Copyright 2026 Emilien Kia. Licensed under the Apache License, Version 2.0.
 */
#include <catch2/catch_all.hpp>
#include "../src/runtime/callable_abi.h"

#include <dlfcn.h>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <chrono>
#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef LIBK_LIB_DIR
#error "LIBK_LIB_DIR not defined — set via CMake target_compile_definitions"
#endif

namespace {

template<class T> T symbol(void* lib, const char* name) {
    void* ptr = dlsym(lib, name);
    REQUIRE(ptr != nullptr);
    return reinterpret_cast<T>(ptr);
}

struct Lib {
    void* handle;
    void* (*create_managed)();
    int (*enqueue)(void*, KCallable, KCallable, void*, int);
    int (*dequeue_and_run)(void*);
    void (*drain)(void*);
    void (*close)(void*);
    void (*release)(void*);
    void (*yield)();
    void* (*current)();
    void (*interrupt)(void*);
    bool (*interrupted_and_clear)();
    uint64_t (*sync_id)();
    size_t (*stack_size)();
    int (*sleep_nanos)(int64_t);
    void* (*mutex_create)(bool);
    void (*mutex_destroy)(void*);
    void (*mutex_lock)(void*);
    int (*mutex_unlock)(void*);
    void* (*condition_create)(void*);
    void (*condition_destroy)(void*);
    int (*condition_await)(void*, int64_t, bool);
    int (*condition_signal_all)(void*);
    void* (*io_context)();
    void (*set_io_context)(void*);
    void* (*current_retained)();
    int (*join)(void*);
    void (*destroy)(void*);
    bool (*is_interrupted)(const void*);
    void* (*future_create)();
    void (*future_destroy)(void*);
    void (*future_lock)(void*);
    void (*future_unlock)(void*);
    Lib() {
        handle = dlopen((std::string(LIBK_LIB_DIR) + "/libk.so").c_str(), RTLD_NOW | RTLD_GLOBAL);
        REQUIRE(handle);
        create_managed = symbol<decltype(create_managed)>(handle, "__k_native_queue_create_managed");
        enqueue = symbol<decltype(enqueue)>(handle, "__k_native_queue_enqueue");
        dequeue_and_run = symbol<decltype(dequeue_and_run)>(handle, "__k_native_queue_dequeue_and_run");
        drain = symbol<decltype(drain)>(handle, "__k_native_queue_drain_carrier");
        close = symbol<decltype(close)>(handle, "__k_native_queue_close");
        release = symbol<decltype(release)>(handle, "__k_native_queue_release");
        yield = symbol<decltype(yield)>(handle, "__k_thread_yield");
        current = symbol<decltype(current)>(handle, "__k_thread_current_native");
        interrupt = symbol<decltype(interrupt)>(handle, "__k_thread_interrupt");
        interrupted_and_clear = symbol<decltype(interrupted_and_clear)>(handle, "__k_thread_interrupted_and_clear");
        sync_id = symbol<decltype(sync_id)>(handle, "k_sync_current_thread_id");
        stack_size = symbol<decltype(stack_size)>(handle, "k_fiber_stack_size");
        sleep_nanos = symbol<decltype(sleep_nanos)>(handle, "__k_thread_sleep_nanos");
        mutex_create = symbol<decltype(mutex_create)>(handle, "k_mutex_create");
        mutex_destroy = symbol<decltype(mutex_destroy)>(handle, "k_mutex_destroy");
        mutex_lock = symbol<decltype(mutex_lock)>(handle, "k_mutex_lock");
        mutex_unlock = symbol<decltype(mutex_unlock)>(handle, "k_mutex_unlock");
        condition_create = symbol<decltype(condition_create)>(handle, "k_condition_create");
        condition_destroy = symbol<decltype(condition_destroy)>(handle, "k_condition_destroy");
        condition_await = symbol<decltype(condition_await)>(handle, "k_condition_await");
        condition_signal_all = symbol<decltype(condition_signal_all)>(handle, "k_condition_signal_all");
        io_context = symbol<decltype(io_context)>(handle, "k_execution_context_current");
        set_io_context = symbol<decltype(set_io_context)>(handle, "k_execution_context_set_current");
        current_retained = symbol<decltype(current_retained)>(handle, "__k_thread_current_retained");
        join = symbol<decltype(join)>(handle, "__k_thread_join");
        destroy = symbol<decltype(destroy)>(handle, "__k_thread_destroy");
        is_interrupted = symbol<decltype(is_interrupted)>(handle, "__k_thread_is_interrupted");
        future_create = symbol<decltype(future_create)>(handle, "__k_future_create");
        future_destroy = symbol<decltype(future_destroy)>(handle, "__k_future_destroy");
        future_lock = symbol<decltype(future_lock)>(handle, "__k_future_lock");
        future_unlock = symbol<decltype(future_unlock)>(handle, "__k_future_unlock");
    }
};

Lib& lib() {
    static Lib* instance = new Lib;
    return *instance;
}

/* A task is a heap-allocated std::function run by a static trampoline. */
struct Task {
    std::function<void()> body;
    static void run(void* p) { static_cast<Task*>(p)->body(); }
    static void drop(void* p) { delete static_cast<Task*>(p); }
};

void submit(void* queue, std::function<void()> body) {
    auto* task = new Task{std::move(body)};
    KCallable run{reinterpret_cast<void*>(&Task::run), nullptr};
    KCallable drop{reinterpret_cast<void*>(&Task::drop), nullptr};
    REQUIRE(lib().enqueue(queue, run, drop, task, 0) == 0);
}

/* Serve `queue` on the calling thread until it is closed and drained. */
void carry(void* queue) {
    while (lib().dequeue_and_run(queue) > 0) {}
    lib().drain(queue);
}

/* Close and serve `queue` on one carrier thread, then release it. */
void run_one_carrier(void* queue) {
    lib().close(queue);
    std::thread carrier([queue] { carry(queue); });
    carrier.join();
    lib().release(queue);
}

} // namespace

TEST_CASE("Fiber: yield interleaves tasks of one carrier", "[libk][fiber]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    std::vector<std::string> log;
    for (const char* name : {"A", "B"}) {
        std::string id = name;
        submit(q, [&log, id] {
            for (int i = 0; i < 3; ++i) {
                log.push_back(id + std::to_string(i));
                lib().yield();
            }
        });
    }
    run_one_carrier(q);
    REQUIRE(log.size() == 6);
    auto pos = [&](const std::string& v) {
        return std::find(log.begin(), log.end(), v) - log.begin();
    };
    CHECK(pos("B0") < pos("A2"));
    CHECK(pos("A0") < pos("B2"));
    CHECK(pos("A0") < pos("A1"));
    CHECK(pos("A1") < pos("A2"));
    CHECK(pos("B0") < pos("B1"));
}

TEST_CASE("Fiber: registers, stack and errno survive switches", "[libk][fiber]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    std::atomic<int> ok{0};
    for (int seed = 1; seed <= 3; ++seed) {
        submit(q, [&ok, seed] {
            volatile double acc = seed * 1.5;
            volatile int locals[64];
            for (int i = 0; i < 64; ++i) locals[i] = seed * 1000 + i;
            errno = 100 + seed;
            bool good = true;
            for (int round = 0; round < 5; ++round) {
                acc = acc * 2.0 + std::sqrt(static_cast<double>(seed));
                lib().yield();
                good = good && errno == 100 + seed;
                errno = 100 + seed;
            }
            double expected = seed * 1.5;
            for (int round = 0; round < 5; ++round)
                expected = expected * 2.0 + std::sqrt(static_cast<double>(seed));
            for (int i = 0; i < 64; ++i) good = good && locals[i] == seed * 1000 + i;
            if (good && acc == expected) ok.fetch_add(1);
        });
    }
    run_one_carrier(q);
    CHECK(ok.load() == 3);
}

TEST_CASE("Fiber: suspending inside catch keeps each fiber's caught exception", "[libk][fiber][exceptions]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    std::string seen_a, seen_b;
    int uncaught_a = -1, uncaught_b = -1;
    submit(q, [&] {
        try {
            throw std::runtime_error("a");
        } catch (...) {
            lib().yield();
            lib().yield();
            uncaught_a = std::uncaught_exceptions();
            try {
                throw;
            } catch (const std::exception& e) {
                seen_a = e.what();
            }
        }
    });
    submit(q, [&] {
        try {
            throw std::logic_error("b");
        } catch (...) {
            lib().yield();
            uncaught_b = std::uncaught_exceptions();
            try {
                throw;
            } catch (const std::exception& e) {
                seen_b = e.what();
            }
        }
    });
    run_one_carrier(q);
    CHECK(seen_a == "a");
    CHECK(seen_b == "b");
    CHECK(uncaught_a == 0);
    CHECK(uncaught_b == 0);
}

TEST_CASE("Fiber: each task has its own thread, interrupt and lock identity", "[libk][fiber][identity]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    void* carrier_thread = nullptr;
    void* threads[2] = {};
    void* threads_after[2] = {};
    uint64_t ids[2] = {}, ids_after[2] = {};
    bool interrupted[2] = {};
    for (int i = 0; i < 2; ++i) {
        submit(q, [&, i] {
            threads[i] = lib().current();
            ids[i] = lib().sync_id();
            if (i == 0) lib().interrupt(lib().current());
            // Several yields keep both tasks resident at the same time (a
            // finished task's record is recycled by the next one).
            for (int k = 0; k < 4; ++k) lib().yield();
            threads_after[i] = lib().current();
            ids_after[i] = lib().sync_id();
            interrupted[i] = lib().interrupted_and_clear();
        });
    }
    lib().close(q);
    std::thread carrier([&] {
        carrier_thread = lib().current();
        carry(q);
    });
    carrier.join();
    lib().release(q);

    CHECK(threads[0] != nullptr);
    CHECK(threads[0] != threads[1]);
    CHECK(threads[0] != carrier_thread);
    CHECK(threads[0] == threads_after[0]);
    CHECK(threads[1] == threads_after[1]);
    CHECK(ids[0] != ids[1]);
    CHECK(ids[0] == ids_after[0]);
    CHECK(ids[1] == ids_after[1]);
    CHECK(interrupted[0]);
    CHECK_FALSE(interrupted[1]);
}

TEST_CASE("Fiber: drain finishes resident fibers after the queue is closed", "[libk][fiber][shutdown]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    int steps = 0;
    bool second_ran = false;
    submit(q, [&] {
        for (int i = 0; i < 100; ++i) {
            ++steps;
            lib().yield();
        }
    });
    submit(q, [&] { second_ran = true; });
    int first_step = -1;
    std::thread carrier([&] {
        // One step starts the first task, which yields and stays resident.
        first_step = lib().dequeue_and_run(q);
        lib().close(q);
        lib().drain(q);
    });
    carrier.join();
    CHECK(first_step == 1);
    CHECK(steps == 100);
    CHECK_FALSE(second_ran); // drain never admits new work
    // The queued task is still owned by the queue and dropped on release.
    lib().release(q);
}

namespace {
int recurse(int depth) {
    volatile char frame[4096];
    frame[0] = static_cast<char>(depth);
    if (depth == 0) return frame[0];
    return recurse(depth - 1) + frame[0];
}
} // namespace

TEST_CASE("Fiber: stack overflow hits the guard page", "[libk][fiber][stack]") {
    size_t stack = lib().stack_size();
    REQUIRE(stack >= 64 * 1024);
    int depth = static_cast<int>(stack / 4096) * 4;
    pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        signal(SIGSEGV, SIG_DFL);
        void* q = lib().create_managed();
        if (!q) _exit(2);
        auto* task = new Task{[depth] { recurse(depth); }};
        KCallable run{reinterpret_cast<void*>(&Task::run), nullptr};
        KCallable drop{reinterpret_cast<void*>(&Task::drop), nullptr};
        if (lib().enqueue(q, run, drop, task, 0) != 0) _exit(3);
        lib().close(q);
        carry(q);
        _exit(0);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGSEGV);
}

// ─── Fiber-aware parking (park lot, sleep, interrupt) ─────────────────────

TEST_CASE("Fiber: sleeping tasks of one carrier overlap", "[libk][fiber][park]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    std::atomic<int> done{0};
    for (int i = 0; i < 4; ++i) {
        submit(q, [&done] {
            if (lib().sleep_nanos(200'000'000LL) == 0) done.fetch_add(1);
        });
    }
    auto start = std::chrono::steady_clock::now();
    run_one_carrier(q);
    auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(done.load() == 4);
    // Serialised sleeps would take 800 ms on a single carrier.
    CHECK(elapsed < std::chrono::milliseconds(600));
}

TEST_CASE("Fiber: mutex contention between fibers of one carrier", "[libk][fiber][park]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    void* m = lib().mutex_create(false);
    REQUIRE(m);
    std::vector<int> order;
    submit(q, [&] {
        lib().mutex_lock(m);
        order.push_back(1);
        lib().yield(); // the second task now contends and must park
        lib().yield();
        order.push_back(2);
        lib().mutex_unlock(m);
    });
    submit(q, [&] {
        lib().mutex_lock(m);
        order.push_back(3);
        lib().mutex_unlock(m);
    });
    run_one_carrier(q);
    lib().mutex_destroy(m);
    CHECK(order == std::vector<int>{1, 2, 3});
}

TEST_CASE("Fiber: condition ping-pong between fibers of one carrier", "[libk][fiber][park]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    void* m = lib().mutex_create(false);
    void* c = lib().condition_create(m);
    REQUIRE(c);
    int turn = 0;
    int rounds[2] = {0, 0};
    for (int me = 0; me < 2; ++me) {
        submit(q, [&, me] {
            lib().mutex_lock(m);
            for (int i = 0; i < 20; ++i) {
                while (turn != me) lib().condition_await(c, -1, false);
                ++rounds[me];
                turn = 1 - me;
                lib().condition_signal_all(c);
            }
            lib().mutex_unlock(m);
        });
    }
    run_one_carrier(q);
    lib().condition_destroy(c);
    lib().mutex_destroy(m);
    CHECK(rounds[0] == 20);
    CHECK(rounds[1] == 20);
}

TEST_CASE("Fiber: mutex stress across carriers, fibers and threads", "[libk][fiber][park][stress]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    void* m = lib().mutex_create(false);
    REQUIRE(m);
    long counter = 0;
    constexpr int fibers = 40, threads = 2, iterations = 200;
    auto body = [&] {
        for (int i = 0; i < iterations; ++i) {
            lib().mutex_lock(m);
            long v = counter;
            if ((i & 7) == 0) lib().yield();
            counter = v + 1;
            lib().mutex_unlock(m);
        }
    };
    for (int i = 0; i < fibers; ++i) submit(q, body);
    lib().close(q);
    std::vector<std::thread> workers;
    for (int i = 0; i < 2; ++i) workers.emplace_back([q] { carry(q); });
    for (int i = 0; i < threads; ++i) workers.emplace_back(body);
    for (auto& w : workers) w.join();
    lib().release(q);
    lib().mutex_destroy(m);
    CHECK(counter == long(fibers + threads) * iterations);
}

TEST_CASE("Fiber: interrupting a parked fiber wakes it", "[libk][fiber][park][interrupt]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    std::atomic<void*> sleeper{nullptr};
    int result = -1;
    bool other_ran = false;
    submit(q, [&] {
        sleeper.store(lib().current());
        result = lib().sleep_nanos(10'000'000'000LL);
        lib().interrupted_and_clear();
    });
    submit(q, [&] { other_ran = true; });
    lib().close(q);
    std::thread carrier([q] { carry(q); });
    while (!sleeper.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    lib().interrupt(sleeper.load());
    carrier.join();
    lib().release(q);
    CHECK(result == 1);
    CHECK(other_ran);
}

TEST_CASE("Fiber: future publication lock parks a contending fiber", "[libk][fiber][park][future]") {
    void* future = lib().future_create();
    REQUIRE(future);
    void* q = lib().create_managed();
    REQUIRE(q);
    std::vector<int> order;
    std::atomic<bool> done{false};
    submit(q, [&] {
        lib().future_lock(future);
        order.push_back(1);
        for (int i = 0; i < 5; ++i) lib().yield(); // the second task contends
        order.push_back(2);
        lib().future_unlock(future);
    });
    submit(q, [&] {
        lib().future_lock(future);
        order.push_back(3);
        lib().future_unlock(future);
    });
    lib().close(q);
    std::thread carrier([&] {
        carry(q);
        done.store(true);
    });
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (!done.load()) {
        carrier.detach(); // deadlocked for good: leak it with its queue
        FAIL("carrier blocked on the publication lock");
    }
    carrier.join();
    lib().release(q);
    lib().future_destroy(future);
    CHECK(order == std::vector<int>{1, 2, 3});
}

TEST_CASE("Fiber: I/O execution context follows its fiber", "[libk][fiber][io-context]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    int marker_a = 0, marker_b = 0;
    bool a_ok = false, b_ok = false;
    void* after = reinterpret_cast<void*>(1);
    submit(q, [&] {
        void* previous = lib().io_context();
        lib().set_io_context(&marker_a);
        for (int i = 0; i < 3; ++i) lib().yield();
        a_ok = lib().io_context() == &marker_a;
        lib().set_io_context(previous);
    });
    submit(q, [&] {
        void* previous = lib().io_context();
        lib().set_io_context(&marker_b);
        for (int i = 0; i < 6; ++i) lib().yield(); // finishes after A
        b_ok = lib().io_context() == &marker_b;
        lib().set_io_context(previous);
    });
    lib().close(q);
    std::thread carrier([&] {
        carry(q);
        after = lib().io_context();
    });
    carrier.join();
    lib().release(q);
    CHECK(a_ok);
    CHECK(b_ok);
    CHECK(after == nullptr);
}

TEST_CASE("Fiber: a retained task handle outlives its task", "[libk][fiber][identity]") {
    void* q = lib().create_managed();
    REQUIRE(q);
    void* handle = nullptr;
    void* next_task = nullptr;
    submit(q, [&] { handle = lib().current_retained(); });
    submit(q, [&] {
        next_task = lib().current();
        lib().yield();
    });
    run_one_carrier(q); // releases the queue and every pooled fiber
    REQUIRE(handle != nullptr);
    CHECK(handle != next_task);
    lib().interrupt(handle); // no task left to wake: must be harmless
    CHECK(lib().is_interrupted(handle));
    CHECK(lib().join(handle) == 0); // the ended task is terminated
    lib().destroy(handle);
    CHECK(lib().current_retained() == nullptr); // not in a managed task
}
