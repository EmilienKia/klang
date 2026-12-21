/*
 * K Language compiler
 *
 * Copyright 2026 Emilien Kia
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
 * Process-exit lifecycle of a JIT owned by a function-local static.
 *
 * The JIT is destroyed by exit() static destruction in a forked child, the same
 * way test harnesses hold it. Its deinitialization must neither crash nor be
 * skipped: the K static destructor must still run and report through a pipe.
 * Some scenarios first run the JIT code on many short-lived worker threads,
 * mirroring suites that create hundreds of threads before the process exits.
 * Others repeatedly throw through owner-returning calls whose result is discarded,
 * the pattern shared by the failing crypto cases, so that any heap damage from
 * unwinding surfaces in the first LLVM compilation made after the run.
 */

#include <catch2/catch_all.hpp>

#include "helpers.hpp"

#include <cerrno>
#include <cstdlib>
#include <iostream>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <memory>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace {

int exit_marker_fd = -1;

constexpr unsigned char exit_marker_value = 7;

struct ExitScenario {
    bool optimize;
    bool lookup_before_exit;
    int worker_threads;
    int exception_rounds;
    // Scribble freed heap memory (glibc only) so that use of already destroyed
    // statics faults deterministically instead of reading stale-but-intact data.
    bool perturb_heap;
    // Lookups are all deferred until the static holder is fully constructed, i.e. after
    // its destructor is registered with exit(). With a module without static destructor
    // ORC compiles it to native code lazily on the first lookup.
    bool lazy_module;
    // The module defines a static destructor writing the exit marker.
    bool static_dtor;
};

ExitScenario exit_scenario{};

constexpr const char* eager_module_prelude = R"K(
            module gen_jit_exit_01;

            @ffi::Extern("C") __k_test_jit_exit_marker(value : int) : int;

            struct Finalizer {
                static ~Finalizer() {
                    __k_test_jit_exit_marker(7);
                }
            }
)K";

constexpr const char* lazy_module_prelude = R"K(
            module gen_jit_exit_02;
)K";

bool exercise_jit(k::model::gen::jit& jit) {
    auto probe = jit.lookup_symbol<int (*)()>("probe");
    if (exit_scenario.lookup_before_exit || exit_scenario.lazy_module) {
        if (!probe || probe() != 5) return false;
    }
    if (exit_scenario.exception_rounds > 0) {
        auto churn = jit.lookup_symbol<int (*)(int)>("churn");
        const int rounds = exit_scenario.exception_rounds;
        if (!churn || churn(rounds) != (rounds + 2) / 3) return false;
    }
    for (int i = 0; i < exit_scenario.worker_threads; ++i) {
        if (!probe) return false;
        int result = 0;
        std::thread worker([&] { result = probe(); });
        worker.join();
        if (result != 5) return false;
    }
    return true;
}

struct StaticJitHolder {
    std::unique_ptr<k::model::gen::jit> jit;

    StaticJitHolder() {
        const std::string source = std::string(exit_scenario.static_dtor
                                                   ? eager_module_prelude : lazy_module_prelude) + R"K(
            struct Payload {
                value : int;
                Payload(v : int) : value(v) {}
            }

            make(v : int) : Payload! {
                if (v % 3 == 0) throw FatalError(v);
                return new Payload(v);
            }

            churn(rounds : int) : int {
                caught : int = 0;
                i : int = 0;
                while (i < rounds) {
                    try { make(i); } catch (e : FatalError&) { ++caught; }
                    ++i;
                }
                return caught;
            }

            probe() : int {
                threadlocal count : int = 4;
                ++count;
                return count;
            }
        )K";
        jit = gen_jit(source, false, exit_scenario.optimize);
        if (!jit) return;
        // Lazy mode defers every lookup until the holder is fully constructed.
        if (!exit_scenario.lazy_module && !exercise_jit(*jit)) jit.reset();
    }
};

[[noreturn]] void run_static_jit_child() {
    alarm(120);
#ifdef M_PERTURB
    if (exit_scenario.perturb_heap) ::mallopt(M_PERTURB, 0xA5);
#endif
    static StaticJitHolder holder;
    if (!holder.jit) _exit(2);
    if (exit_scenario.lazy_module && !exercise_jit(*holder.jit)) _exit(3);
    // exit() destroys `holder` and therefore runs jit::~jit() and its deinitialization.
    std::exit(0);
}

} // namespace

extern "C" int __k_test_jit_exit_marker(int value) {
    if (exit_marker_fd >= 0) {
        const unsigned char byte = static_cast<unsigned char>(value);
        ssize_t written;
        do {
            written = ::write(exit_marker_fd, &byte, 1);
        } while (written < 0 && errno == EINTR);
    }
    return 0;
}

namespace {

void check_static_jit_exit(const std::string& expected_markers) {
    int fds[2];
    REQUIRE(::pipe(fds) == 0);

    std::cout.flush();
    std::cerr.flush();
    const pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        ::close(fds[0]);
        exit_marker_fd = fds[1];
        run_static_jit_child();
    }
    ::close(fds[1]);

    int status = 0;
    pid_t waited;
    do {
        waited = ::waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    REQUIRE(waited == child);

    std::string markers;
    unsigned char buffer[16];
    ssize_t count;
    while ((count = ::read(fds[0], buffer, sizeof(buffer))) != 0) {
        if (count < 0) {
            if (errno == EINTR) continue;
            break;
        }
        markers.append(reinterpret_cast<char*>(buffer), static_cast<size_t>(count));
    }
    ::close(fds[0]);

    INFO("child status=" << status);
    if (WIFSIGNALED(status)) INFO("child terminated by signal " << WTERMSIG(status));
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
    CHECK(markers == expected_markers);
}

} // namespace

TEST_CASE("JIT lifecycle: static JIT deinitializes cleanly at process exit",
          "[gen][jit][lifecycle][exit][regression]") {
    exit_scenario.optimize = GENERATE(false, true);
    exit_scenario.lookup_before_exit = GENERATE(false, true);
    exit_scenario.worker_threads = GENERATE(0, 700);
    exit_scenario.exception_rounds = GENERATE(0, 2000);
    exit_scenario.lazy_module = false;
    exit_scenario.static_dtor = true;
    exit_scenario.perturb_heap = false;
    CAPTURE(exit_scenario.optimize, exit_scenario.lookup_before_exit,
            exit_scenario.worker_threads, exit_scenario.exception_rounds);
    check_static_jit_exit(std::string(1, static_cast<char>(exit_marker_value)));
}

TEST_CASE("JIT lifecycle: static JIT first compiled after static registration exits cleanly",
          "[gen][jit][lifecycle][exit][lazy][regression]") {
    exit_scenario.optimize = GENERATE(false, true);
    exit_scenario.lookup_before_exit = true;
    exit_scenario.worker_threads = GENERATE(0, 700);
    exit_scenario.exception_rounds = GENERATE(0, 2000);
    exit_scenario.perturb_heap = GENERATE(false, true);
    exit_scenario.lazy_module = true;
    exit_scenario.static_dtor = false;
    CAPTURE(exit_scenario.optimize, exit_scenario.worker_threads, exit_scenario.exception_rounds,
            exit_scenario.perturb_heap);
    check_static_jit_exit("");
}

TEST_CASE("JIT lifecycle: static JIT with only a static destructor, first used after registration, "
          "exits cleanly",
          "[gen][jit][lifecycle][exit][lazy][dtor][regression]") {
    exit_scenario.optimize = GENERATE(false, true);
    exit_scenario.lookup_before_exit = true;
    exit_scenario.worker_threads = 0;
    exit_scenario.exception_rounds = 0;
    exit_scenario.perturb_heap = true;
    exit_scenario.lazy_module = true;
    exit_scenario.static_dtor = true;
    CAPTURE(exit_scenario.optimize);
    check_static_jit_exit(std::string(1, static_cast<char>(exit_marker_value)));
}
