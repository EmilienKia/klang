/*
 * K Language secure random source tests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#include <catch2/catch_all.hpp>

#include "crypto_test_helpers.hpp"

#include <algorithm>
#include <dlfcn.h>
#include <openssl/async.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/provider.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>
namespace {

constexpr auto prelude = R"K(
    module __crypto_secure_random_test__;
    import k::crypto;
)K";

using FillFn = int (*)(unsigned char *, uint64_t, int);
using BackendFn = int (*)(unsigned char *, size_t, int);
using SetBackendFn = void (*)(BackendFn);
using SetChunkFn = void (*)(size_t);

struct Seams {
    FillFn fill = nullptr;
    SetBackendFn setBackend = nullptr;
    SetChunkFn setChunk = nullptr;
    bool ok() const { return fill && setBackend && setChunk; }
};

Seams loadSeams() {
    Seams s;
    s.fill = reinterpret_cast<FillFn>(dlsym(RTLD_DEFAULT, "__k_secure_random_fill"));
    s.setBackend = reinterpret_cast<SetBackendFn>(dlsym(RTLD_DEFAULT, "__k_secure_random_set_backend"));
    s.setChunk = reinterpret_cast<SetChunkFn>(dlsym(RTLD_DEFAULT, "__k_secure_random_set_chunk"));
    return s;
}

struct Mock {
    static inline std::thread::id lastThread;
    // Provider errors raised per backend call (0 for none).
    static inline int flood = 0;
    static inline int calls = 0;
    static inline std::vector<size_t> sizes;
    static inline std::vector<int> purposes;
    // 1-based call index that fails; -1 fails every call; 0 never fails.
    static inline int failOn = 0;
    static inline bool raise = false;

    static int backend(unsigned char *out, size_t length, int purpose) {
        ++calls;
        sizes.push_back(length);
        purposes.push_back(purpose);
        lastThread = std::this_thread::get_id();
        for (int i = 0; i < flood; ++i) ERR_raise_data(ERR_LIB_USER, 1000 + i, "flood");
        if (failOn == -1 || failOn == calls) {
            std::memset(out, 0x55, length);
            if (raise) ERR_raise_data(ERR_LIB_USER, 77, "mock failure");
            return 0;
        }
        std::memset(out, 0xa5, length);
        return 1;
    }
    static void reset() {
        calls = 0;
        sizes.clear();
        purposes.clear();
        failOn = 0;
        raise = false;
        flood = 0;
        lastThread = std::thread::id();
    }
};

// Installs the mock backend and restores the real one on exit.
struct ScopedMock {
    Seams seams;
    explicit ScopedMock(const Seams &s) : seams(s) {
        Mock::reset();
        seams.setBackend(Mock::backend);
    }
    ~ScopedMock() {
        seams.setBackend(nullptr);
        seams.setChunk(0);
        Mock::reset();
        ERR_clear_error();
    }
};

struct ScopedDefaultContext {
    OSSL_LIB_CTX *previous;
    explicit ScopedDefaultContext(OSSL_LIB_CTX *ctx) : previous(OSSL_LIB_CTX_set0_default(ctx)) {}
    ~ScopedDefaultContext() { if (previous) OSSL_LIB_CTX_set0_default(previous); }
};

struct AsyncArgs {
    FillFn fill;
    unsigned char *out;
    int *status;
};

// Frees a nondefault context after stopping this thread's state in it.
struct CtxDeleter {
    void operator()(OSSL_LIB_CTX *ctx) const {
        OPENSSL_thread_stop_ex(ctx);
        OSSL_LIB_CTX_free(ctx);
    }
};
using CtxPtr = std::unique_ptr<OSSL_LIB_CTX, CtxDeleter>;

int asyncJob(void *p) {
    auto *a = static_cast<AsyncArgs *>(p);
    *a->status = a->fill(a->out, 16, 0);
    return 1;
}

std::vector<unsigned long> seedQueue(int count) {
    ERR_clear_error();
    std::vector<unsigned long> codes;
    for (int i = 0; i < count; ++i) {
        ERR_raise_data(ERR_LIB_USER, 200 + i, "seed");
        codes.push_back(ERR_peek_last_error());
    }
    // OpenSSL's bounded queue can evict older entries while it is seeded.
    const auto oldest = std::find(codes.begin(), codes.end(), ERR_peek_error());
    codes.erase(codes.begin(), oldest);
    return codes;
}

std::vector<unsigned long> drainQueue() {
    std::vector<unsigned long> codes;
    while (unsigned long e = ERR_get_error()) codes.push_back(e);
    return codes;
}

bool allZero(const unsigned char *p, size_t n) {
    for (size_t i = 0; i < n; ++i) if (p[i]) return false;
    return true;
}

} // namespace

TEST_CASE("SecureRandom real backend succeeds with an empty caller error queue",
          "[crypto][secure-random]") {
    auto jit = gen_jit_with_crypto(std::string(prelude) + R"K(
        test() : int {
            sr: k::crypto::SecureRandom;
            try {
                a: unsigned byte[]! = sr.bytesCrypto(64u);
                b: unsigned byte[]! = sr.privateBytesCrypto(64u);
                ok: bool = a.size == 64u && b.size == 64u;
                delete a;
                delete b;
                return ok ? 0 : 1;
            } catch (e: k::crypto::CryptoException&) { return 2; }
        }
    )K");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    seams.setBackend(nullptr);
    unsigned char a[64] = {}, b[64] = {};
    ERR_clear_error();
    CHECK(seams.fill(a, sizeof(a), 0) == 0);
    CHECK(seams.fill(b, sizeof(b), 1) == 0);
    CHECK_FALSE(allZero(a, sizeof(a)));
    CHECK_FALSE(allZero(b, sizeof(b)));
    CHECK(ERR_peek_error() == 0);
    CHECK(test() == 0);
    CHECK(ERR_peek_error() == 0);
}

TEST_CASE("SecureRandom preserves a full caller queue under provider error floods",
          "[crypto][secure-random]") {
    auto jit = gen_jit_with_crypto(std::string(prelude));
    REQUIRE(jit);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    ScopedMock mock(seams);
    Mock::flood = 64;
    Mock::raise = true;
    unsigned char out[8];

    for (bool fail : {false, true}) {
        Mock::calls = 0;
        Mock::failOn = fail ? 1 : 0;
        auto expected = seedQueue(64);
        REQUIRE_FALSE(expected.empty());
        std::memset(out, 3, sizeof(out));
        CHECK(seams.fill(out, sizeof(out), 0) == (fail ? -3 : 0));
        CHECK(Mock::lastThread != std::this_thread::get_id());
        CHECK(drainQueue() == expected);
        CHECK(allZero(out, sizeof(out)) == fail);
    }

    // An empty queue works inline and stays empty after a flood.
    for (bool fail : {false, true}) {
        Mock::calls = 0;
        Mock::failOn = fail ? 1 : 0;
        ERR_clear_error();
        CHECK(seams.fill(out, sizeof(out), 1) == (fail ? -3 : 0));
        CHECK(Mock::lastThread == std::this_thread::get_id());
        CHECK(ERR_peek_error() == 0);
    }
}

TEST_CASE("SecureRandom worker isolation carries the caller default context",
          "[crypto][secure-random][provider]") {
    auto jit = gen_jit_with_crypto(std::string(prelude));
    REQUIRE(jit);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    seams.setBackend(nullptr);
    CtxPtr empty(OSSL_LIB_CTX_new());
    REQUIRE(empty);
    std::unique_ptr<OSSL_PROVIDER, decltype(&OSSL_PROVIDER_unload)> nullProvider(
        OSSL_PROVIDER_load(empty.get(), "null"), OSSL_PROVIDER_unload);
    REQUIRE(nullProvider);
    unsigned char out[16];
    ScopedDefaultContext selected(empty.get());
    REQUIRE(selected.previous);
    auto expected = seedQueue(3);
    std::memset(out, 5, sizeof(out));
    CHECK(seams.fill(out, sizeof(out), 0) == -3);
    CHECK(allZero(out, sizeof(out)));
    CHECK(drainQueue() == expected);
    CHECK(OSSL_LIB_CTX_set0_default(nullptr) == empty.get());
}

TEST_CASE("SecureRandom is safe under concurrent callers with their own queues",
          "[crypto][secure-random]") {
    auto jit = gen_jit_with_crypto(std::string(prelude));
    REQUIRE(jit);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    seams.setBackend(nullptr);
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            unsigned char out[48];
            for (int i = 0; i < 40; ++i) {
                bool seeded = (i + t) % 2 == 0;
                std::vector<unsigned long> expected;
                if (seeded) expected = seedQueue(1 + (i % 16)); else ERR_clear_error();
                std::memset(out, 0, sizeof(out));
                if (seams.fill(out, sizeof(out), i % 2) != 0 || allZero(out, sizeof(out)))
                    ++failures;
                if (drainQueue() != expected) ++failures;
            }
            ERR_remove_thread_state(nullptr);
        });
    }
    for (auto &th : threads) th.join();
    CHECK(failures == 0);
}

TEST_CASE("SecureRandom works in a forked child with a seeded caller queue",
          "[crypto][secure-random]") {
    auto jit = gen_jit_with_crypto(std::string(prelude));
    REQUIRE(jit);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    seams.setBackend(nullptr);
    unsigned char warm[8];
    REQUIRE(seams.fill(warm, sizeof(warm), 0) == 0);
    pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        unsigned char out[32] = {};
        auto expected = seedQueue(5);
        int rc = 0;
        if (seams.fill(out, sizeof(out), 0) != 0 || allZero(out, sizeof(out))) rc |= 1;
        if (drainQueue() != expected) rc |= 2;
        _exit(rc);
    }
    int status = 0;
    REQUIRE(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
}

TEST_CASE("SecureRandom works through the RandomSource interface and helpers",
          "[crypto][secure-random]") {
    auto jit = gen_jit_with_crypto(std::string(prelude) + R"K(
        use(src: k::random::RandomSource+) : int throws(k::random::RandomException) {
            b: unsigned byte[]! = src->bytes(8u);
            ok: bool = b.size == 8u && b[0u] == 0xa5 && b[7u] == 0xa5;
            delete b;
            if (!ok) return 1;
            if (src->nextByte() != 0xa5) return 2;
            if (src->nextUInt32() != 0xa5a5a5a5u) return 3;
            return 0;
        }

        test() : int {
            sr: k::crypto::SecureRandom;
            try {
                r: int = use(sr);
                if (r != 0) return r;
                buf: unsigned byte[8];
                i: unsigned int = 0u;
                while (i < 8u) { buf[i] = 1; ++i; }
                sr.fill(buf, 2u, 4u);
                if (buf[1u] != 1 || buf[2u] != 0xa5 || buf[5u] != 0xa5 || buf[6u] != 1) return 10;
                sr.fill(buf, 8u, 0u);
                bad: int = 0;
                try { sr.fill(buf, 9u, 0u); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
                try { sr.fill(buf, 4u, 5u); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
                try { sr.fillPrivate(buf, 0xffffffffu, 2u); } catch (e: k::random::RandomInvalidInputException&) { ++bad; }
                try { sr.fillCrypto(buf, 9u, 0u); } catch (e: k::crypto::CryptoInvalidInputException&) { ++bad; }
                try { sr.fillPrivateCrypto(buf, 4u, 5u); } catch (e: k::crypto::CryptoInvalidInputException&) { ++bad; }
                if (bad != 5) return 11;
                if (buf[0u] != 1 || buf[1u] != 1 || buf[6u] != 1 || buf[7u] != 1) return 12;
                sr.fillPrivate(buf, 0u, 8u);
                p: unsigned byte[]! = sr.privateBytes(4u);
                if (p.size != 4u || p[3u] != 0xa5) return 13;
                delete p;
                sr.fillCrypto(buf, 0u, 3u);
                c: unsigned byte[]! = sr.bytesCrypto(2u);
                delete c;
                sr.fillPrivateCrypto(buf, 0u, 5u);
                d: unsigned byte[]! = sr.privateBytesCrypto(6u);
                if (d.size != 6u) return 14;
                delete d;
                return 0;
            } catch (e: k::random::RandomException&) { return -1; }
            catch (e2: k::crypto::CryptoException&) { return -2; }
        }
    )K");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    ScopedMock mock(seams);
    CHECK(test() == 0);
    // Empty and invalid ranges never reach the backend.
    CHECK(Mock::sizes == std::vector<size_t>{8, 1, 4, 4, 8, 4, 3, 2, 5, 6});
    CHECK(Mock::purposes == std::vector<int>{0, 0, 0, 0, 1, 1, 0, 0, 1, 1});
}

TEST_CASE("SecureRandom reports backend failures with the matching exception family",
          "[crypto][secure-random]") {
    auto jit = gen_jit_with_crypto(std::string(prelude) + R"K(
        next64(src: k::random::RandomSource+) : unsigned long throws(k::random::RandomException) {
            return src->nextUInt64();
        }

        fresh(buf: unsigned byte[]) {
            i: unsigned int = 0u;
            while (i < buf.size) { buf[i] = 1; ++i; }
        }

        test() : int throws(k::random::RandomException, k::crypto::CryptoException) {
            sr: k::crypto::SecureRandom;
            buf: unsigned byte[8];
            n: int = 0;
            fresh(buf);
            try { sr.fill(buf, 2u, 4u); return 1; }
            catch (e: k::random::RandomOperationException&) {
                if (e.getErrno() != 0) return 2;
            }
            if (buf[1u] != 1 || buf[2u] != 0 || buf[5u] != 0 || buf[6u] != 1) return 3;
            try { b: unsigned byte[]! = sr.bytes(4u); delete b; return 4; }
            catch (e: k::random::RandomOperationException&) { ++n; }
            try { next64(sr); return 5; }
            catch (e: k::random::RandomOperationException&) { ++n; }
            try { sr.fillPrivate(buf, 0u, 8u); return 6; }
            catch (e: k::random::RandomOperationException&) { ++n; }
            try { b: unsigned byte[]! = sr.privateBytes(4u); delete b; return 7; }
            catch (e: k::random::RandomOperationException&) { ++n; }
            try { sr.fillCrypto(buf, 0u, 8u); return 8; }
            catch (e: k::crypto::CryptoOperationException&) { ++n; }
            catch (e2: k::crypto::CryptoException&) { return 9; }
            try { b: unsigned byte[]! = sr.bytesCrypto(4u); delete b; return 10; }
            catch (e: k::crypto::CryptoOperationException&) { ++n; }
            try { sr.fillPrivateCrypto(buf, 0u, 8u); return 11; }
            catch (e: k::crypto::CryptoOperationException&) { ++n; }
            try { b: unsigned byte[]! = sr.privateBytesCrypto(4u); delete b; return 12; }
            catch (e: k::crypto::CryptoOperationException&) { ++n; }
            return n == 8 ? 0 : 13;
        }
    )K");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    ScopedMock mock(seams);
    Mock::failOn = -1;
    CHECK(test() == 0);
}

TEST_CASE("SecureRandom backend validates chunks, clears failed ranges and keeps caller errors",
          "[crypto][secure-random]") {
    auto jit = gen_jit_with_crypto(std::string(prelude));
    REQUIRE(jit);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    ScopedMock mock(seams);
    seams.setChunk(4);
    unsigned char out[10];

    SECTION("chunking covers the whole range exactly") {
        std::memset(out, 0, sizeof(out));
        CHECK(seams.fill(out, 10, 0) == 0);
        CHECK(Mock::sizes == std::vector<size_t>{4, 4, 2});
        for (unsigned char b : out) CHECK(b == 0xa5);
    }
    SECTION("a late chunk failure clears every byte of the range") {
        Mock::failOn = 3;
        std::memset(out, 1, sizeof(out));
        CHECK(seams.fill(out, 10, 1) == -3);
        for (unsigned char b : out) CHECK(b == 0);
        CHECK(Mock::purposes == std::vector<int>{1, 1, 1});
    }
    SECTION("invalid arguments are rejected before any backend call") {
        CHECK(seams.fill(out, 10, 2) == -1);
        CHECK(seams.fill(out, 10, -1) == -1);
        CHECK(seams.fill(nullptr, 10, 0) == -1);
        CHECK(seams.fill(nullptr, 0, 0) == 0);
        CHECK(Mock::calls == 0);
    }
    SECTION("the caller's error queue survives success and failure") {
        for (bool fail : {false, true}) {
            Mock::reset();
            Mock::failOn = fail ? 2 : 0;
            Mock::raise = true;
            ERR_clear_error();
            ERR_raise_data(ERR_LIB_USER, 100, "marked");
            auto first = ERR_peek_error();
            REQUIRE(ERR_set_mark() == 1);
            ERR_raise_data(ERR_LIB_USER, 101, "after mark");
            auto last = ERR_peek_last_error();
            CHECK(seams.fill(out, 10, 0) == (fail ? -3 : 0));
            CHECK(ERR_peek_error() == first);
            CHECK(ERR_peek_last_error() == last);
            CHECK(ERR_pop_to_mark() == 1);
            CHECK(ERR_peek_last_error() == first);
            ERR_clear_error();
        }
    }
}

TEST_CASE("SecureRandom refuses to run inside an active ASYNC job",
          "[crypto][secure-random][async]") {
    auto jit = gen_jit_with_crypto(std::string(prelude));
    REQUIRE(jit);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    ScopedMock mock(seams);
    unsigned char out[16];
    std::memset(out, 7, sizeof(out));
    int status = 99;
    AsyncArgs args{seams.fill, out, &status};
    ASYNC_JOB *job = nullptr;
    int ret = 0;
    std::unique_ptr<ASYNC_WAIT_CTX, decltype(&ASYNC_WAIT_CTX_free)> wait(
        ASYNC_WAIT_CTX_new(), ASYNC_WAIT_CTX_free);
    REQUIRE(wait);
    REQUIRE(ASYNC_start_job(&job, wait.get(), &ret, asyncJob, &args, sizeof(args)) == ASYNC_FINISH);
    CHECK(status == -3);
    CHECK(Mock::calls == 0);
    for (unsigned char b : out) CHECK(b == 0);
    // Outside a job the same call succeeds.
    CHECK(seams.fill(out, sizeof(out), 0) == 0);
    CHECK(Mock::calls == 1);
}

TEST_CASE("SecureRandom fails when the default context has no random provider",
          "[crypto][secure-random][provider]") {
    auto jit = gen_jit_with_crypto(std::string(prelude) + R"K(
        test() : int {
            sr: k::crypto::SecureRandom;
            try {
                b: unsigned byte[]! = sr.bytesCrypto(16u);
                delete b;
                return 1;
            } catch (e: k::crypto::CryptoOperationException&) {
            } catch (e2: k::crypto::CryptoException&) { return 2; }
            try {
                b2: unsigned byte[]! = sr.privateBytes(16u);
                delete b2;
                return 3;
            } catch (e: k::random::RandomOperationException&) {
            } catch (e2: k::random::RandomException&) { return 4; }
            return 0;
        }
    )K");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());

    CtxPtr empty(OSSL_LIB_CTX_new());
    CtxPtr usable(OSSL_LIB_CTX_new());
    REQUIRE(empty);
    REQUIRE(usable);
    std::unique_ptr<OSSL_PROVIDER, decltype(&OSSL_PROVIDER_unload)> nullProvider(
        OSSL_PROVIDER_load(empty.get(), "null"), OSSL_PROVIDER_unload);
    std::unique_ptr<OSSL_PROVIDER, decltype(&OSSL_PROVIDER_unload)> defaultProvider(
        OSSL_PROVIDER_load(usable.get(), "default"), OSSL_PROVIDER_unload);
    REQUIRE(nullProvider);
    REQUIRE(defaultProvider);

    unsigned char out[32];
    {
        ScopedDefaultContext selected(empty.get());
        REQUIRE(selected.previous);
        ERR_clear_error();
        ERR_raise_data(ERR_LIB_USER, 100, "marked");
        auto first = ERR_peek_error();
        REQUIRE(ERR_set_mark() == 1);
        CHECK(test() == 0);
        std::memset(out, 9, sizeof(out));
        CHECK(seams.fill(out, sizeof(out), 0) == -3);
        for (unsigned char b : out) CHECK(b == 0);
        CHECK(ERR_peek_error() == first);
        CHECK(ERR_pop_to_mark() == 1);
        ERR_clear_error();
    }
    {
        ScopedDefaultContext selected(usable.get());
        REQUIRE(selected.previous);
        std::memset(out, 0, sizeof(out));
        CHECK(seams.fill(out, sizeof(out), 0) == 0);
        CHECK(seams.fill(out, sizeof(out), 1) == 0);
    }
}

TEST_CASE("SecureRandom bounded integers are exclusive, unbiased and validated",
          "[crypto][secure-random][distribution]") {
    auto jit = gen_jit_with_crypto(std::string(prelude) + R"K(
        test() : int {
            sr: k::crypto::SecureRandom;
            try {
                if (sr.nextUInt64() != 0xa5a5a5a5a5a5a5a5uL) return 1;
                if (sr.nextUInt32() != 0xa5a5a5a5u) return 2;
                if (sr.nextUInt32(1u) != 0u) return 3;
                if (sr.nextUInt64(1uL) != 0uL) return 4;
                if (sr.nextUInt32(100u) != 85u) return 5;
                if (sr.nextUInt64(1000uL) != 45uL) return 6;
                if (sr.nextUInt32(0xffffffffu) >= 0xffffffffu) return 7;
                if (sr.nextUInt64(0xffffffffffffffffuL) == 0xffffffffffffffffuL) return 8;
                caught: int = 0;
                try { sr.nextUInt32(0u); } catch (e: k::random::RandomInvalidInputException&) { ++caught; }
                try { sr.nextUInt64(0uL); } catch (e: k::random::RandomInvalidInputException&) { ++caught; }
                return caught == 2 ? 0 : 9;
            } catch (e: k::random::RandomException&) { return -1; }
        }
    )K");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    ScopedMock mock(seams);
    CHECK(test() == 0);
    // One backend call per draw; zero bounds are rejected without drawing.
    CHECK(Mock::calls == 8);
}

TEST_CASE("SecureRandom can be borrowed by uniform distributions",
          "[crypto][secure-random][distribution]") {
    auto jit = gen_jit_with_crypto(std::string(prelude) + R"K(
        test() : int {
            sr: k::crypto::SecureRandom;
            try {
                dist: k::random::UniformUInt32(sr, 10u, 19u);
                i: unsigned int = 0u;
                while (i < 64u) {
                    v: unsigned int = dist.next();
                    if (v < 10u || v > 19u) return 1;
                    ++i;
                }
            } catch (e: k::random::RandomException&) { return 2; }
            return 0;
        }

        failing() : int {
            sr: k::crypto::SecureRandom;
            try {
                dist: k::random::UniformUInt32(sr, 10u, 19u);
                dist.next();
                return 1;
            } catch (e: k::random::RandomOperationException&) {
                return 0;
            } catch (e2: k::random::RandomException&) { return 2; }
        }
    )K");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    auto failing = jit->lookup_symbol<int(*)()>("failing");
    REQUIRE(test);
    REQUIRE(failing);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    seams.setBackend(nullptr);
    CHECK(test() == 0);
    ScopedMock mock(seams);
    Mock::failOn = -1;
    CHECK(failing() == 0);
}

TEST_CASE("SymmetricCipher randomNonce shares the secure backend and its error type",
          "[crypto][secure-random][symmetric]") {
    auto jit = gen_jit_with_crypto(std::string(prelude) + R"K(
        test() : int {
            try {
                cipher: k::crypto::SymmetricCipher! = k::crypto::SymmetricCipher::AES128GCM();
                if (!cipher) return 3;
                nonce: unsigned byte[]! = cipher.randomNonce();
                try {
                    if (nonce.size != 12u || nonce[0u] != 0xa5 || nonce[11u] != 0xa5) return 1;
                } finally {
                    delete nonce;
                }
            } catch (e: k::crypto::CryptoException&) { return 2; }
            return 0;
        }

        failing() : int {
            try {
                cipher: k::crypto::SymmetricCipher! = k::crypto::SymmetricCipher::AES128GCM();
                if (!cipher) return 3;
                nonce: unsigned byte[]! = cipher.randomNonce();
                delete nonce;
                return 1;
            } catch (e: k::crypto::CryptoOperationException&) {
                return 0;
            } catch (e2: k::crypto::CryptoException&) { return 2; }
        }
    )K");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    auto failing = jit->lookup_symbol<int(*)()>("failing");
    REQUIRE(test);
    REQUIRE(failing);
    Seams seams = loadSeams();
    REQUIRE(seams.ok());
    ScopedMock mock(seams);
    CHECK(test() == 0);
    CHECK(Mock::sizes == std::vector<size_t>{12});
    CHECK(Mock::purposes == std::vector<int>{0});
    Mock::failOn = -1;
    CHECK(failing() == 0);
}
