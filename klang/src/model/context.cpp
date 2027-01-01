/*
 * K Language compiler
 *
 * Copyright 2024 Emilien Kia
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

#include "context.hpp"
#include "integer_literals.hpp"
#include <functional>
#include <sstream>
#include <stdexcept>

#include <unordered_map>
#include <unordered_set>
#include <string_view>

#include "expressions.hpp"
#include "model.hpp"
#include "imported.hpp"
#include "aggregate_value.hpp"
#include "constant_value.hpp"
#include "template_instantiator.hpp"
#include "../errors.hpp"
#include "../common/unicode.hpp"
#include "llvm/IR/Constants.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Type.h"
#include "llvm/AsmParser/LLLexer.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/AsmParser/SlotMapping.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/MemoryBuffer.h"
#include "../common/target_init.hpp"


namespace k::model {


//
// Context
//

std::shared_ptr<context> context::create()
{
    return std::shared_ptr<context>{new context()};
}

context::context()
{
    // TODO initialize them only once
    ::k::initialize_llvm_targets();

    reset();
}

std::unique_ptr<llvm::LLVMContext> context::move_llvm_context() {
    std::unique_ptr<llvm::LLVMContext> res = std::make_unique<llvm::LLVMContext>();
    std::swap(res, _context);
    reset();
    return res;
}

void context::reset() {
    _context = std::make_unique<llvm::LLVMContext>();
    _primitive_types.clear();
    _null_type = std::shared_ptr<k::model::null_type>(new k::model::null_type());
    _struct_types.clear();
    _unresolved.clear();
    _global_vars.clear();
    _functions.clear();
    _base_object_functions.clear();
    _construction_context_roots.clear();
    _generated_copy_plans.clear();
    _union_payload_copy_plans.clear();
    _parameter_variables.clear();
    _function_this_variables.clear();
    _variables.clear();
    _string_pool.clear();
    _callable_types.clear();
    _callable_llvm_type = nullptr;
    // The compiler-owned callable layout must own the `__k.callable` name before any
    // KDI snippet is parsed; later lookups by name would otherwise bind imported
    // prototypes to a parser-created twin.
    get_or_create_callable_llvm_type();
    init_primitive_types();
}

void context::init_primitive_types() {
    _primitive_types.insert(std::initializer_list<std::map<primitive_type::PRIMITIVE_TYPE, std::shared_ptr<primitive_type>>::value_type>{
        {primitive_type::BOOL, primitive_type::make_shared(primitive_type::BOOL, true, false, 1, llvm::Type::getInt1Ty(**this))},
        {primitive_type::BYTE, primitive_type::make_shared(primitive_type::BYTE, false, false, 1*8, llvm::Type::getInt8Ty(**this))},
        {primitive_type::UNSIGNED_BYTE, primitive_type::make_shared(primitive_type::UNSIGNED_BYTE, true, false, 1*8, llvm::Type::getInt8Ty(**this))},
        {primitive_type::CHAR, primitive_type::make_shared(primitive_type::CHAR, true, false, 4*8, llvm::Type::getInt32Ty(**this))},
        {primitive_type::SHORT, primitive_type::make_shared(primitive_type::SHORT, false, false, 2*8, llvm::Type::getInt16Ty(**this))},
        {primitive_type::UNSIGNED_SHORT, primitive_type::make_shared(primitive_type::UNSIGNED_SHORT, true, false, 2*8, llvm::Type::getInt16Ty(**this))},
        {primitive_type::INT, primitive_type::make_shared(primitive_type::INT, false, false, 4*8, llvm::Type::getInt32Ty(**this))},
        {primitive_type::UNSIGNED_INT, primitive_type::make_shared(primitive_type::UNSIGNED_INT, true, false, 4*8, llvm::Type::getInt32Ty(**this))},
        {primitive_type::LONG, primitive_type::make_shared(primitive_type::LONG, false, false, 8*8, llvm::Type::getInt64Ty(**this))},
        {primitive_type::UNSIGNED_LONG, primitive_type::make_shared(primitive_type::UNSIGNED_LONG, true, false, 8*8, llvm::Type::getInt64Ty(**this))},
        {primitive_type::LONG_LONG, primitive_type::make_shared(primitive_type::LONG_LONG, false, false, 16*8, llvm::Type::getInt128Ty(**this))},
        {primitive_type::UNSIGNED_LONG_LONG, primitive_type::make_shared(primitive_type::UNSIGNED_LONG_LONG, true, false, 16*8, llvm::Type::getInt128Ty(**this))},
        {primitive_type::FLOAT, primitive_type::make_shared(primitive_type::FLOAT, false, true, 4*8, llvm::Type::getFloatTy(**this))},
        {primitive_type::DOUBLE, primitive_type::make_shared(primitive_type::DOUBLE, false, true, 8*8, llvm::Type::getDoubleTy(**this))}
    });
};

void context::add_struct(std::shared_ptr<struct_type> st_type) {
    if (auto agg = st_type->get_struct()) {
        std::string fq = agg->get_fq_name();
        if (!fq.empty()) {
            _struct_types[fq] = st_type;
            if (fq.rfind("::", 0) == 0) fq = fq.substr(2);
            _struct_types[fq] = st_type;
            if (fq.rfind("k::", 0) == 0) {
                _struct_types[fq.substr(3)] = st_type;
            }
        }
    }
    _struct_types.insert({st_type->name(), st_type});
}

void context::add_struct(const std::string& name, std::shared_ptr<struct_type> st_type) {
    if(!st_type) {
        return;
    }
    _struct_types.insert({name, st_type});
}

bool context::rename_struct_type(const std::string& old_name, const std::string& new_name) {
    auto it = _struct_types.find(old_name);
    if (it == _struct_types.end()) return false;
    auto st = it->second;
    _struct_types.erase(it);
    st->set_name(new_name);
    _struct_types[new_name] = st;
    return true;
}

void context::rename_unresolved_type(const std::string& old_name, const std::string& new_name) {
    for (auto& unres : _unresolved) {
        if (unres && !unres->type_id().empty()) {
            if (unres->type_id().back() == old_name) {
                if (unres->type_id().size() > 1) {
                    unres->set_type_id(unres->type_id().without_back().with_back(new_name));
                } else {
                    unres->set_type_id(name(unres->type_id().has_root_prefix(), {new_name}));
                }
            }
        }
    }
}

void context::add_enum(const std::string& name, std::shared_ptr<enum_type> et) {
    _enum_types.insert({name, et});
}

void context::materialise_opaque_struct_type(std::shared_ptr<struct_type> st_type) {
    if (st_type->is_resolved()) return; // already has an LLVM type
    // Create an opaque (body-less) LLVM StructType so that is_resolved() returns true.
    // The body can be set later (e.g. via resolve_struct_type) if needed.
    auto llvm_type = llvm::StructType::create(llvm_context(), st_type->llvm_name());
    auto default_const = llvm::ConstantAggregateZero::get(llvm_type);
    st_type->set_llvm_type({}, llvm_type, default_const);
}

void context::build_imported_struct_body(std::shared_ptr<struct_type> st_type) {
    auto st = st_type->get_struct();
    if (!st) {
        // No aggregate model — fallback to opaque
        materialise_opaque_struct_type(st_type);
        return;
    }

    std::vector<struct_type::field> fields;
    std::vector<llvm::Type*> llvm_types;

    // Walk children in insertion order, picking member_variable_definition entries.
    for (auto& child : st->get_children()) {
        auto var = std::dynamic_pointer_cast<member_variable_definition>(child);
        if (!var) continue;

        const std::string var_name = var->get_short_name();
        auto mtype = var->get_type();

        if (!mtype) {
            // Synthetic field without type (e.g. vptr placeholder) → opaque ptr
            llvm::Type* ptr_ty = llvm::PointerType::get(llvm_context(), 0);
            fields.emplace_back(struct_type::field{fields.size(), var_name, std::weak_ptr<k::model::type>{}});
            llvm_types.push_back(ptr_ty);
            continue;
        }

        // If the field type is itself an unresolved struct, ensure it has an LLVM type
        // (opaque at minimum) so that get_llvm_type() returns non-null.
        if (auto dep_st = std::dynamic_pointer_cast<struct_type>(mtype)) {
            if (!dep_st->is_resolved()) {
                materialise_opaque_struct_type(dep_st);
            }
        } else if (type::is_pointer(mtype) || type::is_reference(mtype)) {
            auto sub = mtype->get_subtype();
            if (sub) {
                if (auto dep_st = std::dynamic_pointer_cast<struct_type>(sub)) {
                    if (!dep_st->is_resolved()) {
                        materialise_opaque_struct_type(dep_st);
                    }
                }
            }
        }

        llvm::Type* llvm_ty = get_llvm_type(mtype);
        if (!llvm_ty) {
            // Cannot resolve — skip or use i8 placeholder
            llvm_ty = llvm::Type::getInt8Ty(llvm_context());
        }

        fields.emplace_back(struct_type::field{fields.size(), var_name, mtype});
        llvm_types.push_back(llvm_ty);
    }

    // If the struct_type already has a named LLVM opaque type, set its body.
    // Otherwise create a new StructType.
    if (st_type->is_resolved()) {
        // Already has an opaque LLVM StructType — set the body on it.
        auto* existing = llvm::dyn_cast_or_null<llvm::StructType>(st_type->get_llvm_type());
        if (existing && existing->isOpaque()) {
            existing->setBody(llvm::ArrayRef<llvm::Type*>(llvm_types));
            auto default_const = llvm::ConstantAggregateZero::get(existing);
            st_type->set_llvm_type(std::move(fields), existing, default_const);
            return;
        }
    }

    // Not yet resolved — create a new named StructType.
    auto* llvm_type = llvm::StructType::create(llvm_context(),
                                               llvm::ArrayRef<llvm::Type*>(llvm_types),
                                               st_type->llvm_name());
    auto* default_const = llvm::ConstantAggregateZero::get(llvm_type);
    st_type->set_llvm_type(std::move(fields), llvm_type, default_const);
}

std::shared_ptr<primitive_type> context::from_type(primitive_type::PRIMITIVE_TYPE type){
    return _primitive_types[type];
}

std::shared_ptr<type> context::from_string(const std::string& type_name) {
    // Look for primitive type
    static std::map<std::string, primitive_type::PRIMITIVE_TYPE> type_map {
            {"bool", primitive_type::BOOL},
            {"byte", primitive_type::BYTE},
            {"unsigned byte", primitive_type::UNSIGNED_BYTE},
            {"char", primitive_type::CHAR},
            {"short", primitive_type::SHORT},
            {"unsigned short", primitive_type::UNSIGNED_SHORT},
            {"int", primitive_type::INT},
            {"unsigned int", primitive_type::UNSIGNED_INT},
            {"long", primitive_type::LONG},
            {"unsigned long", primitive_type::UNSIGNED_LONG},
            {"long long", primitive_type::LONG_LONG},
            {"unsigned long long", primitive_type::UNSIGNED_LONG_LONG},
            {"float", primitive_type::FLOAT},
            {"double", primitive_type::DOUBLE}
    };        
    if(auto it = type_map.find(type_name); it!=type_map.end()) {
        return _primitive_types[it->second];
    }

    // TODO Look at namespaces

    // Look for structures
    if(auto it = _struct_types.find(type_name); it!=_struct_types.end()) {
        return it->second;
    }

    // Look for enum types
    if(auto it = _enum_types.find(type_name); it!=_enum_types.end()) {
        return it->second;
    }

    // TODO find other types by name.
    return create_unresolved(name(type_name));
}

std::shared_ptr<type> context::from_keyword(const lex::keyword& kw, bool is_unsigned) {
    return from_string(is_unsigned ? (std::string("unsigned ") + std::string(kw.content)) : std::string(kw.content));
    // TODO find other types by name.
}


namespace {

/** Map a K addresser token to the matching callable addresser. */
std::optional<callable_type::addresser> callable_addresser_of(lex::operator_::type_t op) {
    switch (op) {
        case lex::operator_::STAR:             return callable_type::addresser::pointer;
        case lex::operator_::QUESTION_MARK:    return callable_type::addresser::view;
        case lex::operator_::PLUS:             return callable_type::addresser::link;
        case lex::operator_::AMPERSAND:        return callable_type::addresser::reference;
        case lex::operator_::EXCLAMATION_MARK: return callable_type::addresser::owner;
        default:                               return std::nullopt;
    }
}

} // anonymous namespace

/**
 * Apply a type suffix to a callable type.
 *
 * A callable is itself an indirection, so `* ? + &` re-address it in place instead of
 * wrapping it. `!` (owner) and `#` (drain) are not valid callable addressers and are
 * rejected here.
 *
 * @return The re-addressed callable, or nullptr when @p subtype is not a callable.
 */
std::shared_ptr<type> context::readdress_callable_suffix(const std::shared_ptr<type>& subtype,
                                                         const lex::operator_& op)
{
    if (auto ures = std::dynamic_pointer_cast<unresolved_callable_type>(subtype)) {
        auto addr = callable_addresser_of(op.type);
        if (!addr) {
            auto diag = k::log::diagnostic::make_error(
                static_cast<unsigned int>(k::diag::callable_diag::ERR_CALLABLE_BAD_ADDRESSER),
                "'{}' is not a valid callable addresser; use '*', '?', '+', '&' or '!'",
                {std::string{op.content}});
            diag.at(op);
            throw context_resolution_error(std::move(diag));
        }
        return unresolved_callable_type::make_shared(ures->owner_name(), *addr,
                                                     ures->parameter_types(),
                                                     ures->get_return_type(),
                                                     ures->get_throws());
    }
    if (auto ct = std::dynamic_pointer_cast<callable_type>(type::canonical(subtype))) {
        if (ct->is_unbound_member()) return nullptr;
        auto addr = callable_addresser_of(op.type);
        if (!addr) {
            auto diag = k::log::diagnostic::make_error(
                static_cast<unsigned int>(k::diag::callable_diag::ERR_CALLABLE_BAD_ADDRESSER),
                "'{}' is not a valid callable addresser; use '*', '?', '+', '&' or '!'",
                {std::string{op.content}});
            diag.at(op);
            throw context_resolution_error(std::move(diag));
        }
        return readdress(ct, *addr);
    }
    return nullptr;
}

/**
 * Reject a type suffix that is not a valid callable addresser (`#`, `[]`).
 */
void context::reject_callable_addresser(const std::shared_ptr<type>& subtype, const char* suffix)
{
    bool is_callable = std::dynamic_pointer_cast<unresolved_callable_type>(subtype) != nullptr;
    if (!is_callable) {
        if (auto ct = std::dynamic_pointer_cast<callable_type>(type::canonical(subtype))) {
            is_callable = !ct->is_unbound_member();
        }
    }
    if (!is_callable) return;
    throw context_resolution_error(k::log::diagnostic::make_error(
        static_cast<unsigned int>(k::diag::callable_diag::ERR_CALLABLE_BAD_ADDRESSER),
        "'{}' is not a valid callable addresser; use '*', '?', '+', '&' or '!'",
        {std::string{suffix}}));
}

std::shared_ptr<type> context::collapse_callable_addresser(const std::shared_ptr<type>& t)
{
    if (!t) return t;

    // Resolved placeholders still carry the source name/prototype. Follow their
    // cached target before examining wrappers, without erasing typedef identity.
    if (auto unres = std::dynamic_pointer_cast<unresolved_type>(t)) {
        if (auto resolved = unres->get_resolved()) {
            return collapse_callable_addresser(resolved);
        }
    }
    if (auto unres = std::dynamic_pointer_cast<unresolved_callable_type>(t)) {
        if (auto resolved = unres->get_resolved()) {
            return collapse_callable_addresser(resolved);
        }
    }

    auto sub = t->get_subtype();
    if (!sub) return t;

    auto new_sub = collapse_callable_addresser(sub);

    std::optional<callable_type::addresser> addr;
    if      (type::is_reference(t)) addr = callable_type::addresser::reference;
    else if (type::is_pointer(t))   addr = callable_type::addresser::pointer;
    else if (type::is_link(t))      addr = callable_type::addresser::link;
    else if (type::is_view(t))      addr = callable_type::addresser::view;
    else if (type::is_owner(t))     addr = callable_type::addresser::owner;

    if (addr) {
        // `const F&` parses as reference(const(F)): the const qualifier sits between
        // the addresser and the callable, so it must be peeled off before the
        // re-addressing test and re-applied to the result.
        const bool inner_const = type::is_const(new_sub);
        auto inner_nc = inner_const ? type::remove_const(new_sub) : new_sub;
        auto reapply_const = [inner_const](const std::shared_ptr<type>& t2) {
            return inner_const ? t2->get_const() : t2;
        };
        // A typedef of a bare prototype keeps a nominal identity that is
        // interned once per declaration, so it cannot gain an addresser after
        // the fact. Declare the typedef with its addresser instead.
        if (auto at = std::dynamic_pointer_cast<alias_type>(inner_nc)) {
            if (auto ct = std::dynamic_pointer_cast<callable_type>(type::canonical(inner_nc))) {
                if (!ct->is_unbound_member() && ct->is_prototype()) {
                    throw context_resolution_error(k::log::diagnostic::make_error(
                        static_cast<unsigned int>(
                            k::diag::callable_model_diag::ERR_CALLABLE_TYPEDEF_PROTOTYPE_READDRESS),
                        "The typedef '{}' renames a bare callable prototype and cannot be "
                        "re-addressed; declare it with its addresser, e.g. "
                        "'typedef {} : *(…) : …;'",
                        {at->to_string(), at->to_string()}));
                }
            }
        }
        if (auto ct = std::dynamic_pointer_cast<callable_type>(inner_nc)) {
            if (!ct->is_unbound_member()) return reapply_const(readdress(ct, *addr));
        }
    }

    if (new_sub == sub) return t;

    if (type::is_reference(t)) return new_sub->get_reference();
    if (type::is_pointer(t))   return new_sub->get_pointer();
    if (type::is_link(t))      return new_sub->get_link();
    if (type::is_view(t))      return new_sub->get_view();
    if (type::is_owner(t))     return new_sub->get_owner();
    if (type::is_drain(t))     return new_sub->get_drain();
    if (type::is_const(t))     return new_sub->get_const();
    if (type::is_sized_array(t)) {
        auto sa = std::dynamic_pointer_cast<sized_array_type>(t);
        return new_sub->get_array(sa->get_size());
    }
    if (type::is_array(t))     return new_sub->get_array();
    return t;
}

std::shared_ptr<type> context::from_type_specifier(const k::parse::ast::type_specifier& type_spec)
{
    if(auto ct = dynamic_cast<const k::parse::ast::const_type_specifier*>(&type_spec)) {
        auto inner = from_type_specifier(*ct->subtype);
        return inner ? inner->get_const() : std::shared_ptr<type>{};
    } else if(auto ident = dynamic_cast<const k::parse::ast::identified_type_specifier*>(&type_spec)) {
        auto unres = create_unresolved(ident->name.to_name());
        if (!ident->template_args.empty()) {
            unres->_ast_template_args = ident->template_args;
            unres->_has_explicit_template_args = true;
        } else if (ident->has_explicit_template_args) {
            // Empty <> — no args but explicit template usage (all defaults)
            unres->_has_explicit_template_args = true;
        }
        return unres;
    } else if(auto kw = dynamic_cast<const k::parse::ast::keyword_type_specifier*>(&type_spec)) {
        if (kw->keyword.type == lex::keyword::LONG && kw->is_long_long) {
            return from_string(kw->is_unsigned ? "unsigned long long" : "long long");
        }
        return from_keyword(kw->keyword, kw->is_unsigned);
    } else if(auto ptr = dynamic_cast<const k::parse::ast::pointer_type_specifier*>(&type_spec)) {
        auto subtype = from_type_specifier(*ptr->subtype);
        // A suffix applied to a callable *re-addresses* it — a callable is already a
        // reference, so `Fn*` means "the same signature, pointer addresser", never
        // "pointer to a callable". `!` and `#` are not valid callable addressers.
        if (auto readdressed = readdress_callable_suffix(subtype, ptr->pointer_type)) {
            return readdressed;
        }
        if(ptr->pointer_type==lex::operator_::AMPERSAND) {
            // int[] is canonicalized to reference(array(int)) for stack/parameter use.
            // An explicit int[]& must produce that very same single-level reference,
            // not reference(reference(array(int))) — unwrap before re-wrapping, same
            // as the pointer/link/view/owner cases below.
            if (auto ref = std::dynamic_pointer_cast<reference_type>(subtype)) {
                if (auto arr = std::dynamic_pointer_cast<array_type>(ref->get_subtype())) {
                    if (!arr->is_sized()) {
                        return subtype;
                    }
                }
            }
            return subtype->get_reference();
        }
        // int[] is canonicalized to reference(array(int)) for stack/parameter use,
        // but for indirection types (T[]*, T[]+, T[]?) we need pointer/link/view(array(T)),
        // not pointer/link/view(ref(array(T))).  Unwrap the reference when it wraps
        // an unsized array, same as the owner case below.
        if (auto ref = std::dynamic_pointer_cast<reference_type>(subtype)) {
            if (auto arr = std::dynamic_pointer_cast<array_type>(ref->get_subtype())) {
                if (!arr->is_sized()) {
                    subtype = arr;
                }
            }
        }
        if(ptr->pointer_type==lex::operator_::STAR) {
            return subtype->get_pointer();
        } else if(ptr->pointer_type==lex::operator_::PLUS) {
            return subtype->get_link();
        } else if(ptr->pointer_type==lex::operator_::QUESTION_MARK) {
            return subtype->get_view();
        } else if(ptr->pointer_type==lex::operator_::HASH) {
            return subtype->get_drain();
        } else
            return {}; // Shall not happen
    } else if(auto own = dynamic_cast<const k::parse::ast::owner_type_specifier*>(&type_spec)) {
        auto subtype = from_type_specifier(*own->subtype);
        if (auto readdressed = readdress_callable_suffix(subtype, own->owner_op)) {
            return readdressed;
        }
        // int[] is canonicalized to reference(array(int)) for stack/parameter use,
        // but for ownership (int[]!) we need owner(array(int)), not owner(ref(array(int))).
        // Unwrap the reference when it wraps an unsized array inside an owner.
        if (auto ref = std::dynamic_pointer_cast<reference_type>(subtype)) {
            if (auto arr = std::dynamic_pointer_cast<array_type>(ref->get_subtype())) {
                if (!arr->is_sized()) {
                    subtype = arr;
                }
            }
        }
        return subtype->get_owner();
    } else if(auto arr = dynamic_cast<const k::parse::ast::array_type_specifier*>(&type_spec)) {
        auto subtype = from_type_specifier(*arr->subtype);
        reject_callable_addresser(subtype, "[]");
        if(arr->lex_int) {
            return subtype->get_array(integer_literal_array_size(*arr->lex_int));
        } else {
            // int[] is a reference to an unsized array — identical to int[]&
            // Canonicalise immediately so that int[] and int[]& share the same type object.
            return subtype->get_array()->get_reference();
        }
    } else if(auto frt = dynamic_cast<const k::parse::ast::callable_type_specifier*>(&type_spec)) {
        // Determine the addresser from the (optional) operator token.
        // No addresser at all means a bare prototype: `(int):long`.
        callable_type::addresser rk = callable_type::addresser::none;
        if (frt->addresser.has_value()) {
            if (*frt->addresser == lex::operator_::QUESTION_MARK) {
                rk = callable_type::addresser::view;
            } else if (*frt->addresser == lex::operator_::PLUS) {
                rk = callable_type::addresser::link;
            } else if (*frt->addresser == lex::operator_::AMPERSAND) {
                rk = callable_type::addresser::reference;
            } else if (*frt->addresser == lex::operator_::EXCLAMATION_MARK) {
                rk = callable_type::addresser::owner;
            } else {
                rk = callable_type::addresser::pointer;
            }
        }

        // Resolve parameter types (may produce unresolved types — resolved later)
        std::vector<std::shared_ptr<type>> param_types;
        for (const auto& pt : frt->param_types) {
            auto t = from_type_specifier(*pt);
            if (!t) return {};
            param_types.push_back(t);
        }

        // Declared return type (absent == void).
        std::shared_ptr<type> ret_type;
        if (frt->return_type) {
            ret_type = from_type_specifier(*frt->return_type);
            if (!ret_type) return {};
        }

        // Declared checked-exception set (may itself contain unresolved entries).
        std::vector<std::shared_ptr<type>> throws_types;
        for (const auto& tt : frt->throws_spec) {
            auto t = from_type_specifier(*tt);
            if (!t) return {};
            throws_types.push_back(t);
        }

        // Owner structure (for member function pointer): resolved lazily
        // We create an unresolved placeholder struct_type via create_unresolved if owner is set.
        // The real binding happens in type_reference_resolver.
        std::shared_ptr<unresolved_callable_type> result{
            new unresolved_callable_type(
                frt->owner.has_value() ? frt->owner->to_name() : k::name{},
                rk, param_types, ret_type, throws_types)};
        // Wrappers reference their subtype weakly (see _unresolved_callables): keep this
        // freshly-built prototype alive so `const (int):int` and friends stay well-formed.
        _unresolved_callables.push_back(result);
        return result;
    } else {
        return {};
    }
}


namespace {
// Map a literal encoding prefix to the K element primitive type of the
// resulting array. An unspecified (no-prefix) literal keeps the historical
// 'char' element type (context-driven selection is handled elsewhere).
primitive_type::PRIMITIVE_TYPE element_prim_for_encoding(k::lex::literal_encoding enc) {
    switch (enc) {
        case k::lex::literal_encoding::utf8:  return primitive_type::UNSIGNED_BYTE;
        case k::lex::literal_encoding::utf16: return primitive_type::UNSIGNED_SHORT;
        case k::lex::literal_encoding::utf32: return primitive_type::CHAR;
        case k::lex::literal_encoding::unspecified:
        default:                              return primitive_type::CHAR;
    }
}

// Number of code units (excluding terminator) for a code-point sequence in the
// given encoding.
std::size_t encoded_unit_count(const std::vector<char32_t>& cps, k::lex::literal_encoding enc) {
    switch (enc) {
        case k::lex::literal_encoding::utf8:  return k::unicode::utf8_length(cps);
        case k::lex::literal_encoding::utf16: return k::unicode::utf16_length(cps);
        case k::lex::literal_encoding::utf32:
        default:                              return k::unicode::utf32_length(cps);
    }
}
} // namespace


std::shared_ptr<type> context::from_literal(const k::lex::any_literal &literal) {
    if (std::holds_alternative<lex::integer>(literal)) {
        auto lit = literal.get<lex::integer>();
        switch (lit.size) {
            case k::lex::BYTE:
                return from_type(lit.unsigned_num ? primitive_type::UNSIGNED_BYTE : primitive_type::BYTE);
            case k::lex::SHORT:
                return from_type(
                        lit.unsigned_num ? primitive_type::UNSIGNED_SHORT : primitive_type::SHORT);
            case k::lex::INT:
                return from_type(lit.unsigned_num ? primitive_type::UNSIGNED_INT : primitive_type::INT);
            case k::lex::LONG:
                return from_type(
                        lit.unsigned_num ? primitive_type::UNSIGNED_LONG : primitive_type::LONG);
            case k::lex::LONGLONG:
                return from_type(
                        lit.unsigned_num ? primitive_type::UNSIGNED_LONG_LONG : primitive_type::LONG_LONG);
            default:
                // TODO Add bigint
                return {};
        }
    } else if (std::holds_alternative<lex::float_num>(literal)) {
        auto lit = literal.get<lex::float_num>();
        switch (lit.size) {
            case k::lex::FLOAT:
                return from_type(primitive_type::FLOAT);
            case k::lex::DOUBLE:
                return from_type(primitive_type::DOUBLE);
            default:
                // TODO Add other floating point types
                return {};
        }
    } else if (std::holds_alternative<lex::character>(literal)) {
        const auto& c = literal.get<lex::character>();
        return from_type(element_prim_for_encoding(c.enc));
    } else if (std::holds_alternative<lex::string>(literal)) {
        const auto& s = literal.get<lex::string>();
        // Element type and length follow the encoding. An unspecified (no-prefix)
        // literal is treated as UTF-32 (element type 'char'); context-driven
        // selection of a narrower encoding is applied later during adaptation.
        auto cps = s.code_points();
        size_t len = encoded_unit_count(cps, s.enc) + 1; // +1 for terminator
        return from_type(element_prim_for_encoding(s.enc))
            ->get_const()->get_array(len)->get_reference();
    } else if (std::holds_alternative<lex::boolean>(literal)) {
        return from_type(primitive_type::BOOL);
    } else if (std::holds_alternative<lex::null>(literal)) {
        // null literal: return the dedicated null_type singleton.
        return _null_type;
    } else {
        // TODO handle other literal types
        return nullptr;
    }
}

llvm::Type* context::get_llvm_type(const std::shared_ptr<type>& type) {
    if (!type) return nullptr;
    auto canon = type::canonical(type);
    return canon ? canon->get_llvm_type() : nullptr;
}


llvm::Constant* context::get_llvm_constant_from_literal(const k::lex::any_literal &literal) {
    if (std::holds_alternative<lex::integer>(literal)) {
        const auto &i = literal.get<lex::integer>();
        const auto conv = checked_integer_literal(i);
        const uint64_t words[2] = {static_cast<uint64_t>(conv.bits), static_cast<uint64_t>(conv.bits >> 64)};
        return llvm::ConstantInt::get(**this, llvm::APInt((unsigned) i.size, words));
    } else if (std::holds_alternative<lex::float_num>(literal)) {
        const auto &f = literal.get<lex::float_num>();
        llvm::Type* type = f.size==lex::DOUBLE ?  llvm::Type::getDoubleTy(*_context) : llvm::Type::getFloatTy(*_context) ;
        llvm::APFloat val(type->getScalarType()->getFltSemantics(), f.float_content());
        return llvm::ConstantFP::get(type, val);
    } else if (std::holds_alternative<lex::character>(literal)) {
        const auto &c = literal.get<lex::character>();
        // Element width follows the prefix (unspecified → char). The decoded
        // code point is truncated to the element bit width if necessary.
        llvm::Type* elem_ty = from_type(element_prim_for_encoding(c.enc))->get_llvm_type();
        return llvm::ConstantInt::get(elem_ty, static_cast<uint64_t>(c.code_point()), /*isSigned=*/false);
    } else if (std::holds_alternative<lex::string>(literal)) {
        const auto &s = literal.get<lex::string>();
        return get_or_create_encoded_string_literal(s.code_points(), s.enc);
    } else if (std::holds_alternative<lex::boolean>(literal)) {
        const auto& b = literal.get<lex::boolean>();
        if(std::get<bool>(b.value())) {
            return llvm::ConstantInt::getTrue(*_context);
        } else {
            return llvm::ConstantInt::getFalse(*_context);
        }
    } else if (std::holds_alternative<lex::null>(literal)) {
        // null literal: emit a null opaque pointer constant
        return llvm::ConstantPointerNull::get(llvm::PointerType::get(*_context, 0));
    } else {
        // TODO handle other literal types
        return nullptr;
    }/**/
}

llvm::Constant* context::get_llvm_constant_from_value(const k::value_type &value) {
    if (std::holds_alternative<bool>(value)) {
        return std::get<bool>(value) ? llvm::ConstantInt::getTrue(**this) : llvm::ConstantInt::getFalse(**this);
    } else if (std::holds_alternative<char>(value)) {
        return llvm::ConstantInt::get(**this, llvm::APInt(8, std::get<char>(value), true));
    } else if (std::holds_alternative<unsigned char>(value)) {
        return llvm::ConstantInt::get(**this, llvm::APInt(8, std::get<unsigned char>(value), false));
    } else if (std::holds_alternative<short>(value)) {
        return llvm::ConstantInt::get(**this, llvm::APInt(16, std::get<short>(value), true));
    } else if (std::holds_alternative<unsigned short>(value)) {
        return llvm::ConstantInt::get(**this, llvm::APInt(16, std::get<unsigned short>(value), false));
    } else if (std::holds_alternative<int>(value)) {
        return llvm::ConstantInt::get(**this, llvm::APInt(32, std::get<int>(value), true));
    } else if (std::holds_alternative<unsigned int>(value)) {
        return llvm::ConstantInt::get(**this, llvm::APInt(32, std::get<unsigned int>(value), false));
    } else if (std::holds_alternative<long>(value)) {
        return llvm::ConstantInt::get(**this, llvm::APInt(64, std::get<long>(value), true));
    } else if (std::holds_alternative<unsigned long>(value)) {
        return llvm::ConstantInt::get(**this, llvm::APInt(64, std::get<unsigned long>(value), false));
    } else if (std::holds_alternative<k::int128_t>(value)) {
        const auto bits = static_cast<k::uint128_t>(std::get<k::int128_t>(value));
        const uint64_t words[2] = {static_cast<uint64_t>(bits), static_cast<uint64_t>(bits >> 64)};
        return llvm::ConstantInt::get(**this, llvm::APInt(128, words));
    } else if (std::holds_alternative<k::uint128_t>(value)) {
        const auto bits = std::get<k::uint128_t>(value);
        const uint64_t words[2] = {static_cast<uint64_t>(bits), static_cast<uint64_t>(bits >> 64)};
        return llvm::ConstantInt::get(**this, llvm::APInt(128, words));
    } else if (std::holds_alternative<float>(value)) {
        return llvm::ConstantFP::get(llvm::Type::getFloatTy(**this), std::get<float>(value));
    } else if (std::holds_alternative<double>(value)) {
        return llvm::ConstantFP::get(llvm::Type::getDoubleTy(**this), std::get<double>(value));
    } else if (std::holds_alternative<std::string>(value)) {
        // TODO Decode escape sequences (only raw ASCII content for now)
        auto str = std::get<std::string>(value);
        // Append null terminator
        str.push_back('\0');
        return get_or_create_string_literal(str);
    } else {
        // TODO handle other literal types
        return nullptr;
    }
}

llvm::Constant* context::get_llvm_constant_from_value_expression(const value_expression& value) {
    auto materialize_value = [&](const auto& self,
                                 const k::value_type& raw,
                                 const std::shared_ptr<type>& expected_type) -> llvm::Constant* {
        auto expected_nc = type::remove_const(expected_type);

        if (auto agg_ptr = std::get_if<std::shared_ptr<aggregate_value>>(&raw)) {
            if (*agg_ptr) {
                auto st_type = std::dynamic_pointer_cast<struct_type>(expected_nc);
                if (!st_type && (*agg_ptr)->get_type()) {
                    st_type = (*agg_ptr)->get_type()->get_struct_type();
                }
                if (!st_type) return nullptr;
                if (!st_type->is_resolved()) {
                    auto resolved = std::dynamic_pointer_cast<struct_type>(resolve_type(st_type));
                    if (!resolved || !resolved->is_resolved()) return nullptr;
                    st_type = resolved;
                }

                auto* llvm_st = llvm::dyn_cast_or_null<llvm::StructType>(st_type->get_llvm_type());
                if (!llvm_st) return nullptr;

                std::vector<llvm::Constant*> fields;
                fields.reserve(st_type->fields_size());

                size_t idx = 0;
                for (auto it = st_type->fields_begin(); it != st_type->fields_end(); ++it, ++idx) {
                    auto field_type = it->field_type.lock();
                    llvm::Constant* field_const = nullptr;

                    auto field_value = (*agg_ptr)->get_field(it->name);
                    if (field_value.has_value()) {
                        field_const = self(self, *field_value, field_type);
                    }

                    if (!field_const && field_type) {
                        field_const = field_type->generate_default_value_initializer();
                    }
                    if (!field_const) {
                        field_const = llvm::Constant::getNullValue(
                            llvm_st->getElementType(static_cast<unsigned int>(idx)));
                    }

                    auto* expected_elem = llvm_st->getElementType(static_cast<unsigned int>(idx));
                    if (field_const->getType() != expected_elem) {
                        if (auto* ci = llvm::dyn_cast<llvm::ConstantInt>(field_const);
                            ci && expected_elem->isIntegerTy()) {
                            field_const = llvm::ConstantInt::get(
                                expected_elem,
                                ci->getValue().sextOrTrunc(expected_elem->getIntegerBitWidth()));
                        } else if (field_const->isNullValue()) {
                            field_const = llvm::Constant::getNullValue(expected_elem);
                        } else {
                            return nullptr;
                        }
                    }

                    fields.push_back(field_const);
                }

                return llvm::ConstantStruct::get(llvm_st, fields);
            }
        }

        llvm::Constant* cst = get_llvm_constant_from_value(raw);
        if (!cst || !expected_nc) return cst;

        llvm::Type* target = nullptr;
        if (auto enum_t = std::dynamic_pointer_cast<enum_type>(expected_nc)) {
            target = enum_t->get_llvm_type();
        } else {
            target = expected_nc->get_llvm_type();
        }
        if (!target) return cst;

        if (target->isIntegerTy() && cst->getType()->isIntegerTy() && cst->getType() != target) {
            if (auto* ci = llvm::dyn_cast<llvm::ConstantInt>(cst)) {
                return llvm::ConstantInt::get(target, ci->getValue().sextOrTrunc(target->getIntegerBitWidth()));
            }
        }
        if (target->isPointerTy() && cst->isNullValue() && cst->getType() != target) {
            return llvm::Constant::getNullValue(target);
        }

        return cst;
    };

    llvm::Constant* c = nullptr;
    if (value.is_literal()) {
        c = get_llvm_constant_from_literal(value.any_literal());
    } else {
        std::shared_ptr<type> expected_type;
        if (auto vt = value.get_type()) {
            expected_type = std::const_pointer_cast<type>(vt);
        }
        c = materialize_value(materialize_value, value.get_value(), expected_type);
    }

    // The raw variant value may be wider than the expression's declared type.
    // In particular, an enum default/entry value is stored as a `long long` (see
    // type_reference_resolver::visit_constructor_invocation_expression) which
    // get_llvm_constant_from_value emits as an i128 constant. Storing that into
    // an enum field (whose underlying integer type is typically much narrower,
    // e.g. i8) overruns the field and corrupts memory. Coerce the integer
    // constant to the enum's underlying integer width when both are integers of
    // different bit-width.
    if (c) {
        if (auto vt = value.get_type()) {
            if (auto et = std::dynamic_pointer_cast<enum_type>(
                    type::remove_const(std::const_pointer_cast<type>(vt)))) {
                if (auto* target = et->get_llvm_type()) {
                    if (target->isIntegerTy() && c->getType()->isIntegerTy()
                            && target != c->getType()) {
                        if (auto* ci = llvm::dyn_cast<llvm::ConstantInt>(c)) {
                            c = llvm::ConstantInt::get(
                                target,
                                ci->getValue().sextOrTrunc(target->getIntegerBitWidth()));
                        }
                    }
                }
            }
        }
    }
    return c;
}

llvm::Constant* context::get_llvm_constant_from_constant_value(const constant_value& value, const std::shared_ptr<type>& expected_type) {
    if (!value.is_valid()) return nullptr;

    auto expected_nc = type::remove_const(expected_type);

    if (value.is_null()) {
        llvm::Type* target = expected_nc ? expected_nc->get_llvm_type() : llvm::PointerType::get(*_context, 0);
        if (!target || !target->isPointerTy()) target = llvm::PointerType::get(*_context, 0);
        return llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(target));
    }

    if (value.is_bool()) {
        return value.get_bool() ? llvm::ConstantInt::getTrue(*_context) : llvm::ConstantInt::getFalse(*_context);
    }

    if (value.is_enum()) {
        const auto& ev = value.get_enum();
        llvm::Type* target = expected_nc ? expected_nc->get_llvm_type() : llvm::Type::getInt32Ty(*_context);
        if (!target || !target->isIntegerTy()) target = llvm::Type::getInt32Ty(*_context);
        return llvm::ConstantInt::get(target, ev.raw_value);
    }

    if (value.is_string()) {
        auto str = value.get_string();
        str.push_back('\0');
        return get_or_create_string_literal(str);
    }

    if (value.is_struct()) {
        auto sv = value.get_struct();
        if (!sv) return nullptr;
        auto st_type = std::dynamic_pointer_cast<struct_type>(expected_nc);
        if (!st_type && sv->get_type()) {
            st_type = sv->get_type()->get_struct_type();
        }
        if (!st_type) return nullptr;
        if (!st_type->is_resolved()) {
            auto resolved = std::dynamic_pointer_cast<struct_type>(resolve_type(st_type));
            if (!resolved || !resolved->is_resolved()) return nullptr;
            st_type = resolved;
        }

        auto* llvm_st = llvm::dyn_cast_or_null<llvm::StructType>(st_type->get_llvm_type());
        if (!llvm_st) return nullptr;

        std::vector<llvm::Constant*> fields;
        fields.reserve(st_type->fields_size());
        size_t idx = 0;
        for (auto it = st_type->fields_begin(); it != st_type->fields_end(); ++it, ++idx) {
            auto field_type = it->field_type.lock();
            llvm::Constant* field_const = nullptr;
            auto field_value = sv->get_field(it->name);
            if (field_value.has_value()) {
                field_const = get_llvm_constant_from_constant_value(*field_value, field_type);
            }
            if (!field_const && field_type) {
                field_const = field_type->generate_default_value_initializer();
            }
            if (!field_const) {
                field_const = llvm::Constant::getNullValue(
                    llvm_st->getElementType(static_cast<unsigned int>(idx)));
            }
            auto* expected_elem = llvm_st->getElementType(static_cast<unsigned int>(idx));
            if (field_const->getType() != expected_elem) {
                if (auto* ci = llvm::dyn_cast<llvm::ConstantInt>(field_const);
                    ci && expected_elem->isIntegerTy()) {
                    field_const = llvm::ConstantInt::get(
                        expected_elem,
                        ci->getValue().sextOrTrunc(expected_elem->getIntegerBitWidth()));
                } else if (field_const->isNullValue()) {
                    field_const = llvm::Constant::getNullValue(expected_elem);
                } else {
                    return nullptr;
                }
            }
            fields.push_back(field_const);
        }
        return llvm::ConstantStruct::get(llvm_st, fields);
    }

    if (value.is_array()) {
        auto av = value.get_array();
        if (!av) return nullptr;
        auto arr_type = std::dynamic_pointer_cast<sized_array_type>(expected_nc);
        if (!arr_type && av->get_type()) {
            arr_type = std::dynamic_pointer_cast<sized_array_type>(av->get_type());
        }
        if (!arr_type) return nullptr;

        auto elem_type = arr_type->get_subtype();
        auto* struct_llvm = arr_type->get_llvm_struct_type();
        auto* arr_data_llvm = arr_type->get_llvm_data_array_type();
        if (!struct_llvm || !arr_data_llvm) return nullptr;

        size_t count = arr_type->get_size();
        std::vector<llvm::Constant*> elem_consts;
        elem_consts.reserve(count);

        for (size_t i = 0; i < count; ++i) {
            auto elem_val = av->get_element(i);
            llvm::Constant* field_const = nullptr;
            if (elem_val.has_value()) {
                field_const = get_llvm_constant_from_constant_value(*elem_val, elem_type);
            }
            if (!field_const && elem_type) {
                field_const = elem_type->generate_default_value_initializer();
            }
            if (!field_const) {
                field_const = llvm::Constant::getNullValue(arr_data_llvm->getElementType());
            }
            auto* expected_elem = arr_data_llvm->getElementType();
            if (field_const->getType() != expected_elem) {
                if (auto* ci = llvm::dyn_cast<llvm::ConstantInt>(field_const);
                    ci && expected_elem->isIntegerTy()) {
                    field_const = llvm::ConstantInt::get(
                        expected_elem,
                        ci->getValue().sextOrTrunc(expected_elem->getIntegerBitWidth()));
                } else if (field_const->isNullValue()) {
                    field_const = llvm::Constant::getNullValue(expected_elem);
                } else {
                    return nullptr;
                }
            }
            elem_consts.push_back(field_const);
        }

        auto* size_const = llvm::ConstantInt::get(
            llvm::Type::getInt32Ty(*_context), count, false);
        auto* data_const = llvm::ConstantArray::get(arr_data_llvm, elem_consts);
        return llvm::ConstantStruct::get(struct_llvm, {size_const, data_const});
    }

    if (value.is_float()) {
        double d = value.get_double();
        llvm::Type* target = expected_nc ? expected_nc->get_llvm_type() : llvm::Type::getDoubleTy(*_context);
        if (target && target->isFloatTy()) {
            return llvm::ConstantFP::get(target, static_cast<float>(d));
        }
        return llvm::ConstantFP::get(llvm::Type::getDoubleTy(*_context), d);
    }

    if (value.is_integer()) {
        const auto exact = value.integer_bits();
        if (!exact) return nullptr;
        llvm::Type* target = expected_nc ? expected_nc->get_llvm_type() : llvm::Type::getInt32Ty(*_context);
        if (!target || !target->isIntegerTy()) {
            target = llvm::Type::getInt32Ty(*_context);
        }
        const uint64_t words[2] = {static_cast<uint64_t>(exact->bits), static_cast<uint64_t>(exact->bits >> 64)};
        llvm::APInt wide(128, words);
        const unsigned width = target->getIntegerBitWidth();
        wide = exact->is_signed ? wide.sextOrTrunc(width) : wide.zextOrTrunc(width);
        return llvm::ConstantInt::get(target, wide);
    }

    return nullptr;
}

llvm::Constant* context::get_or_create_string_literal(const std::string& content) {
    // content already includes the null terminator.
    // Deduplicate: return an existing global if we already emitted this string.
    auto it = _string_pool.find(content);
    if (it != _string_pool.end()) {
        return it->second;
    }

    auto& llvm_ctx = *_context;
    size_t N = content.size(); // includes null terminator

    // Build the K sized-array struct constant: { i32 size, [N x i8] data }
    auto* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);
    auto* i8_ty  = llvm::Type::getInt8Ty(llvm_ctx);
    auto* arr_ty = llvm::ArrayType::get(i8_ty, N);
    auto* struct_ty = llvm::StructType::get(llvm_ctx, {i32_ty, arr_ty}, /*isPacked=*/false);

    // The size field stores the total number of bytes including the null terminator
    auto* size_const = llvm::ConstantInt::get(i32_ty, N, /*isSigned=*/false);
    // TODO Decode escape sequences — content is raw ASCII for now
    auto* data_const = llvm::ConstantDataArray::getString(llvm_ctx, llvm::StringRef(content.data(), N), /*AddNull=*/false);

    llvm::Constant* fields[] = {size_const, data_const};
    auto* init = llvm::ConstantStruct::get(struct_ty, fields);

    auto* gv = new llvm::GlobalVariable(
        *_module, struct_ty,
        /*isConstant=*/true,
        llvm::GlobalValue::PrivateLinkage,
        init, ".str");
    gv->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);

    _string_pool[content] = gv;
    return gv;
}


llvm::Constant* context::get_or_create_encoded_string_literal(
        const std::vector<char32_t>& code_points, k::lex::literal_encoding enc) {
    auto& llvm_ctx = *_context;

    // Re-encode the code points into the encoding's code units, then append a
    // zero terminator. Units are kept as 64-bit values and truncated to the
    // element bit width when materialised as ConstantInt.
    std::vector<std::uint64_t> units;
    switch (enc) {
        case k::lex::literal_encoding::utf8: {
            std::string bytes;
            for (char32_t cp : code_points) k::unicode::encode_utf8(cp, bytes);
            for (unsigned char b : bytes) units.push_back(b);
            break;
        }
        case k::lex::literal_encoding::utf16: {
            std::vector<std::uint16_t> u16;
            for (char32_t cp : code_points) k::unicode::encode_utf16(cp, u16);
            for (std::uint16_t u : u16) units.push_back(u);
            break;
        }
        case k::lex::literal_encoding::utf32:
        default: {
            std::vector<std::uint32_t> u32;
            for (char32_t cp : code_points) k::unicode::encode_utf32(cp, u32);
            for (std::uint32_t u : u32) units.push_back(u);
            break;
        }
    }
    units.push_back(0); // null terminator (element-wide)

    auto elem_prim = element_prim_for_encoding(enc);
    llvm::Type* elem_ty = from_type(elem_prim)->get_llvm_type();
    const std::size_t N = units.size();

    // Deduplication key: encoding tag + element bit width + raw units.
    std::string key;
    key.push_back(static_cast<char>(enc));
    key.push_back(static_cast<char>(elem_ty->getIntegerBitWidth()));
    for (std::uint64_t u : units) {
        for (int shift = 0; shift < 64; shift += 8) {
            key.push_back(static_cast<char>((u >> shift) & 0xFF));
        }
    }
    if (auto it = _encoded_string_pool.find(key); it != _encoded_string_pool.end()) {
        return it->second;
    }

    auto* i32_ty = llvm::Type::getInt32Ty(llvm_ctx);
    auto* arr_ty = llvm::ArrayType::get(elem_ty, N);
    auto* struct_ty = llvm::StructType::get(llvm_ctx, {i32_ty, arr_ty}, /*isPacked=*/false);

    auto* size_const = llvm::ConstantInt::get(i32_ty, N, /*isSigned=*/false);
    std::vector<llvm::Constant*> elems;
    elems.reserve(N);
    for (std::uint64_t u : units) {
        elems.push_back(llvm::ConstantInt::get(elem_ty, u, /*isSigned=*/false));
    }
    auto* data_const = llvm::ConstantArray::get(arr_ty, elems);

    llvm::Constant* fields[] = {size_const, data_const};
    auto* init = llvm::ConstantStruct::get(struct_ty, fields);

    auto* gv = new llvm::GlobalVariable(
        *_module, struct_ty,
        /*isConstant=*/true,
        llvm::GlobalValue::PrivateLinkage,
        init, ".str.enc");
    gv->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);

    _encoded_string_pool[key] = gv;
    return gv;
}


std::shared_ptr<unresolved_type> context::create_unresolved(const name& type_id) {
    std::shared_ptr<unresolved_type> res{new unresolved_type(type_id)};
    // Mark as template parameter placeholder if the name matches any active scope
    if (!_template_param_scopes.empty()) {
        auto id_str = type_id.to_string();
        for (auto it = _template_param_scopes.rbegin(); it != _template_param_scopes.rend(); ++it) {
            if (it->count(id_str)) {
                res->_is_template_param_placeholder = true;
                break;
            }
        }
    }
    _unresolved.push_back(res);
    return res;
}

std::shared_ptr<unresolved_type> context::create_unresolved(name&& type_id) {
    std::shared_ptr<unresolved_type> res{new unresolved_type(type_id)};
    if (!_template_param_scopes.empty()) {
        auto id_str = type_id.to_string();
        for (auto it = _template_param_scopes.rbegin(); it != _template_param_scopes.rend(); ++it) {
            if (it->count(id_str)) {
                res->_is_template_param_placeholder = true;
                break;
            }
        }
    }
    _unresolved.push_back(res);
    return res;
}

void context::push_template_param_scope(const std::unordered_set<std::string>& param_names) {
    _template_param_scopes.push_back(param_names);
}

void context::pop_template_param_scope() {
    if (!_template_param_scopes.empty()) {
        _template_param_scopes.pop_back();
    }
}

void context::resolve_struct_type(std::shared_ptr<struct_type> st_type,
                                   std::unordered_set<struct_type*>& in_progress) {
    // Best-effort source location: the struct's own declaration name, when tracked.
    lex::opt_any_lexeme struct_lexeme;
    if (auto agg = st_type->get_struct()) {
        if (auto ast_ad = agg->get_ast_aggregate_decl()) struct_lexeme = lex::any_lexeme{ast_ad->name};
    }
    auto throw_context_error = [&struct_lexeme](unsigned int code, const std::string& msg) -> void {
        auto diag = k::log::diagnostic::make_error(code, msg);
        if (struct_lexeme) diag.at(*struct_lexeme);
        throw context_resolution_error(std::move(diag));
    };

    if (st_type->is_resolved()) {
        auto* existing = llvm::dyn_cast_or_null<llvm::StructType>(st_type->get_llvm_type());
        if (existing && !existing->isOpaque() && st_type->fields_size() > 0) {
            return;
        }
    }

    // Skip struct_types whose owning aggregate lives inside a template definition.
    // Their member variable types may contain unresolved template parameters (e.g. T)
    // that will only be substituted during template instantiation.
    if (auto agg = st_type->get_struct()) {
        for (auto p = agg->parent<element>(); p; p = p->parent<element>()) {
            if (auto parent_agg = std::dynamic_pointer_cast<const aggregate>(p)) {
                if (parent_agg->is_template()) {
                    return;
                }
            }
        }
    }

    // Cycle detection
    if (in_progress.count(st_type.get())) {
        throw_context_error(
            static_cast<unsigned int>(k::diag::structure_diag::ERR_STRUCT_RECURSIVE_FORBIDDEN),
            "Cyclic dependency between struct types while resolving '" + st_type->name() +
            "'. Recursive fields are only supported through '*', '!' and '?'.");
    }
    in_progress.insert(st_type.get());
    struct in_progress_guard {
        std::unordered_set<struct_type*>& set;
        struct_type* st;
        ~in_progress_guard() { set.erase(st); }
    } guard{in_progress, st_type.get()};

    // Create (or reuse) a forward-declared LLVM struct type first, so legal
    // recursive fields (ptr/owner/view to this or in-progress structs) can map
    // to a concrete LLVM pointer type before the final body is known.
    auto* llvm_struct = llvm::dyn_cast_or_null<llvm::StructType>(st_type->get_llvm_type());
    if (!llvm_struct) {
        // Always create a fresh LLVM StructType — do NOT use getTypeByName() here.
        // Multiple model struct_types can share the same short name (e.g. a locally
        // defined 'Retention' and an imported 'k::annotations::Retention'). Using
        // getTypeByName would pick up the wrong one, leading to mismatched bodies.
        // LLVM automatically suffixes the name to keep it unique.
        llvm_struct = llvm::StructType::create(llvm_context(), st_type->llvm_name());
        st_type->set_llvm_type({}, llvm_struct, nullptr);
    }

    enum class recursive_field_policy {
        none,
        allowed,   // pointer/owner/view chain to in-progress struct
        forbidden  // by-value, reference, link, drain chain to in-progress struct
    };

    auto build_forbidden_cycle_message = [](const std::string& owner_name,
                                            std::string_view field_name,
                                            const std::shared_ptr<type>& field_type,
                                            const std::string& dep_name) {
        std::string message =
            "Forbidden recursive indirection in struct '" + owner_name + "', field '" + std::string(field_name) +
            "' (type '" + (field_type ? field_type->to_string() : std::string{"<null>"}) +
            "') targeting in-progress struct '" + dep_name +
            "'. Allowed recursive indirections are '*', '!' and '?' only.";
        return message;
    };

    auto classify_recursive_policy = [](const std::shared_ptr<type>& field_type,
                                        const struct_type* dep_struct) -> recursive_field_policy {
        auto walk = field_type;
        bool saw_allowed_indirection = false;
        bool saw_forbidden_indirection = false;

        while (walk) {
            if (type::is_const(walk) || type::is_array(walk)) {
                walk = walk->get_subtype();
                continue;
            }
            if (type::is_pointer(walk) || type::is_owner(walk) || type::is_view(walk)) {
                saw_allowed_indirection = true;
                walk = walk->get_subtype();
                continue;
            }
            if (type::is_reference(walk) || type::is_link(walk) || type::is_drain(walk)) {
                saw_forbidden_indirection = true;
                walk = walk->get_subtype();
                continue;
            }

            auto st = std::dynamic_pointer_cast<struct_type>(walk);
            if (!st || st.get() != dep_struct) {
                // Some unresolved wrappers can still carry the target struct id.
                auto unresolved = std::dynamic_pointer_cast<unresolved_type>(walk);
                if (!unresolved) {
                    return recursive_field_policy::none;
                }
                const auto& type_id = unresolved->type_id();
                if (type_id.empty() || type_id.back() != dep_struct->name()) {
                    return recursive_field_policy::none;
                }
            }
            if (saw_forbidden_indirection || !saw_allowed_indirection) {
                return recursive_field_policy::forbidden;
            }
            return recursive_field_policy::allowed;
        }

        return recursive_field_policy::none;
    };

    auto resolve_dep_struct = [&](const std::shared_ptr<struct_type>& dep_st,
                                  const std::shared_ptr<type>& field_type,
                                  std::string_view field_name) {
        if (!dep_st) return;
        if (in_progress.count(dep_st.get())) {
            auto policy = classify_recursive_policy(field_type, dep_st.get());
            if (policy == recursive_field_policy::allowed) {
                return;
            }
            throw_context_error(
                static_cast<unsigned int>(k::diag::structure_diag::ERR_STRUCT_RECURSIVE_FORBIDDEN),
                build_forbidden_cycle_message(st_type->name(), field_name, field_type, dep_st->name()));
        }
        resolve_struct_type(dep_st, in_progress);
    };

    auto st = st_type->get_struct();
    if (!st) {
        // struct_type with no owning aggregate (e.g. union types) — skip field iteration.
        // The LLVM body has already been set externally (or will be set later).
        return;
    }
    std::vector<struct_type::field> fields;
    std::vector<llvm::Type*> types;

    // Iterate over _children in insertion order (not _vars which is alphabetically sorted).
    // This ensures __vptr__ (injected at position 0) is first, followed by __base_X__ fields
    // (injected before regular members), and then user-declared members in declaration order.
    for (auto& child : st->get_children()) {
        auto var = std::dynamic_pointer_cast<member_variable_definition>(child);
        if (!var) continue;
        std::string var_name = var->get_short_name();
        auto type = var->get_type();

        // Special case: synthetic vptr fields (injected by symbol_resolver_process_class)
        // have no type yet — represent them as opaque pointers at LLVM level.
        if (!type) {
            llvm::Type* ptr_ty = llvm::PointerType::get(llvm_context(), 0);
            fields.emplace_back(struct_type::field{fields.size(), var_name, std::weak_ptr<k::model::type>{}});
            types.push_back(ptr_ty);
            continue;
        }

        // For pointer/reference/owner/link/view types whose subtype is a struct_type,
        // resolve the underlying struct first so get_llvm_type() on the wrapper succeeds.
        // This handles the __parent__ field (reference to outer struct) and owner fields.
        auto effective_type = type;
        if (type::is_pointer(type) || type::is_reference(type) || type::is_drain(type)
            || type::is_owner(type) || type::is_link(type) || type::is_view(type)) {
            if (type::contains_unresolved(type)) {
                // The pointer/reference chain contains stale unresolved_type
                // wrappers.  Re-resolve the entire type to get a clean chain.
                auto res_type = resolve_type(type);
                if (!res_type || type::contains_unresolved(res_type)) {
                    // The pointee name is not known yet (e.g. an imported
                    // aggregate only bound by aggregate_type_resolver in a later
                    // pass). Defer the whole struct rather than recording a
                    // field whose type stays unresolved forever: once the LLVM
                    // body is set, resolve_struct_type early-returns and the
                    // stale field would never be refreshed.
                    return;
                }
                var->set_type(res_type);
                effective_type = res_type;
                // If the resolved type's leaf is a struct_type, resolve it.
                auto walk = res_type;
                while (walk) {
                    if (auto dep_st = std::dynamic_pointer_cast<struct_type>(walk)) {
                        resolve_dep_struct(dep_st, res_type, var_name);
                        break;
                    }
                    walk = walk->get_subtype();
                }
            } else {
                auto sub = type->get_subtype();
                if (sub) {
                    if (auto dep_st = std::dynamic_pointer_cast<struct_type>(sub)) {
                        resolve_dep_struct(dep_st, effective_type, var_name);
                    } else if (!sub->is_resolved()) {
                        // Try resolving the sub-type first
                        auto resolved_sub = resolve_type(sub);
                        if (resolved_sub) {
                            if (auto dep_st = std::dynamic_pointer_cast<struct_type>(resolved_sub)) {
                                resolve_dep_struct(dep_st, effective_type, var_name);
                            }
                        }
                    }
                }
                // The pointer/reference type is now implicitly resolved (subtype has LLVM type).
                effective_type = type;
            }
        } else if (!type->is_resolved() || type::contains_unresolved(type)) {
            // Not resolved, or contains stale unresolved_type wrappers that need
            // to be replaced with clean type chains.
            //
            // If the type is an unresolved template type (carries AST template args),
            // it should have been resolved by aggregate_type_resolver already.
            // If it hasn't, try resolve_type as a last resort; if still unresolved,
            // skip this struct — it will be resolved in a later pass.
            bool handled = false;
            if (auto unres = std::dynamic_pointer_cast<unresolved_type>(type)) {
                if (unres->has_template_args() && !unres->is_resolved()) {
                    // Try to resolve via the standard fallback
                    auto res_type = resolve_type(type);
                    if (res_type && type::is_resolved(res_type)) {
                        var->set_type(res_type);
                        effective_type = res_type;
                        // Walk through to find inner struct_type to resolve
                        auto walk = res_type;
                        while (walk) {
                            if (auto dep_st_type = std::dynamic_pointer_cast<struct_type>(walk)) {
                                resolve_dep_struct(dep_st_type, res_type, var_name);
                                break;
                            }
                            walk = walk->get_subtype();
                        }
                        handled = true;
                    } else {
                        // Still unresolved — bail out
                        return; // Will be resolved in a later pass
                    }
                }
            }
            if (!handled) {
            auto res_type = resolve_type(type);
            if (!res_type) {
                // Type not yet resolvable — defer to a later pass (e.g.
                // nested union types are only fully registered after
                // aggregate_type_resolver runs).
                return;
            }
            // If the resolved type is itself a struct_type not yet fully resolved,
            // recursively resolve it now (handles any declaration order).
            // Walk through wrapper types (const, view, array, pointer, etc.)
            // to find any inner struct_type that needs resolving.
            {
                auto walk = res_type;
                while (walk) {
                    if (auto dep_st_type = std::dynamic_pointer_cast<struct_type>(walk)) {
                        resolve_dep_struct(dep_st_type, res_type, var_name);
                        break;
                    }
                    walk = walk->get_subtype();
                }
            }
            var->set_type(res_type);
            effective_type = res_type;
            }
        } else if (auto dep_st_type = std::dynamic_pointer_cast<struct_type>(type)) {
            // Already a struct_type but may not have its LLVM type yet (e.g. forward reference).
            resolve_dep_struct(dep_st_type, type, var_name);
        }
        llvm::Type* member_llvm_type = get_llvm_type(effective_type);
        if (!member_llvm_type) {
            // All K addressers (pointer/reference/owner/link/view/drain) map to an
            // opaque pointer at the LLVM ABI level.  If the wrapper's subtype could
            // not be fully resolved here (e.g. a template-instantiated member whose
            // concrete pointee struct_type was not linked into the wrapper), still
            // emit an opaque pointer so the LLVM struct layout stays valid instead
            // of pushing a null element (which crashes LLVM's StructLayout).
            if (type::is_pointer(effective_type) || type::is_reference(effective_type)
                || type::is_owner(effective_type) || type::is_link(effective_type)
                || type::is_view(effective_type) || type::is_drain(effective_type)) {
                member_llvm_type = llvm::PointerType::get(llvm_context(), 0);
            } else {
                // Non-addresser member type is still unresolved — defer the whole
                // struct to a later resolution pass rather than emit a broken body.
                return;
            }
        }
        fields.emplace_back(fields.size(), var_name, effective_type);
        types.push_back(member_llvm_type);
    }

    if (llvm_struct->isOpaque()) {
        llvm_struct->setBody(llvm::ArrayRef<llvm::Type*>(types));
    }
    auto default_const_value = llvm::ConstantAggregateZero::get(llvm_struct);
    st_type->set_llvm_type(std::move(fields), llvm_struct, default_const_value);

}

void context::resolve_types() {
    // Note: primitive types (and derivative) are always resolved.
    // Note: references, pointers and arrays depend on only from their subtypes.

    // Resolve structures in dependency order (recursive, handles any declaration order).
    std::unordered_set<struct_type*> in_progress;
    for (auto& [st_name, st_type] : _struct_types) {
        // Skip struct_types whose owning aggregate lives inside a template definition.
        if (auto agg = st_type->get_struct()) {
            bool inside_template = false;
            for (auto p = agg->parent<element>(); p; p = p->parent<element>()) {
                if (auto parent_agg = std::dynamic_pointer_cast<const aggregate>(p)) {
                    if (parent_agg->is_template()) {
                        inside_template = true;
                        break;
                    }
                }
            }
            if (inside_template) continue;
        }
        resolve_struct_type(st_type, in_progress);
    }
}

void context::rebuild_instantiation_layouts() {
    // Collect class/interface template-instantiation struct types and detect
    // whether any is stale: its owning aggregate carries a synthetic field
    // (__vptr__/__vbptr_X__/__vbase_X__) that is absent from the struct_type's
    // materialised field list (its LLVM body was frozen before that field was
    // injected). See the header doc for the ordering scenario that causes this.
    std::vector<std::shared_ptr<struct_type>> instances;
    for (auto& [name, st] : _struct_types) {
        auto agg = st->get_struct();
        if (!agg || !agg->is_instantiation()) continue;
        if (!(agg->is_class() || agg->is_interface())) continue;
        instances.push_back(st);
    }

    // Virtual edges can be promoted after an instance was first laid out.
    // Discover its collectors before checking whether the LLVM body is stale.
    for (auto& st : instances) {
        template_instantiator::ensure_virtual_base_layout_fields(st->get_struct());
    }
    for (auto& st : instances) {
        template_instantiator::ensure_virtual_base_layout_fields(st->get_struct());
    }

    bool any_stale = false;
    for (auto& st : instances) {
        auto agg = st->get_struct();
        // Imported specializations retain their producer's KDI layout and
        // cannot be repaired by rebuilding consumer-side LLVM types.
        if (agg->is_imported()) continue;
        // Recursive template bases can be laid out before their vtables are
        // built. A later injected vptr must not alias the first inline base.
        auto* llvm_st = llvm::dyn_cast_or_null<llvm::StructType>(st->get_llvm_type());
        if (llvm_st && !llvm_st->isOpaque()
            && agg->variables().count("__vptr__") && !st->get_member("__vptr__")) {
            any_stale = true;
        }
        // Stale if the aggregate declares a virtual base whose __vbptr_X__ field is
        // absent from the materialised struct_type, or is the collector for a
        // transitively-virtual base whose __vbase_X__ storage is absent — i.e. the
        // body was frozen before the base sub-object field was injected.
        for (auto& bs : agg->get_bases()) {
            if (bs.base && bs.is_virtual
                && !st->get_member("__vbptr_" + bs.base->get_short_name() + "__")) {
                any_stale = true;
            }
        }
        for (auto& vbase : agg->get_all_virtual_base_structs()) {
            const std::string vbase_name = "__vbase_" + vbase->get_short_name() + "__";
            // Only a mismatch matters: the aggregate has the field but the frozen
            // struct_type does not (collector storage injected after materialisation).
            if (agg->variables().count(vbase_name) && !st->get_member(vbase_name)) {
                any_stale = true;
            }
        }
    }
    if (!any_stale) return;

    // Give a fresh opaque LLVM struct type to EVERY local (non-imported)
    // materialised struct type — not just the instantiations. A non-instance user
    // class can embed an instantiation BY VALUE (e.g. a user transform-stream class
    // embedding OneToManyTransformInputStream<..>); if only the instantiation were
    // rebuilt, the embedder would keep referencing the instantiation's stale LLVM
    // type and its layout would silently mismatch. Re-resolving them all together
    // keeps every by-value reference coherent. Imported types keep their KDI body;
    // template-internal (still-opaque) types are left untouched.
    std::vector<std::shared_ptr<struct_type>> to_rebuild;
    for (auto& [name, st] : _struct_types) {
        auto agg = st->get_struct();
        if (!agg) continue;
        if (std::dynamic_pointer_cast<imported_aggregate>(agg)) continue;
        auto* cur = llvm::dyn_cast_or_null<llvm::StructType>(st->get_llvm_type());
        if (!cur || cur->isOpaque()) continue; // not materialised (e.g. inside a template)
        to_rebuild.push_back(st);
    }
    for (auto& st : to_rebuild) {
        // Release the current LLVM type's name so the fresh type can claim it
        // without LLVM appending a ".N" suffix.  A released StructType is
        // anonymous but still valid; the model struct_type immediately gets a
        // new LLVM type bound below, so there is no window where the old type
        // is referenced again.
        if (auto* cur = llvm::dyn_cast_or_null<llvm::StructType>(st->get_llvm_type())) {
            cur->setName("");   // make it anonymous, freeing the name in *_context
        }
        auto* fresh = llvm::StructType::create(llvm_context(), st->llvm_name());
        st->set_llvm_type({}, fresh, nullptr);
    }
    std::unordered_set<struct_type*> in_progress;
    for (auto& st : to_rebuild) {
        resolve_struct_type(st, in_progress);
    }
}

void context::init_module(const std::string& module_name) {
    _module = std::make_unique<llvm::Module>(module_name, *_context);
}

// Exported aggregates may bundle the callable layout among their own
// definitions; a second definition makes LLVM reject the whole module and
// leaves every type referenced before the failure opaque.
static std::string kdi_import_ir(const char* title, const std::string& definitions) {
    static constexpr std::string_view callable_def = "%__k.callable = type { ptr, ptr }";
    const bool bundled = definitions.starts_with(callable_def)
        || definitions.find(std::string("\n") + std::string(callable_def)) != std::string::npos;
    std::string ir = std::string("; ") + title + "\n";
    if (!bundled) ir += std::string(callable_def) + "\n";
    ir += definitions;
    ir += '\n';
    return ir;
}

// ---------------------------------------------------------------------------
// intern_llvm_struct_from_def
// ---------------------------------------------------------------------------
// Parse a snippet like  '%Counter = type { ptr, %ICounter, i32 }'
// using the current LLVMContext.  Return the StructType* identified by the
// given type name, or nullptr on failure.
//
// Implementation: wrap the snippet in a minimal IR module text, parse it,
// then import the named StructType into _module (if not already present).
llvm::StructType*
context::intern_llvm_struct_from_def(const std::string& llvm_def,
                                     const std::string& type_name)
{
    if (llvm_def.empty()) return nullptr;

    std::string actual_name = type_name;
    if (llvm_def.size() > 1 && llvm_def[0] == '%') {
        auto eq = llvm_def.find(" =");
        if (eq != std::string::npos) {
            actual_name = llvm_def.substr(1, eq - 1);
            if (actual_name.size() >= 2 && actual_name.front() == '"' && actual_name.back() == '"') {
                actual_name = actual_name.substr(1, actual_name.size() - 2);
            }
        }
    }

    if (actual_name.empty()) return nullptr;

    // If already interned in this LLVMContext and NOT opaque, return directly.
    // If opaque (a forward-reference created when another type referenced this one
    // before it was fully defined), fall through to parse the body.
    if (auto* existing = llvm::StructType::getTypeByName(*_context, actual_name)) {
        if (!existing->isOpaque()) return existing;
        // Fall through: need to set the body of this opaque type.
    }

    // Parse the snippet via a minimal IR module sharing *_context so that
    // all named struct types are interned into the same context.
    std::string ir = kdi_import_ir("KDI import", llvm_def);
    llvm::SMDiagnostic diag;
    auto buf = llvm::MemoryBuffer::getMemBuffer(ir, "<kdi-struct-def>");
    auto tmp = llvm::parseIR(buf->getMemBufferRef(), diag, *_context);
    if (!tmp) {
        // Parsing failed — create an opaque placeholder (or return existing opaque).
        auto* existing = llvm::StructType::getTypeByName(*_context, actual_name);
        return existing ? existing : llvm::StructType::create(*_context, actual_name);
    }

    // The named StructType is now interned in *_context (shared with _module).
    return llvm::StructType::getTypeByName(*_context, actual_name);
}

// ---------------------------------------------------------------------------
// intern_all_llvm_struct_defs
// ---------------------------------------------------------------------------
// Parse all type definitions contained in @p combined_ir in a single LLVM IR
// module so that forward-references between types (e.g. base/derived pairs)
// are resolved immediately.  All named StructTypes are therefore available in
// *_context after this call with their full bodies — no opaque placeholders
// will be left behind.
//
// This is the preferred way to import struct types from KDI files.
// intern_llvm_struct_from_def() can still be used afterwards for individual
// types that are not yet known (it will find them already interned if they
// appear in the combined blob).
void context::intern_all_llvm_struct_defs(const std::string& combined_ir) {
    if (combined_ir.empty()) return;

    std::string ir = kdi_import_ir("KDI combined import", combined_ir);
    llvm::SMDiagnostic diag;
    auto buf = llvm::MemoryBuffer::getMemBuffer(ir, "<kdi-combined-defs>");
    // parseIR uses *_context, so all named StructTypes are interned into it.
    auto tmp = llvm::parseIR(buf->getMemBufferRef(), diag, *_context);
    // We do not need the temporary module — the types are now in *_context.
    // A rejected blob leaves the types parsed so far with forward-referenced
    // opaque members: fail instead of producing unsized layouts later.
    if (!tmp) {
        throw std::runtime_error("invalid imported LLVM type definitions (line "
                                 + std::to_string(diag.getLineNo()) + "): "
                                 + diag.getMessage().str());
    }
}

void context::attach_llvm_struct_type(std::shared_ptr<struct_type> st_type,
                                      llvm::StructType* llvm_st)
{
    if (!st_type || !llvm_st) return;
    auto* default_const = llvm::ConstantAggregateZero::get(llvm_st);
    std::vector<struct_type::field> no_fields;
    st_type->set_llvm_type(std::move(no_fields), llvm_st, default_const);
}

void context::attach_llvm_struct_type(std::shared_ptr<struct_type> st_type,
                                      llvm::StructType* llvm_st,
                                      std::vector<struct_type::field> named_fields)
{
    if (!st_type || !llvm_st) return;
    auto* default_const = llvm::ConstantAggregateZero::get(llvm_st);
    st_type->set_llvm_type(std::move(named_fields), llvm_st, default_const);
}

llvm::Function*
context::declare_llvm_function_from_def(const std::string& llvm_def,
                                        const std::string& mangled_name,
                                        bool native)
{
    if (llvm_def.empty() || mangled_name.empty()) return nullptr;
    if (!_module) return nullptr;

    // Typed ABI attributes (sret/byval) need the same named layouts as their
    // source declarations, not opaque forward references in a new IR snippet.
    std::string definitions;
    llvm::raw_string_ostream definitions_stream(definitions);
    std::unordered_set<std::string> declared_types;
    std::unordered_set<llvm::Type*> emitted_types;
    std::function<void(llvm::Type*)> emit_type = [&](llvm::Type* type) {
        if (!emitted_types.insert(type).second) return;
        for (auto* subtype : type->subtypes()) emit_type(subtype);
        if (auto* structure = llvm::dyn_cast<llvm::StructType>(type);
            structure && structure->hasName()
            && !declared_types.contains(structure->getName().str())) {
            structure->print(definitions_stream);
            definitions_stream << '\n';
        }
    };
    llvm::SMDiagnostic diag;
    llvm::SourceMgr sources;
    sources.AddNewSourceBuffer(llvm::MemoryBuffer::getMemBuffer(llvm_def), llvm::SMLoc());
    llvm::LLLexer lexer(sources.getMemoryBuffer(sources.getMainFileID())->getBuffer(),
        sources, diag, *_context);
    std::vector<std::string> referenced_names;
    std::string previous_local;
    for (auto token = lexer.Lex(); token != llvm::lltok::Eof; token = lexer.Lex()) {
        if (token == llvm::lltok::Error) return nullptr;
        if (token == llvm::lltok::equal && !previous_local.empty())
            declared_types.insert(previous_local);
        previous_local.clear();
        if (token == llvm::lltok::LocalVar) {
            previous_local = lexer.getStrVal();
            referenced_names.push_back(previous_local);
        }
    }
    for (const auto& name : referenced_names) {
        if (auto* structure = llvm::StructType::getTypeByName(*_context, name))
            emit_type(structure);
    }
    definitions_stream.flush();

    // Recover the original names of types parsed in this snippet: the parser
    // can create suffixed opaque types even in a shared LLVMContext.
    std::string ir = "; KDI import\n" + definitions + llvm_def + "\n";
    auto buf = llvm::MemoryBuffer::getMemBuffer(ir, "<kdi-fn-def>");
    llvm::SlotMapping slots;
    auto tmp = llvm::parseAssembly(buf->getMemBufferRef(), diag, *_context, &slots);
    if (!tmp) return nullptr;

    auto* tmpFn = tmp->getFunction(mangled_name);
    if (!tmpFn) return nullptr;

    if (native) {
        if (!tmpFn->isDeclaration())
            throw std::runtime_error("native symbol '" + mangled_name + "' is not a declaration");
        if (tmpFn->getCallingConv() != llvm::CallingConv::C)
            throw std::runtime_error("native symbol '" + mangled_name + "' does not use the C calling convention");
        if (tmpFn->getAttributes().hasFnAttrs() || tmpFn->getAttributes().hasRetAttrs())
            throw std::runtime_error("native symbol '" + mangled_name + "' has unsupported LLVM attributes");
        for (unsigned i = 0; i < tmpFn->arg_size(); ++i) {
            if (tmpFn->getAttributes().hasParamAttrs(i))
                throw std::runtime_error("native symbol '" + mangled_name + "' has unsupported LLVM parameter attributes");
        }
    }

    std::unordered_map<llvm::Type*, llvm::Type*> named_types;
    for (const auto& entry : slots.NamedTypes) {
        if (auto* canonical = llvm::StructType::getTypeByName(*_context, entry.getKey()))
            named_types[entry.getValue()] = canonical;
    }
    std::function<llvm::Type*(llvm::Type*)> import_type = [&](llvm::Type* type) -> llvm::Type* {
        if (auto found = named_types.find(type); found != named_types.end()) return found->second;
        if (auto* array = llvm::dyn_cast<llvm::ArrayType>(type))
            return llvm::ArrayType::get(import_type(array->getElementType()), array->getNumElements());
        if (auto* structure = llvm::dyn_cast<llvm::StructType>(type);
            structure && structure->isLiteral()) {
            std::vector<llvm::Type*> fields;
            for (auto* field : structure->elements()) fields.push_back(import_type(field));
            return llvm::StructType::get(*_context, fields, structure->isPacked());
        }
        return type;
    };
    std::vector<llvm::Type*> parameters;
    for (auto* parameter : tmpFn->getFunctionType()->params())
        parameters.push_back(import_type(parameter));
    auto* function_type = llvm::FunctionType::get(
        import_type(tmpFn->getReturnType()), parameters, tmpFn->isVarArg());
    auto attributes = tmpFn->getAttributes();
    for (unsigned index = 0; index < tmpFn->arg_size(); ++index) {
        for (auto attribute : tmpFn->getAttributes().getParamAttrs(index)) {
            if (attribute.isTypeAttribute()) {
                attributes = attributes.replaceAttributeTypeAtIndex(*_context,
                    index + llvm::AttributeList::FirstArgIndex, attribute.getKindAsEnum(),
                    import_type(attribute.getValueAsType()));
            }
        }
    }
    if (native) {
        if (auto* named = _module->getNamedValue(mangled_name)) {
            auto* existing = llvm::dyn_cast<llvm::Function>(named);
            if (!existing || existing->getFunctionType() != function_type
                || existing->getCallingConv() != tmpFn->getCallingConv()
                || existing->getAttributes() != attributes)
                throw std::runtime_error("native symbol '" + mangled_name + "' has incompatible LLVM declarations");
            return existing;
        }
    } else if (auto* existing = _module->getFunction(mangled_name)) {
        if (existing->getFunctionType() != function_type
            || existing->getCallingConv() != tmpFn->getCallingConv()
            || existing->getAttributes() != attributes) return nullptr;
        return existing;
    }

    auto* fn = llvm::Function::Create(
        function_type,
        llvm::GlobalValue::ExternalLinkage,
        mangled_name,
        *_module);
    fn->setAttributes(attributes);
    fn->setCallingConv(tmpFn->getCallingConv());
    return fn;
}

std::shared_ptr<alias_type> context::create_alias_type(const std::shared_ptr<alias_definition>& alias,
                                                       const std::shared_ptr<type>& underlying) {
    if (!alias || !underlying) return nullptr;

    auto it = _alias_types.find(alias.get());
    if (it != _alias_types.end()) {
        it->second->set_underlying(underlying);
        return it->second;
    }

    auto at = std::shared_ptr<alias_type>(new alias_type(alias, underlying, alias->get_short_name()));
    _alias_types[alias.get()] = at;
    return at;
}

std::shared_ptr<alias_type> context::create_template_alias_type(const std::shared_ptr<alias_definition>& alias,
                                                                 const std::shared_ptr<type>& underlying,
                                                                 const std::string& args_key,
                                                                 const std::string& display_name,
                                                                 const std::vector<std::shared_ptr<type>>& arguments) {
    if (!alias || !underlying) return nullptr;

    if (auto existing = alias->get_tpl_alias_type(args_key)) {
        existing->set_underlying(underlying);
        existing->_template_arguments = arguments;
        return existing;
    }

    auto at = std::shared_ptr<alias_type>(new alias_type(alias, underlying, display_name));
    at->_template_arguments = arguments;
    alias->set_tpl_alias_type(args_key, at);
    return at;
}


llvm::StructType* context::get_or_create_callable_llvm_type() {
    if (!_callable_llvm_type) {
        _callable_llvm_type = llvm::StructType::create(**this, "__k.callable");
        _callable_llvm_type->setBody({llvm::PointerType::get(**this, 0),
                                      llvm::PointerType::get(**this, 0)}, /*isPacked=*/false);
    }
    return _callable_llvm_type;
}

namespace {
/** Build the nominal interning key of a callable prototype. */
std::string callable_intern_key(const std::shared_ptr<type>& ret,
                                const std::vector<std::shared_ptr<type>>& params,
                                callable_type::addresser addr,
                                const std::vector<std::shared_ptr<type>>& throws) {
    std::ostringstream stm;
    stm << static_cast<int>(addr) << '#' << static_cast<const void*>(ret.get()) << '(';
    for (const auto& p : params) stm << static_cast<const void*>(p.get()) << ',';
    stm << ")T";
    for (const auto& t : throws) stm << static_cast<const void*>(t.get()) << ',';
    return stm.str();
}
} // anonymous namespace

std::shared_ptr<callable_type> context::get_callable_type(
    const std::shared_ptr<type>& ret,
    const std::vector<std::shared_ptr<type>>& params,
    callable_type::addresser addr,
    const std::vector<std::shared_ptr<type>>& throws)
{
    const std::string key = callable_intern_key(ret, params, addr, throws);
    auto it = _callable_types.find(key);
    if (it != _callable_types.end()) return it->second;

    auto ct = std::shared_ptr<callable_type>(
        new callable_type(ret, params, addr, get_or_create_callable_llvm_type()));
    ct->set_throws(throws);
    _callable_types.emplace(key, ct);
    return ct;
}

std::shared_ptr<callable_type> context::readdress(
    const std::shared_ptr<callable_type>& callable,
    callable_type::addresser addr)
{
    if (!callable) return {};
    if (callable->get_addresser() == addr) return callable;
    return get_callable_type(callable->get_return_type(),
                             callable->get_parameter_types(),
                             addr,
                             callable->get_throws());
}

llvm::Function* context::lookup_llvm_function(const std::shared_ptr<function>& func) const {
    if (!func) return nullptr;
    auto it = _functions.find(func);
    if (it != _functions.end()) return it->second;
    if (!func->get_mangled_name().empty() && _module) {
        return _module->getFunction(func->get_mangled_name());
    }
    return nullptr;
}

llvm::Function* context::lookup_body_llvm_function(const std::shared_ptr<function>& func) const {
    // An abstract slot has no body to link against (it may still have an imported declaration).
    if (func && func->is_abstract_func()) return nullptr;
    if (func && func->is_deleted()) return registered_llvm_function(func);
    return lookup_llvm_function(func);
}


std::shared_ptr<type> context::resolve_type(const std::shared_ptr<type>& t) {
    if (!t) return nullptr;
    // An indirection applied to a name that turns out to denote a callable
    // re-addresses it instead of wrapping it (see collapse_callable_addresser).
    return collapse_callable_addresser(resolve_type_uncollapsed(t));
}

std::shared_ptr<type> context::resolve_type_uncollapsed(const std::shared_ptr<type>& type) {
    if (!type) return nullptr;
    if (type->is_resolved() && !type::contains_unresolved(type)) {
        return type;
    }
    // A resolved unresolved_type: return the target directly.
    if (auto unres = std::dynamic_pointer_cast<unresolved_type>(type)) {
        auto res = unres->get_resolved();
        if (res) return res;
    }
    if (type::is_const(type)) {
        // const_type wrapping an unresolved inner type (e.g. const(unresolved(Point)))
        auto res = resolve_type(type->get_subtype());
        if (!res) {
            return nullptr;
        } else {
            return res->get_const();
        }
    } else if (type::is_pointer(type)) {
        auto res = resolve_type(type->get_subtype());
        if (!res) {
            return nullptr;
        } else {
            // Unsized arrays are canonicalised to ref<array<T>> by the array branch
            // of resolve_type, but inside a pointer we want pointer(array(T)), not
            // pointer(ref<array<T>>).  Unwrap the spurious reference layer.
            if (auto ref = std::dynamic_pointer_cast<reference_type>(res)) {
                if (auto arr = std::dynamic_pointer_cast<array_type>(ref->get_subtype())) {
                    if (!arr->is_sized()) {
                        res = arr;
                    }
                }
            }
            return res->get_pointer();
        }
    } else if (type::is_reference(type)) {
        auto res = resolve_type(type->get_subtype());
        if (!res) {
            return nullptr;
        } else {
            // Unsized arrays are canonicalised to ref<array<T>> by the array branch
            // of resolve_type.  When the outer type is already a reference, the
            // canonicalisation has already provided the reference we need — return as-is
            // to avoid a spurious double-reference.
            if (auto ref = std::dynamic_pointer_cast<reference_type>(res)) {
                if (auto arr = std::dynamic_pointer_cast<array_type>(ref->get_subtype())) {
                    if (!arr->is_sized()) {
                        return res;
                    }
                }
            }
            return res->get_reference();
        }
    } else if (type::is_link(type)) {
        auto res = resolve_type(type->get_subtype());
        if (!res) {
            return nullptr;
        } else {
            // Unsized arrays are canonicalised to ref<array<T>> by the array branch
            // of resolve_type, but inside a link we want link(array(T)), not
            // link(ref<array<T>>).  Unwrap the spurious reference layer.
            if (auto ref = std::dynamic_pointer_cast<reference_type>(res)) {
                if (auto arr = std::dynamic_pointer_cast<array_type>(ref->get_subtype())) {
                    if (!arr->is_sized()) {
                        res = arr;
                    }
                }
            }
            return res->get_link();
        }
    } else if (type::is_view(type)) {
        auto res = resolve_type(type->get_subtype());
        if (!res) {
            return nullptr;
        } else {
            // Unsized arrays are canonicalised to ref<array<T>> by the array branch
            // of resolve_type, but inside a view we want view(array(T)), not
            // view(ref<array<T>>).  Unwrap the spurious reference layer.
            if (auto ref = std::dynamic_pointer_cast<reference_type>(res)) {
                if (auto arr = std::dynamic_pointer_cast<array_type>(ref->get_subtype())) {
                    if (!arr->is_sized()) {
                        res = arr;
                    }
                }
            }
            return res->get_view();
        }
    } else if (type::is_owner(type)) {
        auto res = resolve_type(type->get_subtype());
        if (!res) {
            return nullptr;
        } else {
            // Unsized arrays are canonicalised to ref<array<T>> by the array branch
            // of resolve_type, but inside an owner we want owner(array(T)), not
            // owner(ref<array<T>>).  Unwrap the spurious reference layer.
            if (auto ref = std::dynamic_pointer_cast<reference_type>(res)) {
                if (auto arr = std::dynamic_pointer_cast<array_type>(ref->get_subtype())) {
                    if (!arr->is_sized()) {
                        res = arr;
                    }
                }
            }
            return res->get_owner();
        }
    } else if (type::is_drain(type)) {
        auto res = resolve_type(type->get_subtype());
        if (!res) {
            return nullptr;
        } else {
            return res->get_drain();
        }
    } else if (type::is_array(type)) {
        auto res = resolve_type(type->get_subtype());
        if (!res) {
            return nullptr;
        } else {
            if (type::is_sized_array(type)) {
                auto sized_arr = std::dynamic_pointer_cast<sized_array_type>(type);
                return res->get_array(sized_arr->get_size());
            } else {
                // Unsized array: canonicalise to ref<array<T>> (same as int[]&)
                return res->get_array()->get_reference();
            }
        }
    } else if (auto unres = std::dynamic_pointer_cast<unresolved_type>(type)) {
        auto res = unres->get_resolved();
        if (res) {
            return res;
        } else {
            // Template parameter placeholders (e.g. "T" inside a template definition)
            // are expected to remain unresolved until instantiation — no diagnostic.
            if (unres->is_template_param_placeholder()) {
                return nullptr;
            }
            // Types with AST template args (e.g. "Box<int>") are handled by the
            // resolver's template instantiation path — no diagnostic here.
            if (unres->has_template_args()) {
                return nullptr;
            }
            if (unres->get_definition_namespace()) {
                // Imported template references require lexical lookup, not the
                // context's short-name registry.
                return nullptr;
            }
            auto resolved_type = from_string(unres->type_id().to_string());
            // If from_string returned a struct_type, accept it even if its LLVM type is not
            // yet generated: resolve_struct_type will handle the LLVM materialisation
            // recursively. An unresolved_type remaining means the name was truly unknown.
            if (std::dynamic_pointer_cast<struct_type>(resolved_type)) {
                unres->resolve(resolved_type);
                return resolved_type;
            }
            // Similarly, if it resolved to an enum_type, accept it.
            if (std::dynamic_pointer_cast<enum_type>(resolved_type)) {
                unres->resolve(resolved_type);
                return resolved_type;
            }
            if (!resolved_type->is_resolved()) {
                // The type name is truly unknown — return nullptr.
                // Proper error diagnostics are emitted by the resolver passes.
                return nullptr;
            } else {
                unres->resolve(resolved_type);
                return resolved_type;
            }
        }
    } else if (auto st_type = std::dynamic_pointer_cast<struct_type>(type)) {
        // Already a struct_type (possibly not yet LLVM-resolved) — return it as-is.
        // The LLVM type will be set when resolve_struct_type runs.
        return st_type;
    } else {
        // Unknown type
        return nullptr;
    }
}

} // namespace k::model
