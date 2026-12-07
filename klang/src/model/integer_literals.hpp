/*
 * Shared diagnostics and typed conversions for integer literals.
 *
 * Every consumer of an integer literal (constant evaluation, LLVM constants, enum values,
 * array sizes, KDI export) goes through lex::integer::convert(); these helpers turn a failed
 * conversion into a located compiler_error and never substitute a fallback value.
 */
#ifndef KLANG_MODEL_INTEGER_LITERALS_HPP
#define KLANG_MODEL_INTEGER_LITERALS_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "../common/logger.hpp"
#include "../errors.hpp"
#include "../lex/lexemes.hpp"

namespace k::model {

/** Klang type name of an integer literal, e.g. "unsigned int" or "byte". */
inline std::string integer_literal_type_name(const lex::integer& lit) {
    const char* name = "big integer";
    switch (lit.size) {
        case lex::BYTE: name = "byte"; break;
        case lex::SHORT: name = "short"; break;
        case lex::INT: name = "int"; break;
        case lex::LONG: name = "long"; break;
        case lex::LONGLONG: name = "long long"; break;
        default: break;
    }
    return lit.unsigned_num ? std::string("unsigned ") + name : std::string(name);
}

/** Builds the located diagnostic describing a failed literal conversion. */
inline k::log::compiler_error make_integer_literal_error(const lex::integer& lit,
                                                         lex::integer_error error,
                                                         const std::string& target = {}) {
    using k::diag::model_diag;
    unsigned int code = static_cast<unsigned int>(model_diag::ERR_INTEGER_LITERAL_OUT_OF_RANGE);
    std::string message;
    std::vector<std::string> args;
    const std::string text{lit.content};

    switch (error) {
        case lex::integer_error::malformed:
            code = static_cast<unsigned int>(model_diag::ERR_INTEGER_LITERAL_MALFORMED);
            message = "Malformed integer literal '{}'";
            args = {text};
            break;
        case lex::integer_error::unsupported_size:
            code = static_cast<unsigned int>(model_diag::ERR_INTEGER_LITERAL_UNSUPPORTED);
            message = "Integer literal '{}' has a size that is not supported";
            args = {text};
            break;
        default:
            if (target.empty()) {
                message = "Integer literal '{}' is out of range for type '{}'";
                args = {text, integer_literal_type_name(lit)};
            } else {
                message = "Integer literal '{}' of type '{}' is out of range for {}";
                args = {text, integer_literal_type_name(lit), target};
            }
            break;
    }
    auto diag = k::log::diagnostic::make_error(code, message, args);
    diag.at(lit);
    return k::log::compiler_error(std::move(diag));
}

/** Validates a literal and returns its conversion; throws a located compiler_error on failure. */
inline lex::integer_conversion checked_integer_literal(const lex::integer& lit) {
    auto conv = lit.convert();
    if (!conv) throw make_integer_literal_error(lit, conv.error);
    return conv;
}

/** Exact value of a validated literal for constant evaluation (128 bits for `long long`). */
inline k::value_type integer_literal_constant(const lex::integer& lit) {
    checked_integer_literal(lit);
    return lit.value();
}

/** Signed 64-bit value of a literal (enum entries, KDI); rejects values outside the `long` range. */
inline std::int64_t integer_literal_to_i64(const lex::integer& lit) {
    const auto conv = checked_integer_literal(lit);
    const auto width = static_cast<unsigned>(lit.size);
    // Exact value on 128 bits: sign-extend signed literals, zero-extend unsigned ones.
    k::int128_t value = static_cast<k::int128_t>(conv.bits);
    if (conv.negative && width < 128) value = static_cast<k::int128_t>(conv.bits | ~((lex::integer_magnitude{1} << width) - 1));
    const bool above_i128 = lit.unsigned_num && width == 128 && (conv.bits >> 127) != 0;
    if (above_i128 || value < static_cast<k::int128_t>(INT64_MIN) || value > static_cast<k::int128_t>(INT64_MAX)) {
        throw make_integer_literal_error(lit, lex::integer_error::out_of_range, "type 'long'");
    }
    return static_cast<std::int64_t>(value);
}

/** Array size of a literal; rejects negative values and values above 2^32-1. */
inline unsigned int integer_literal_array_size(const lex::integer& lit) {
    const auto conv = checked_integer_literal(lit);
    if ((conv.negative && !lit.unsigned_num) || (conv.bits >> 32) != 0) {
        throw make_integer_literal_error(lit, lex::integer_error::out_of_range, "an array size");
    }
    return lit.to_unsigned_int();
}

} // namespace k::model

#endif // KLANG_MODEL_INTEGER_LITERALS_HPP
