/*
 * Canonical typed result-storage intrinsic. Never a reflected target call.
 * Copyright 2026 Emilien Kia
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef KLANG_GEN_INVOCATION_HPP
#define KLANG_GEN_INVOCATION_HPP

#include "../model/expressions.hpp"
#include <string_view>

namespace k::model::gen {
enum class invocation_intrinsic { none, invalid, result, result_on };
bool is_canonical_invocation_intrinsic(const function& fn, std::string_view name);
invocation_intrinsic get_invocation_intrinsic(const function& fn);
bool has_invocation_intrinsic_contract(const function& fn);
}
#endif
