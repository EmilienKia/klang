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

#include "lexemes.hpp"

#include "../common/unicode.hpp"

#include <charconv>
#include <cstdint>

namespace k::lex {

namespace {

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/**
 * Decode the raw body of a character or string literal (quotes and prefix
 * already stripped) into Unicode code points, interpreting C-style escape
 * sequences and multi-byte UTF-8. Malformed UTF-8 yields U+FFFD.
 */
void decode_literal_body(std::string_view body, std::vector<char32_t>& out) {
    std::size_t i = 0;
    while (i < body.size()) {
        const char c = body[i];
        if (c == '\\' && i + 1 < body.size()) {
            const char e = body[i + 1];
            switch (e) {
                case 'n':  out.push_back(0x0A); i += 2; break;
                case 'r':  out.push_back(0x0D); i += 2; break;
                case 't':  out.push_back(0x09); i += 2; break;
                case 'a':  out.push_back(0x07); i += 2; break;
                case 'b':  out.push_back(0x08); i += 2; break;
                case 'f':  out.push_back(0x0C); i += 2; break;
                case 'v':  out.push_back(0x0B); i += 2; break;
                case '\\': out.push_back(0x5C); i += 2; break;
                case '\'': out.push_back(0x27); i += 2; break;
                case '"':  out.push_back(0x22); i += 2; break;
                case '?':  out.push_back(0x3F); i += 2; break;
                case '0': case '1': case '2': case '3':
                case '4': case '5': case '6': case '7': {
                    // Octal escape: up to 3 octal digits.
                    i += 1;
                    char32_t value = 0;
                    int count = 0;
                    while (i < body.size() && count < 3
                           && body[i] >= '0' && body[i] <= '7') {
                        value = (value << 3) | static_cast<char32_t>(body[i] - '0');
                        ++i;
                        ++count;
                    }
                    out.push_back(value);
                    break;
                }
                case 'x': {
                    // Hexadecimal escape: one or more hex digits.
                    i += 2;
                    char32_t value = 0;
                    while (i < body.size() && hex_digit(body[i]) >= 0) {
                        value = (value << 4) | static_cast<char32_t>(hex_digit(body[i]));
                        ++i;
                    }
                    out.push_back(value);
                    break;
                }
                case 'u': case 'U': {
                    // Universal character name: 4 (u) or 8 (U) hex digits.
                    const int digits = (e == 'u') ? 4 : 8;
                    i += 2;
                    char32_t value = 0;
                    int count = 0;
                    while (i < body.size() && count < digits && hex_digit(body[i]) >= 0) {
                        value = (value << 4) | static_cast<char32_t>(hex_digit(body[i]));
                        ++i;
                        ++count;
                    }
                    out.push_back(value);
                    break;
                }
                default:
                    // Unknown escape: keep the escaped character verbatim.
                    out.push_back(static_cast<unsigned char>(e));
                    i += 2;
                    break;
            }
        } else if (static_cast<unsigned char>(c) < 0x80) {
            out.push_back(static_cast<unsigned char>(c));
            ++i;
        } else {
            char32_t cp;
            k::unicode::decode_utf8(body, i, cp); // advances i past the sequence
            out.push_back(cp);
        }
    }
}

} // namespace

//
// Integer literal
//
namespace {

const char* integer_error_text(integer_error error) {
    switch (error) {
        case integer_error::malformed: return "malformed integer literal";
        case integer_error::out_of_range: return "integer literal out of range";
        case integer_error::unsupported_size: return "unsupported integer literal size";
        default: return "invalid integer literal";
    }
}

[[noreturn]] void throw_integer_error(const integer& lit, integer_error error) {
    throw integer_literal_error(error,
        std::string(integer_error_text(error)) + " '" + std::string(lit.content) + "'");
}

int digit_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace

integer_conversion integer::convert() const {
    integer_conversion res;
    const unsigned width = static_cast<unsigned>(size);
    if (size != BYTE && size != SHORT && size != INT && size != LONG && size != LONGLONG) {
        res.error = integer_error::unsupported_size;
        return res;
    }

    auto digits = int_content();
    bool explicit_negative = false;
    if (!digits.empty() && (digits.front() == '-' || digits.front() == '+')) {
        explicit_negative = digits.front() == '-';
        digits.remove_prefix(1);
    }
    if (digits.empty()) {
        res.error = integer_error::malformed;
        return res;
    }
    for (char c : digits) {
        const int d = digit_value(c);
        if (d < 0 || d >= static_cast<int>(base)) {
            res.error = integer_error::malformed;
            return res;
        }
    }

    constexpr integer_magnitude max_magnitude = ~integer_magnitude{0};
    integer_magnitude magnitude = 0;
    for (char c : digits) {
        const auto d = static_cast<integer_magnitude>(digit_value(c));
        if (magnitude > (max_magnitude - d) / static_cast<integer_magnitude>(base)) {
            res.error = integer_error::out_of_range;
            return res;
        }
        magnitude = magnitude * static_cast<integer_magnitude>(base) + d;
    }

    const integer_magnitude mask = width == 128 ? max_magnitude
                                                : ((integer_magnitude{1} << width) - 1);
    integer_magnitude limit;
    if (unsigned_num) {
        limit = explicit_negative ? 0 : mask;
    } else {
        const integer_magnitude signed_min = integer_magnitude{1} << (width - 1);
        limit = (explicit_negative || negated) ? signed_min : signed_min - 1;
    }
    if (magnitude > limit) {
        res.error = integer_error::out_of_range;
        return res;
    }

    res.bits = (explicit_negative ? integer_magnitude{0} - magnitude : magnitude) & mask;
    res.negative = !unsigned_num && ((res.bits >> (width - 1)) & 1) != 0;
    return res;
}

k::value_type integer::value()const {
    const auto conv = convert();
    if (!conv) throw_integer_error(*this, conv.error);

    const auto low = static_cast<std::uint64_t>(conv.bits);
    switch (size) {
        case BYTE:
            if (unsigned_num) return static_cast<unsigned char>(low);
            return static_cast<char>(static_cast<std::int8_t>(low));
        case SHORT:
            if (unsigned_num) return static_cast<unsigned short>(low);
            return static_cast<short>(static_cast<std::int16_t>(low));
        case INT:
            if (unsigned_num) return static_cast<unsigned int>(low);
            return static_cast<int>(static_cast<std::int32_t>(low));
        case LONG:
            if (unsigned_num) return static_cast<unsigned long>(low);
            return static_cast<long>(static_cast<std::int64_t>(low));
        default: // LONGLONG: 128 bits, exact
            if (unsigned_num) return static_cast<k::uint128_t>(conv.bits);
            return static_cast<k::int128_t>(conv.bits);
    }
}

unsigned int integer::to_unsigned_int() const {
    const auto conv = convert();
    if (!conv) throw_integer_error(*this, conv.error);
    if (conv.negative && !unsigned_num) throw_integer_error(*this, integer_error::out_of_range);
    if ((conv.bits >> 32) != 0) throw_integer_error(*this, integer_error::out_of_range);
    return static_cast<unsigned int>(conv.bits);
}

//
// Floating point number litteral
//
k::value_type float_num::value() const {
    auto view = float_content();
    if (size == DOUBLE) {
        double res = 0.0;
        std::from_chars(view.data(), view.data() + view.size(), res);
        return res;
    } else {
        float res = 0.0f;
        std::from_chars(view.data(), view.data() + view.size(), res);
        return res;
    }
}

//
// Character literal
//
k::value_type character::value()const {
    return static_cast<unsigned int>(code_point());
}

char32_t character::code_point() const {
    // Strip the surrounding quotes; the prefix (if any) is not part of content.
    std::string_view body = content.substr(1, content.size() - 2);
    std::vector<char32_t> cps;
    decode_literal_body(body, cps);
    return cps.empty() ? char32_t{0} : cps.front();
}

//
// String literal
//
k::value_type string::value()const {
    // TODO Decode unicode escape
    return {std::string(content.substr(1, content.size()-2))};
}

std::vector<char32_t> string::code_points() const {
    std::string_view body = content.substr(1, content.size() - 2);
    std::vector<char32_t> cps;
    decode_literal_body(body, cps);
    return cps;
}

//
// Boolean literal
//
k::value_type boolean::value()const {
    if(content=="true") {
        return {true};
    } else {
        return {false};
    }
}

//
// Null literal
//
k::value_type null::value()const {
    return {nullptr};
}


} // k::lex
