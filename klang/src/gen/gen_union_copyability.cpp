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

#include "resolvers.hpp"
#include "gen_helpers.hpp"
#include "../model/model_union.hpp"
#include "../model/imported.hpp"

#include <optional>
#include <string>

namespace k::model::gen {

std::optional<std::string> check_union_alternative_copyable(
    const std::shared_ptr<type>& alt_type,
    const std::shared_ptr<ns>& root) {
    auto nt = type::remove_const(type::canonical(alt_type));
    if (!nt) return std::nullopt;

    // Primitives, pointers, links, views, references — copyable as values
    if (!std::dynamic_pointer_cast<struct_type>(nt)
        && !std::dynamic_pointer_cast<sized_array_type>(nt)
        && !std::dynamic_pointer_cast<owner_type>(nt)
        && !std::dynamic_pointer_cast<callable_type>(nt)) {
        return std::nullopt; // primitive or simple indirection
    }

    // Owners and owning callables are move-only, not lvalue-copyable
    if (type::is_owner(nt)) {
        return "owner type '" + nt->to_string() + "' is move-only; lvalue copy transfers no ownership";
    }
    if (auto callable = std::dynamic_pointer_cast<callable_type>(nt); callable && callable->is_owner()) {
        return "owning callable '" + nt->to_string() + "' is move-only";
    }

    // Sized arrays: check element type recursively
    if (auto arr = std::dynamic_pointer_cast<sized_array_type>(nt)) {
        return check_union_alternative_copyable(arr->get_subtype(), root);
    }

    auto st_type = std::dynamic_pointer_cast<struct_type>(nt);
    if (!st_type) return std::nullopt;

    auto agg = st_type->get_struct();
    if (!agg) {
        // Union: check all its alternatives recursively
        auto un = st_type->get_union();
        if (!un && root) un = find_union_by_struct_type(root, st_type);
        if (!un) return std::nullopt;
        for (const auto* alt : un->all_alternatives_ptrs()) {
            if (!alt || !alt->resolved_type) continue;
            if (auto issue = check_union_alternative_copyable(alt->resolved_type, root); issue.has_value()) {
                return "union alternative '" + alt->name + "': " + *issue;
            }
        }
        return std::nullopt;
    }

    // Check for deleted copy constructor — check ALL copy constructors, not just the first
    for (const auto& ctor : agg->constructors()) {
        if (ctor && agg->is_copy_constructor(*ctor) && ctor->is_deleted()) {
            return "aggregate '" + agg->get_short_name() + "' has a deleted copy constructor";
        }
    }

    // Classes never copy implicitly — need explicit copy constructor
    if (agg->is_class()) {
        if (!agg->get_copy_constructor() && !is_implicit_root_object(*agg)) {
            return "class '" + agg->get_short_name() + "' has no copy constructor";
        }
        return std::nullopt;
    }

    // Imported aggregates may have hidden owner state not visible at the use site.
    // These are checked at runtime by the union copy, not at compile time.
    if (auto imported = std::dynamic_pointer_cast<imported_aggregate>(agg);
        imported && imported->may_hold_hidden_resources()) {
        return std::nullopt; // defer to runtime check
    }

    // Structs: a struct with resource fields (pointer, owner, link, view) and no
    // copy constructor is NOT copyable — matches the variable initialization
    // check which prioritizes resource fields over trivial copyability.
    bool has_copy_ctor = agg->get_copy_constructor() != nullptr;
    bool has_resource_field = aggregate_type_has_resource_field(nt);

    if (!has_copy_ctor && has_resource_field) {
        return "struct '" + agg->get_short_name() + "' has resource fields but no copy constructor";
    }

    // Recurse into sub-objects (bases and members) for classes/structs without copy ctor
    if (!has_copy_ctor) {
        if (auto found = find_class_without_copy(nt, root)) {
            return "sub-object class '" + found->get_short_name() + "' has no copy constructor";
        }
    }

    return std::nullopt;
}

std::optional<std::string> check_union_copyable(
    const std::shared_ptr<type>& union_type,
    const std::shared_ptr<ns>& root) {
    auto nt = type::remove_const(type::canonical(union_type));
    if (!nt) return std::nullopt;
    auto st_type = std::dynamic_pointer_cast<struct_type>(nt);
    if (!st_type) return std::nullopt;
    auto un = st_type->get_union();
    if (!un && root) un = find_union_by_struct_type(root, st_type);
    if (!un) return std::nullopt;
    for (const auto* alt : un->all_alternatives_ptrs()) {
        if (!alt || !alt->resolved_type) continue;
        // Alternative 0 is the default state and is excluded from the static check
        if (alt->index == 0) continue;
        if (auto issue = check_union_alternative_copyable(alt->resolved_type, root); issue.has_value()) {
            return "alternative '" + alt->name + "': " + *issue;
        }
    }
    return std::nullopt;
}

} // namespace k::model::gen
