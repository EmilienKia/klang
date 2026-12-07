/*
 * K Language compiler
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

#ifndef KLANG_COMMON_INT128_HPP
#define KLANG_COMMON_INT128_HPP

#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

namespace k {

/**
 * 128-bit integers: the representation of K `long long` / `unsigned long long`
 * compile-time constants (K `long long` is 128 bits wide).
 */
__extension__ typedef __int128 int128_t;
__extension__ typedef unsigned __int128 uint128_t;

constexpr uint128_t uint128_max = ~uint128_t{0};
constexpr int128_t int128_max = static_cast<int128_t>(uint128_max >> 1);
constexpr int128_t int128_min = -int128_max - 1;

/** Decimal text of a 128-bit value. */
inline std::string int128_to_string(uint128_t value) {
    if (value == 0) return "0";
    std::string out;
    while (value != 0) {
        out.insert(out.begin(), static_cast<char>('0' + static_cast<int>(value % 10)));
        value /= 10;
    }
    return out;
}

inline std::string int128_to_string(int128_t value) {
    if (value < 0) {
        // Negate in unsigned arithmetic so that the minimum value is handled.
        return "-" + int128_to_string(uint128_t{0} - static_cast<uint128_t>(value));
    }
    return int128_to_string(static_cast<uint128_t>(value));
}

/** std::to_string replacement that also accepts the 128-bit integer types. */
template<typename T>
std::string numeric_to_string(T value) {
    if constexpr (std::is_same_v<T, int128_t> || std::is_same_v<T, uint128_t>) {
        return int128_to_string(value);
    } else {
        return std::to_string(value);
    }
}

/** Exact decimal parse (optional leading '-'); nullopt when malformed or out of range. */
inline std::optional<int128_t> parse_int128(std::string_view text) {
    bool negative = false;
    if (!text.empty() && (text.front() == '-' || text.front() == '+')) {
        negative = text.front() == '-';
        text.remove_prefix(1);
    }
    if (text.empty()) return std::nullopt;
    uint128_t magnitude = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        const auto digit = static_cast<uint128_t>(c - '0');
        if (magnitude > (uint128_max - digit) / 10) return std::nullopt;
        magnitude = magnitude * 10 + digit;
    }
    const uint128_t limit = static_cast<uint128_t>(int128_max) + (negative ? 1 : 0);
    if (magnitude > limit) return std::nullopt;
    return negative ? static_cast<int128_t>(uint128_t{0} - magnitude) : static_cast<int128_t>(magnitude);
}

/** Exact decimal parse of an unsigned value (no sign); nullopt when malformed or out of range. */
inline std::optional<uint128_t> parse_uint128(std::string_view text) {
    if (text.empty()) return std::nullopt;
    uint128_t magnitude = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        const auto digit = static_cast<uint128_t>(c - '0');
        if (magnitude > (uint128_max - digit) / 10) return std::nullopt;
        magnitude = magnitude * 10 + digit;
    }
    return magnitude;
}

} // namespace k

#endif // KLANG_COMMON_INT128_HPP
