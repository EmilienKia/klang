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

#ifndef KLANG_MODEL_CONSTANT_APINT_HPP
#define KLANG_MODEL_CONSTANT_APINT_HPP

#include "constant_value.hpp"

#include <llvm/ADT/APInt.h>

#include <optional>

namespace k::model {

/** An exact integer constant as an llvm::APInt, with the signedness of its source type. */
struct constant_apint {
    /** Exactly 128 bits wide: sign-extended (signed source) or zero-extended (unsigned source). */
    llvm::APInt value;
    bool is_signed;

    /**
     * Re-expresses the value on `width` bits (truncating or extending according to the
     * source signedness), e.g. to compare it to a switch selector of that width.
     */
    llvm::APInt resized(unsigned width) const {
        if (width == value.getBitWidth()) return value;
        if (width < value.getBitWidth()) return value.trunc(width);
        return is_signed ? value.sext(width) : value.zext(width);
    }

    /** True when the mathematical value is representable on `width` bits with the given signedness. */
    bool fits_in(unsigned width, bool target_signed) const {
        if (is_signed && value.isNegative()) {
            return target_signed && value.getSignificantBits() <= width;
        }
        const unsigned active = value.getActiveBits();
        return target_signed ? active < width : active <= width;
    }
};

/**
 * Exact 128-bit APInt of an integer, bool or enum constant (including K `long long`
 * constants), or nullopt for any other constant. Never loses high bits.
 */
inline std::optional<constant_apint> to_apint(const constant_value& value) {
    auto bits = value.integer_bits();
    if (!bits) return std::nullopt;
    const uint64_t words[2] = {static_cast<uint64_t>(bits->bits), static_cast<uint64_t>(bits->bits >> 64)};
    return constant_apint{llvm::APInt(128, llvm::ArrayRef<uint64_t>(words, 2)), bits->is_signed};
}

} // namespace k::model

#endif // KLANG_MODEL_CONSTANT_APINT_HPP
