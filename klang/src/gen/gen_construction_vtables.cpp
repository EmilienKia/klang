/*
 * K Language compiler
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 */

#include "generators.hpp"
#include "gen_helpers.hpp"

#include "../model/context.hpp"
#include "../model/mangler.hpp"

#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>

#include <algorithm>
#include <functional>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace k::model::gen {
namespace {

constexpr const char* construction_context_type_name = "__k.construction_vtable_set";

llvm::StructType* get_construction_context_type(context& ctx) {
    auto& llvm_ctx = ctx.llvm_context();
    if (auto* existing = llvm::StructType::getTypeByName(llvm_ctx, construction_context_type_name)) {
        return existing;
    }
    auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
    auto* count_ty = llvm::Type::getInt64Ty(llvm_ctx);
    return llvm::StructType::create(llvm_ctx,
                                    {ptr_ty, ptr_ty, ptr_ty, ptr_ty,
                                     count_ty, count_ty, count_ty},
                                    construction_context_type_name);
}

std::string hex_encode(const std::string& value) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(value.size() * 2);
    for (unsigned char c : value) {
        result.push_back(digits[c >> 4]);
        result.push_back(digits[c & 0xf]);
    }
    return result;
}

std::string construction_context_symbol(const construction_vtable_context& ctx) {
    return mangler::mangle_vtable(ctx.containing->get_name()) + "_KCTX_"
         + hex_encode(ctx.path);
}

std::string construction_child_key(const std::string& parent, size_t index,
                                   const std::shared_ptr<aggregate>& base) {
    return parent + "/b" + std::to_string(index) + ":"
         + mangler::mangle_vtable(base->get_name());
}

std::string construction_virtual_key(const std::shared_ptr<aggregate>& base) {
    return "virtual:" + mangler::mangle_vtable(base->get_name());
}

bool has_construction_identity(const aggregate& agg) {
    // Lexical names alone are not stable ABI identities: synthetic aggregates
    // can have a short name before their qualified/mangled name is assigned.
    return !agg.get_fq_name().empty() || !agg.get_mangled_name().empty();
}

bool same_construction_aggregate(const std::shared_ptr<aggregate>& a,
                                 const std::shared_ptr<aggregate>& b) {
    if (!a || !b) return false;
    if (a == b) return true;
    if (a->get_struct_type() && a->get_struct_type() == b->get_struct_type()) return true;
    if (!a->get_fq_name().empty() && a->get_fq_name() == b->get_fq_name()) return true;
    return !a->get_mangled_name().empty() && a->get_mangled_name() == b->get_mangled_name();
}

std::string sanitise_construction_name(std::string value) {
    if (value.rfind("::", 0) == 0) value.erase(0, 2);
    std::string::size_type pos = 0;
    while ((pos = value.find("::", pos)) != std::string::npos) {
        value.replace(pos, 2, "_");
        ++pos;
    }
    return value;
}

/**
 * Find the synthetic field for a base edge in either a local or imported
 * layout. Local layouts use the short name for virtual edges, while KDI
 * layouts commonly retain the sanitised qualified name. For embedded base
 * fields, the LLVM field type provides an additional identity check.
 */
std::optional<struct_type::field> find_construction_field(
    const std::shared_ptr<aggregate>& containing,
    const std::shared_ptr<aggregate>& target,
    const std::string& prefix, const std::string& raw_name,
    bool pointer_field) {
    if (!containing || !target) return std::nullopt;
    auto st = containing->get_struct_type();
    if (!st) return std::nullopt;

    std::vector<std::string> names;
    auto add_name = [&](const std::string& name) {
        if (name.empty()) return;
        const auto sanitised = sanitise_construction_name(name);
        if (std::find(names.begin(), names.end(), sanitised) == names.end())
            names.push_back(sanitised);
    };
    add_name(target->get_short_name());
    add_name(raw_name);
    add_name(target->get_name().to_string());
    add_name(target->get_fq_name());
    for (const auto& name : names) {
        if (auto field = st->get_member(prefix + name + "__")) return field;
    }

    if (pointer_field || !target->get_struct_type()) return std::nullopt;
    auto* llvm_type = llvm::dyn_cast_or_null<llvm::StructType>(st->get_llvm_type());
    auto* target_type = target->get_struct_type()->get_llvm_type();
    if (!llvm_type || !target_type || llvm_type->isOpaque()) return std::nullopt;
    const struct_type::field* match = nullptr;
    for (auto it = st->fields_begin(); it != st->fields_end(); ++it) {
        if (it->name.rfind(prefix, 0) != 0
            || it->index >= llvm_type->getNumElements()
            || llvm_type->getElementType(it->index) != target_type) continue;
        if (match) return std::nullopt; // ambiguous without a qualified name
        match = &*it;
    }
    return match ? std::optional<struct_type::field>(*match) : std::nullopt;
}

/**
 * Collect receivers in a deterministic depth-first order. The same order is
 * used by context generation and by C2 vptr installation, so the secondary
 * array indices remain stable without storing LLVM values in the model.
 */
void collect_receivers_dfs(aggregate& current,
                           std::vector<construction_subobject_step>& path,
                           std::unordered_set<const aggregate*>& visited_virtual,
                           std::vector<construction_receiver_info>& result) {
    for (auto& bs : current.get_bases()) {
        if (!bs.base) continue;

        auto containing = current.shared_as<aggregate>();
        auto target = bs.base;
        construction_subobject_step step{containing, target, {}, false};
        bool include = true;

        if (bs.is_virtual) {
            auto field = find_construction_field(current.shared_as<aggregate>(), target,
                                                 "__vbptr_", bs.raw_name, true);
            step.field_name = field ? field->name
                                    : "__vbptr_" + target->get_short_name() + "__";
            step.load_pointer = true;
            if (!visited_virtual.insert(target.get()).second) {
                include = false;
            }
        } else {
            auto field = find_construction_field(current.shared_as<aggregate>(), target,
                                                 "__base_", bs.raw_name, false);
            step.field_name = field ? field->name
                                    : "__base_" + bs.sanitised_name() + "__";
        }

        path.push_back(step);
        if (include) {
            result.push_back({target, path});
            collect_receivers_dfs(*target, path, visited_virtual, result);
        }
        path.pop_back();
    }
}

/** Materialise the LLVM declarations needed to describe an imported vtable. */
bool ensure_imported_vtable_llvm(const std::shared_ptr<aggregate>& agg,
                                 const std::shared_ptr<context>& ctx) {
    if (!agg || !ctx) return false;
    auto vt = agg->get_vtable();
    if (!vt) return false;

    if (!vt->llvm_type) {
        auto& llvm_ctx = ctx->llvm_context();
        auto* ptr_ty = llvm::PointerType::get(llvm_ctx, 0);
        std::vector<llvm::Type*> fields;
        fields.reserve(vt->entries.size() + 1);
        fields.push_back(ptr_ty);
        for (size_t i = 0; i < vt->entries.size(); ++i) fields.push_back(ptr_ty);
        vt->llvm_type = llvm::StructType::get(llvm_ctx, fields);
    }

    if (agg->is_imported()) {
        if (!vt->llvm_global && !vt->vtable_symbol.empty()) {
            auto* existing = ctx->module().getNamedGlobal(vt->vtable_symbol);
            if (!existing) {
                existing = new llvm::GlobalVariable(ctx->module(), vt->llvm_type,
                    true, llvm::GlobalValue::ExternalLinkage, nullptr, vt->vtable_symbol);
            }
            vt->llvm_global = existing;
        }
        if (!vt->llvm_rtti_global && !vt->rtti_symbol.empty()) {
            auto* existing = ctx->module().getNamedGlobal(vt->rtti_symbol);
            if (!existing) {
                auto* rtti_type = is_annotation_aggregate(agg)
                    ? annotation_rtti_value_type(ctx->llvm_context())
                    : aggregate_rtti_value_type(ctx->llvm_context());
                existing = new llvm::GlobalVariable(ctx->module(), rtti_type,
                    true, llvm::GlobalValue::ExternalLinkage, nullptr, vt->rtti_symbol);
            }
            vt->llvm_rtti_global = existing;
        }
    }
    return vt->llvm_type != nullptr;
}

class construction_context_declaration {
public:
    explicit construction_context_declaration(std::shared_ptr<context> ctx)
        : _ctx(std::move(ctx)) {}

    void build_root(klass& containing) {
        if (!has_construction_identity(containing) || !needs_base_object_variants(containing)) return;
        auto containing_ptr = containing.shared_as<aggregate>();
        for (const auto& existing : _ctx->construction_context_roots()) {
            if (existing && existing->path == "self"
                && same_construction_aggregate(existing->containing, containing_ptr)) return;
        }
        auto root = build(containing_ptr, containing_ptr, "self", {}, true);
        if (root) _ctx->add_construction_context_root(root);
    }

    void allocate_and_initialize() {
        allocate_globals();
        initialize_globals();
    }

private:
    std::shared_ptr<context> _ctx;
    std::vector<std::shared_ptr<construction_vtable_context>> _all;
    std::unordered_map<std::string, std::shared_ptr<construction_vtable_context>> _memo;

    std::vector<construction_subobject_step>
    virtual_physical_path(const std::shared_ptr<aggregate>& containing,
                          const std::shared_ptr<aggregate>& vbase,
                          bool& valid) {
        valid = false;
        auto field = find_construction_field(containing, vbase, "__vbase_", "", false);
        if (!field) return {};
        valid = true;
        return {{containing, vbase, field->name, false}};
    }

    std::shared_ptr<construction_vtable_context> build(
        const std::shared_ptr<aggregate>& containing,
        const std::shared_ptr<aggregate>& base,
        const std::string& key,
        std::vector<construction_subobject_step> physical_path,
        bool physical_path_valid) {
        if (!base || !containing || !has_construction_identity(*base)
            || !has_construction_identity(*containing)
            || !needs_base_object_variants(*base)) return nullptr;

        const std::string memo_key = mangler::mangle_vtable(containing->get_name())
                                   + "|" + key;
        if (auto it = _memo.find(memo_key); it != _memo.end()) return it->second;

        auto result = std::make_shared<construction_vtable_context>();
        result->containing = containing;
        result->base = base;
        result->path = key;
        result->physical_path = std::move(physical_path);
        result->physical_path_valid = physical_path_valid;
        _memo.emplace(memo_key, result);
        _all.push_back(result);

        result->receivers = collect_construction_receivers(*base);

        const auto& bases = base->get_bases();
        result->direct_children.resize(bases.size());
        for (size_t i = 0; i < bases.size(); ++i) {
            auto& bs = bases[i];
            if (!bs.base) continue;
            if (!needs_base_object_variants(*bs.base)) continue;

            if (bs.is_virtual) {
                bool valid = false;
                auto child_path = virtual_physical_path(containing, bs.base, valid);
                result->direct_children[i] = build(
                    containing, bs.base, construction_virtual_key(bs.base),
                    std::move(child_path), valid);
            } else {
                auto child_path = result->physical_path;
                bool valid = result->physical_path_valid;
                if (valid) {
                    auto field = find_construction_field(base, bs.base, "__base_",
                                                         bs.raw_name, false);
                    child_path.push_back({base, bs.base,
                        field ? field->name : "__base_" + bs.sanitised_name() + "__",
                        false});
                }
                result->direct_children[i] = build(
                    containing, bs.base,
                    construction_child_key(key, i, bs.base),
                    std::move(child_path), valid);
            }
        }

        const auto vbases = base->get_all_virtual_base_structs();
        result->virtual_children.resize(vbases.size());
        for (size_t i = 0; i < vbases.size(); ++i) {
            auto& vbase = vbases[i];
            if (!vbase || !needs_base_object_variants(*vbase)) continue;
            bool valid = false;
            auto child_path = virtual_physical_path(containing, vbase, valid);
            result->virtual_children[i] = build(
                containing, vbase, construction_virtual_key(vbase),
                std::move(child_path), valid);
        }
        return result;
    }

    llvm::GlobalVariable* make_table_global(llvm::StructType* type,
                                             const std::string& name) {
        if (!type) return nullptr;
        return new llvm::GlobalVariable(_ctx->module(), type, true,
            llvm::GlobalValue::PrivateLinkage,
            llvm::ConstantAggregateZero::get(type), name);
    }

    void allocate_globals() {
        auto* context_type = get_construction_context_type(*_ctx);
        for (auto& ctx : _all) {
            const std::string symbol = construction_context_symbol(*ctx);
            ctx->llvm_global = new llvm::GlobalVariable(_ctx->module(), context_type,
                true, llvm::GlobalValue::PrivateLinkage, nullptr, symbol + ".context");

            ensure_imported_vtable_llvm(ctx->base, _ctx);
            auto base_vt = ctx->base->get_vtable();
            if (base_vt && base_vt->llvm_type) {
                ctx->primary = std::make_shared<vtable_layout>();
                ctx->primary->llvm_type = base_vt->llvm_type;
                ctx->primary->llvm_rtti_global = base_vt->llvm_rtti_global;
                ctx->primary->vtable_symbol = base_vt->vtable_symbol;
                ctx->llvm_primary = make_table_global(base_vt->llvm_type,
                    symbol + ".primary");
                ctx->primary->llvm_global = ctx->llvm_primary;
            }

            ctx->secondary_tables.resize(ctx->receivers.size());
            for (size_t i = 0; i < ctx->receivers.size(); ++i) {
                ensure_imported_vtable_llvm(ctx->receivers[i].receiver, _ctx);
                auto receiver_vt = ctx->receivers[i].receiver->get_vtable();
                if (!receiver_vt || !receiver_vt->llvm_type) continue;
                auto layout = std::make_shared<vtable_layout>();
                layout->llvm_type = receiver_vt->llvm_type;
                layout->llvm_rtti_global = base_vt ? base_vt->llvm_rtti_global : nullptr;
                layout->vtable_symbol = receiver_vt->vtable_symbol;
                ctx->secondary_tables[i] = layout;
                auto* global = make_table_global(receiver_vt->llvm_type,
                    symbol + ".secondary." + std::to_string(i));
                layout->llvm_global = global;
            }
        }
    }

    llvm::GlobalVariable* make_ptr_array(llvm::ArrayRef<llvm::Constant*> values,
                                         const std::string& name) {
        if (values.empty()) return nullptr;
        auto* ptr_ty = llvm::PointerType::get(_ctx->llvm_context(), 0);
        auto* array_ty = llvm::ArrayType::get(ptr_ty, values.size());
        auto* array = llvm::ConstantArray::get(array_ty, values);
        return new llvm::GlobalVariable(_ctx->module(), array_ty, true,
            llvm::GlobalValue::PrivateLinkage, array, name);
    }

    void initialize_globals() {
        auto* context_type = get_construction_context_type(*_ctx);
        auto* ptr_ty = llvm::PointerType::get(_ctx->llvm_context(), 0);
        auto* null_ptr = llvm::ConstantPointerNull::get(
            llvm::cast<llvm::PointerType>(ptr_ty));

        for (auto& ctx : _all) {
            const std::string symbol = construction_context_symbol(*ctx);
            llvm::Constant* primary = ctx->llvm_primary
                ? static_cast<llvm::Constant*>(ctx->llvm_primary) : null_ptr;

            std::vector<llvm::Constant*> secondary;
            secondary.reserve(ctx->secondary_tables.size());
            for (auto& table : ctx->secondary_tables) {
                secondary.push_back(table && table->llvm_global
                    ? static_cast<llvm::Constant*>(table->llvm_global) : null_ptr);
            }
            ctx->llvm_secondary_array = make_ptr_array(secondary,
                symbol + ".secondary-array");

            std::vector<llvm::Constant*> direct;
            direct.reserve(ctx->direct_children.size());
            for (auto& child : ctx->direct_children) {
                direct.push_back(child && child->llvm_global
                    ? static_cast<llvm::Constant*>(child->llvm_global) : null_ptr);
            }
            ctx->llvm_direct_children_array = make_ptr_array(direct,
                symbol + ".direct-children");

            std::vector<llvm::Constant*> virtual_children;
            virtual_children.reserve(ctx->virtual_children.size());
            for (auto& child : ctx->virtual_children) {
                virtual_children.push_back(child && child->llvm_global
                    ? static_cast<llvm::Constant*>(child->llvm_global) : null_ptr);
            }
            ctx->llvm_virtual_children_array = make_ptr_array(virtual_children,
                symbol + ".virtual-children");

            llvm::Constant* secondary_ptr = ctx->llvm_secondary_array
                ? static_cast<llvm::Constant*>(ctx->llvm_secondary_array) : null_ptr;
            llvm::Constant* direct_ptr = ctx->llvm_direct_children_array
                ? static_cast<llvm::Constant*>(ctx->llvm_direct_children_array) : null_ptr;
            llvm::Constant* virtual_ptr = ctx->llvm_virtual_children_array
                ? static_cast<llvm::Constant*>(ctx->llvm_virtual_children_array) : null_ptr;
            auto* count_ty = llvm::Type::getInt64Ty(_ctx->llvm_context());
            auto count = [&](size_t value) -> llvm::Constant* {
                return llvm::ConstantInt::get(count_ty, value);
            };
            ctx->llvm_global->setInitializer(llvm::ConstantStruct::get(context_type,
                {primary, secondary_ptr, direct_ptr, virtual_ptr,
                 count(secondary.size()), count(direct.size()), count(virtual_children.size())}));
        }
    }
};

void collect_local_klasses(const std::shared_ptr<element>& element,
                           std::vector<std::shared_ptr<klass>>& result) {
    if (!element) return;
    if (auto klass = std::dynamic_pointer_cast<k::model::klass>(element)) {
        result.push_back(klass);
    }
    if (auto agg = std::dynamic_pointer_cast<aggregate>(element)) {
        for (auto& child : agg->get_children()) collect_local_klasses(child, result);
    }
    if (auto namespace_node = std::dynamic_pointer_cast<k::model::ns>(element)) {
        for (auto& child : namespace_node->get_children()) collect_local_klasses(child, result);
    }
}

llvm::Value* load_context_entry(llvm::IRBuilder<>& builder, context& ctx,
                                llvm::Value* context_value, unsigned field,
                                size_t index, const llvm::Twine& name) {
    if (!context_value) return nullptr;
    auto* function = builder.GetInsertBlock() ? builder.GetInsertBlock()->getParent() : nullptr;
    if (!function) return nullptr;

    auto* ptr_ty = llvm::PointerType::get(ctx.llvm_context(), 0);
    auto* count_ty = llvm::Type::getInt64Ty(ctx.llvm_context());
    auto* context_type = get_construction_context_type(ctx);
    auto* null_ptr = llvm::ConstantPointerNull::get(
        llvm::cast<llvm::PointerType>(ptr_ty));

    // A C2 call may carry a null context, and a caller may provide a partial
    // context produced for an older provider. Never GEP through either one.
    auto* entry_bb = builder.GetInsertBlock();
    auto* check_bb = llvm::BasicBlock::Create(ctx.llvm_context(), name + ".check", function);
    auto* load_bb = llvm::BasicBlock::Create(ctx.llvm_context(), name + ".load", function);
    auto* done_bb = llvm::BasicBlock::Create(ctx.llvm_context(), name + ".done", function);
    builder.CreateCondBr(builder.CreateICmpEQ(context_value, null_ptr,
                                               name + ".context-is-null"),
                         done_bb, check_bb);

    builder.SetInsertPoint(check_bb);
    auto* array_address = builder.CreateStructGEP(context_type, context_value,
                                                  field, name + ".array-address");
    auto* array = builder.CreateLoad(ptr_ty, array_address, name + ".array");
    // Fields 1, 2 and 3 have their counts in fields 4, 5 and 6 respectively.
    auto* count_address = builder.CreateStructGEP(context_type, context_value,
                                                  field + 3, name + ".count-address");
    auto* count = builder.CreateLoad(count_ty, count_address, name + ".count");
    auto* array_is_null = builder.CreateICmpEQ(array, null_ptr, name + ".array-is-null");
    auto* index_is_large = builder.CreateICmpUGE(builder.getInt64(index), count,
                                                  name + ".index-is-large");
    auto* invalid = builder.CreateOr(array_is_null, index_is_large,
                                     name + ".invalid");
    builder.CreateCondBr(invalid, done_bb, load_bb);

    builder.SetInsertPoint(load_bb);
    auto* element_address = builder.CreateGEP(ptr_ty, array,
        {builder.getInt64(index)}, name + ".element-address");
    auto* element = builder.CreateLoad(ptr_ty, element_address, name);
    builder.CreateBr(done_bb);

    builder.SetInsertPoint(done_bb);
    auto* result = builder.CreatePHI(ptr_ty, 3, name);
    result->addIncoming(null_ptr, entry_bb);
    result->addIncoming(null_ptr, check_bb);
    result->addIncoming(element, load_bb);
    return result;
}

llvm::Value* emit_receiver_address(llvm::IRBuilder<>& builder, context& ctx,
                                   llvm::Value* this_ptr,
                                   const construction_receiver_info& receiver) {
    auto* ptr_ty = llvm::PointerType::get(ctx.llvm_context(), 0);
    llvm::Value* current = this_ptr;
    for (const auto& step : receiver.live_path) {
        if (!step.containing || !step.target || step.field_name.empty()) return nullptr;
        auto st = step.containing->get_struct_type();
        if (!st) return nullptr;
        auto* llvm_type = st->get_llvm_type();
        auto field = st->get_member(step.field_name);
        if (!llvm_type || !field) return nullptr;
        current = builder.CreateStructGEP(llvm_type, current, field->index,
                                          "construction_receiver_step");
        if (step.load_pointer) {
            current = builder.CreateLoad(ptr_ty, current, "construction_receiver_vbptr");
        }
    }
    return current;
}

} // namespace

std::optional<struct_type::field> find_construction_field_for_codegen(
    const std::shared_ptr<aggregate>& containing,
    const std::shared_ptr<aggregate>& target,
    const std::string& prefix, const std::string& raw_name,
    bool pointer_field) {
    return find_construction_field(containing, target, prefix, raw_name, pointer_field);
}

std::string construction_context_thunk_prefix(const construction_vtable_context& context) {
    return mangler::mangle_vtable(context.containing->get_name()) + "_KCTX_"
         + hex_encode(context.path);
}

std::vector<construction_receiver_info> collect_construction_receivers(aggregate& agg) {
    auto agg_ptr = agg.shared_as<aggregate>();
    auto kl = std::dynamic_pointer_cast<klass>(agg_ptr);
    if (kl && kl->construction_receivers_ready()) {
        return kl->get_construction_receivers();
    }
    std::vector<construction_receiver_info> result;
    std::vector<construction_subobject_step> path;
    std::unordered_set<const aggregate*> visited_virtual;
    collect_receivers_dfs(agg, path, visited_virtual, result);
    if (kl) kl->set_construction_receivers(result);
    return result;
}

void declaration_generator::declare_construction_contexts() {
    construction_context_declaration declaration(_context);
    std::vector<std::shared_ptr<klass>> classes;
    collect_local_klasses(_unit.get_root_namespace(), classes);
    // Locally synthesised specializations of imported hosts can be registered
    // only in the unit's imported-aggregate map, not in the root namespace.
    for (const auto& [fq, agg] : _unit.get_imported_aggregates()) {
        if (agg) collect_local_klasses(agg, classes);
    }
    for (auto& klass : classes) declaration.build_root(*klass);
    declaration.allocate_and_initialize();
}

llvm::Value* implementation_generator::current_construction_context() {
    if (!_current_function) return nullptr;

    if (current_variant() == ctor_variant_mode::base_object) {
        // Only C2 has the trailing context argument. D2 keeps its ordinary
        // prototype, so its last argument is `this`, not a context pointer.
        if (!_current_function->shared_as<constructor>()) return nullptr;
        auto* fn = _context->lookup_base_object_function(_current_function);
        if (!fn || fn->arg_size() < 2) return nullptr;
        return fn->getArg(fn->arg_size() - 1);
    }

    auto ctor = _current_function->shared_as<constructor>();
    auto dtor = _current_function->shared_as<destructor>();
    std::shared_ptr<aggregate> owner;
    if (ctor) owner = ctor->get_owner();
    else if (dtor) owner = dtor->get_owner();
    else owner = _current_function->get_owner();
    if (!owner) return nullptr;

    for (const auto& root : _context->construction_context_roots()) {
        if (root && root->path == "self" && same_construction_aggregate(root->containing, owner)
            && root->llvm_global) {
            return root->llvm_global;
        }
    }
    return nullptr;
}

llvm::Value* implementation_generator::construction_child_context(
    llvm::Value* context_value, bool virtual_base, size_t index) {
    return load_context_entry(*_builder, *_context, context_value,
                              virtual_base ? 3 : 2, index,
                              virtual_base ? "construction_vbase_child"
                                           : "construction_base_child");
}

llvm::Value* implementation_generator::construction_child_context_for_field(
    llvm::Value* context_value, const std::shared_ptr<aggregate>& owner,
    const std::string& field_name) {
    if (!context_value || !owner || field_name.empty()) return nullptr;

    if (field_name.rfind("__vbase_", 0) == 0) {
        const auto vbases = owner->get_all_virtual_base_structs();
        for (size_t i = 0; i < vbases.size(); ++i) {
            auto field = find_construction_field(owner, vbases[i], "__vbase_", "", false);
            if ((field && field->name == field_name)
                || field_name == "__vbase_" + vbases[i]->get_short_name() + "__") {
                return construction_child_context(context_value, true, i);
            }
        }
        return nullptr;
    }

    if (field_name.rfind("__base_", 0) != 0) return nullptr;
    const auto& bases = owner->get_bases();
    for (size_t i = 0; i < bases.size(); ++i) {
        const auto& bs = bases[i];
        if (!bs.base) continue;
        auto field = find_construction_field(owner, bs.base, "__base_", bs.raw_name, false);
        if ((field && field->name == field_name)
            || field_name == "__base_" + bs.sanitised_name() + "__") {
            return construction_child_context(context_value, false, i);
        }
    }
    return nullptr;
}

void implementation_generator::emit_construction_vptr_store(
    klass& klass, llvm::Value* this_ptr, llvm::Value* context_value) {
    if (!context_value || !klass.has_vtable()) return;
    auto st = klass.get_struct_type();
    if (!st) return;
    auto* object_type = llvm::dyn_cast_or_null<llvm::StructType>(st->get_llvm_type());
    auto primary_vt = klass.get_vtable();
    if (!object_type || !primary_vt || !primary_vt->llvm_type
        || !primary_vt->llvm_global) return;

    auto* ptr_ty = llvm::PointerType::get(_context->llvm_context(), 0);
    auto* null_ptr = llvm::ConstantPointerNull::get(
        llvm::cast<llvm::PointerType>(ptr_ty));
    auto* context_type = get_construction_context_type(*_context);
    auto* store_function = _builder->GetInsertBlock()
        ? _builder->GetInsertBlock()->getParent() : nullptr;
    if (!store_function) return;

    // The trailing C2 argument is a runtime value. Keep the regular stores
    // emitted by the caller as the fallback when that argument is null.
    auto* context_valid_bb = llvm::BasicBlock::Create(**_context,
        "construction_context.valid", store_function);
    auto* context_done_bb = llvm::BasicBlock::Create(**_context,
        "construction_context.done", store_function);
    _builder->CreateCondBr(_builder->CreateICmpEQ(context_value, null_ptr,
                                                   "construction_context.is-null"),
                           context_done_bb, context_valid_bb);
    _builder->SetInsertPoint(context_valid_bb);

    // A regular vptr store is emitted by the caller first. These checked stores
    // override it only when a complete construction table is available; an
    // incomplete context therefore retains the previous fallback behavior.
    auto checked_store = [&](llvm::Value* table, llvm::StructType* table_type,
                             llvm::StructType* receiver_type, llvm::Value* receiver_ptr,
                             const llvm::Twine& name) {
        auto* function = _builder->GetInsertBlock()->getParent();
        auto* check_bb = llvm::BasicBlock::Create(**_context, name + ".check", function);
        auto* store_bb = llvm::BasicBlock::Create(**_context, name + ".store", function);
        auto* done_bb = llvm::BasicBlock::Create(**_context, name + ".done", function);
        auto* is_null = _builder->CreateICmpEQ(table, null_ptr, name + ".is-null");
        _builder->CreateCondBr(is_null, done_bb, check_bb);
        _builder->SetInsertPoint(check_bb);
        auto* rtti_address = _builder->CreateStructGEP(table_type, table, 0,
                                                        name + ".rtti-address");
        auto* rtti = _builder->CreateLoad(ptr_ty, rtti_address, name + ".rtti");
        auto* no_rtti = _builder->CreateICmpEQ(rtti, null_ptr, name + ".no-rtti");
        _builder->CreateCondBr(no_rtti, done_bb, store_bb);
        _builder->SetInsertPoint(store_bb);
        auto* vptr_address = _builder->CreateStructGEP(receiver_type, receiver_ptr, 0,
                                                        name + ".vptr-address");
        _builder->CreateStore(table, vptr_address);
        _builder->CreateBr(done_bb);
        _builder->SetInsertPoint(done_bb);
    };

    auto* primary_address = _builder->CreateStructGEP(context_type, context_value,
                                                       0, "construction_primary_address");
    auto* primary = _builder->CreateLoad(ptr_ty, primary_address,
                                         "construction_primary");
    checked_store(primary, primary_vt->llvm_type, object_type, this_ptr,
                  "construction_primary");

    const auto receivers = collect_construction_receivers(klass);
    for (size_t i = 0; i < receivers.size(); ++i) {
        const auto& receiver = receivers[i];
        if (!receiver.receiver || !receiver.receiver->has_vtable()) continue;
        // ::k::Object is the implicit root base. Its root vptr is maintained by
        // the regular vtable stores; construction contexts cover user bases.
        if (receiver.receiver->get_fq_name() == "::k::Object") continue;
        if (!has_inline_vptr_subobject(klass, *receiver.receiver)) continue;
        auto receiver_st = receiver.receiver->get_struct_type();
        if (!receiver_st) continue;
        auto* receiver_type = llvm::dyn_cast_or_null<llvm::StructType>(
            receiver_st->get_llvm_type());
        auto receiver_vt = receiver.receiver->get_vtable();
        if (!receiver_type || !receiver_vt || !receiver_vt->llvm_type) continue;

        auto* table = load_context_entry(*_builder, *_context, context_value,
                                         1, i, "construction_secondary");
        if (!table) continue;

        // Do not even follow the receiver path until the table has passed its
        // validity checks. Some fallback contexts have no live vbptr path yet.
        auto* function = _builder->GetInsertBlock()->getParent();
        auto* check_bb = llvm::BasicBlock::Create(**_context,
            "construction_secondary.check" + std::to_string(i), function);
        auto* store_bb = llvm::BasicBlock::Create(**_context,
            "construction_secondary.store" + std::to_string(i), function);
        auto* done_bb = llvm::BasicBlock::Create(**_context,
            "construction_secondary.done" + std::to_string(i), function);
        auto* is_null = _builder->CreateICmpEQ(table, null_ptr,
                                                "construction_secondary.is-null");
        _builder->CreateCondBr(is_null, done_bb, check_bb);
        _builder->SetInsertPoint(check_bb);
        auto* rtti_address = _builder->CreateStructGEP(receiver_vt->llvm_type, table, 0,
                                                        "construction_secondary.rtti-address");
        auto* rtti = _builder->CreateLoad(ptr_ty, rtti_address,
                                           "construction_secondary.rtti");
        auto* no_rtti = _builder->CreateICmpEQ(rtti, null_ptr,
                                                "construction_secondary.no-rtti");
        _builder->CreateCondBr(no_rtti, done_bb, store_bb);
        _builder->SetInsertPoint(store_bb);
        if (auto* receiver_ptr = emit_receiver_address(*_builder, *_context,
                                                        this_ptr, receiver)) {
            auto* receiver_vptr = _builder->CreateStructGEP(receiver_type, receiver_ptr, 0,
                                                             "construction_receiver_vptr");
            _builder->CreateStore(table, receiver_vptr);
        }
        _builder->CreateBr(done_bb);
        _builder->SetInsertPoint(done_bb);
    }

    _builder->CreateBr(context_done_bb);
    _builder->SetInsertPoint(context_done_bb);
}

} // namespace k::model::gen
