/*
 * OS entropy full-read and failure regression tests.
 * Copyright 2026 Emilien Kia
 * Licensed under the Apache License, Version 2.0.
 */
#include <catch2/catch_all.hpp>
#include "random_os.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>

extern "C" {
uint64_t test_uuid_random_u64(int*);
uint64_t test_uuid_get_node_id(int*);
uint16_t test_uuid_get_clock_sequence(int*);
}

namespace {
int calls, opens, closes;
ssize_t short_entropy(void* out, size_t length, unsigned int) {
    if (calls++ == 0) { errno = EINTR; return -1; }
    const auto n = std::min(length, size_t{3});
    std::memset(out, 0x42, n);
    return static_cast<ssize_t>(n);
}
ssize_t unavailable(void*, size_t, unsigned int) { errno = ENOSYS; return -1; }
ssize_t failed(void* out, size_t length, unsigned int) {
    if (calls++ == 0) {
        const auto n = std::min(length, size_t{2});
        std::memset(out, 0x42, n);
        return static_cast<ssize_t>(n);
    }
    errno = EIO;
    return -1;
}
int open_entropy(const char*, int) { ++opens; return 7; }
int open_failed(const char*, int) { ++opens; errno = EACCES; return -1; }
ssize_t read_entropy(int, void* out, size_t length) {
    const auto n = std::min(length, size_t{2});
    std::memset(out, 0x24, n);
    return static_cast<ssize_t>(n);
}
ssize_t read_eof(int, void*, size_t) { return 0; }
int close_entropy(int) { ++closes; return 0; }
}

TEST_CASE("OS entropy retries interrupted and short reads", "[libk][random][native]") {
    calls = opens = closes = 0;
    const k_random_os_ops ops{short_entropy, open_entropy, read_entropy, close_entropy};
    std::array<uint8_t, 9> data{};
    REQUIRE(__k_random_os_fill_with_ops(&ops, data.data(), data.size()) == 0);
    CHECK(std::all_of(data.begin(), data.end(), [](auto b) { return b == 0x42; }));
    CHECK(opens == 0);
}

TEST_CASE("OS entropy uses only the OS fallback and closes it", "[libk][random][native]") {
    calls = opens = closes = 0;
    const k_random_os_ops ops{unavailable, open_entropy, read_entropy, close_entropy};
    std::array<uint8_t, 9> data{};
    REQUIRE(__k_random_os_fill_with_ops(&ops, data.data(), data.size()) == 0);
    CHECK(std::all_of(data.begin(), data.end(), [](auto b) { return b == 0x24; }));
    CHECK(opens == 1);
    CHECK(closes == 1);
}

TEST_CASE("OS entropy clears failed ranges without a weak fallback", "[libk][random][native]") {
    calls = opens = closes = 0;
    std::array<uint8_t, 8> data;
    data.fill(0x91);
    const k_random_os_ops partial{failed, open_entropy, read_entropy, close_entropy};
    CHECK(__k_random_os_fill_with_ops(&partial, data.data() + 1, 6) == EIO);
    CHECK(opens == 0);
    CHECK(data.front() == 0x91);
    CHECK(data.back() == 0x91);
    CHECK(std::all_of(data.begin() + 1, data.end() - 1, [](auto b) { return b == 0; }));
    const k_random_os_ops no_device{unavailable, open_failed, read_entropy, close_entropy};
    data.fill(0x91);
    CHECK(__k_random_os_fill_with_ops(&no_device, data.data(), data.size()) == EACCES);
    CHECK(std::all_of(data.begin(), data.end(), [](auto b) { return b == 0; }));
    const k_random_os_ops eof{unavailable, open_entropy, read_eof, close_entropy};
    CHECK(__k_random_os_fill_with_ops(&eof, data.data(), data.size()) == EIO);
    CHECK(closes == 1);
    const int previous_opens = opens;
    CHECK(__k_random_os_fill_with_ops(&eof, nullptr, 0) == 0);
    CHECK(opens == previous_opens);
    CHECK(__k_random_os_fill_with_ops(&eof, nullptr, 1) == EINVAL);
}

TEST_CASE("UUID entropy failures remain failures and do not seed cached state",
          "[libk][random][uuid][native]") {
    int status = 0;
    CHECK(test_uuid_random_u64(&status) == 0);
    CHECK(status == EIO);
    for (int retry = 0; retry < 2; ++retry) {
        status = 0;
        CHECK(test_uuid_get_node_id(&status) == 0);
        CHECK(status == EIO);
        status = 0;
        CHECK(test_uuid_get_clock_sequence(&status) == 0);
        CHECK(status == EIO);
    }
}
