/*
 * K Language compiler — libkdi
 *
 * Copyright 2026 Emilien Kia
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

#ifndef LIBKDI_AGGREGATES_HPP
#define LIBKDI_AGGREGATES_HPP

/**
 * @file kdi_aggregates.hpp
 *
 * KDI aggregate (struct / class / interface) DTOs.
 *
 * The layout section of each aggregate exports ALL LLVM fields in index order,
 * including synthetic compiler fields (vptrs, base sub-objects, …).
 * Private member variables are collapsed into opaque_block entries that only
 * expose their cumulative bit-size — implementation details remain hidden.
 */

#include "kdi_types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace kdi {

struct kdi_function;
struct kdi_aggregate;

/** An applied annotation preserved as canonical K source for cross-module import. */
struct kdi_annotation {
    std::string name;
    std::string source;
};

// ─────────────────────────────────────────────────────────────────────────────
// Documentation DTOs
// ─────────────────────────────────────────────────────────────────────────────

struct kdi_doc_block {
    std::string brief;
    std::string description;
};

struct kdi_doc_param {
    std::string name;
    std::string description;
};

struct kdi_doc_throws {
    std::string type_name;
    std::string description;
};

struct kdi_doc_template_param {
    std::string name;
    std::string description;
};

struct kdi_doc_tag {
    std::string tag;
    std::string value;
};

struct kdi_doc_function : public kdi_doc_block {
    std::vector<kdi_doc_param> params;
    std::optional<std::string> returns;
    std::vector<kdi_doc_throws> throws;
    std::vector<kdi_doc_template_param> template_params;
    std::vector<kdi_doc_tag> tags;
};

// ─────────────────────────────────────────────────────────────────────────────
// Template data DTOs
// ─────────────────────────────────────────────────────────────────────────────

/**
 * A single template parameter descriptor (for KDI export of template definitions).
 *
 * For type parameters:  kind is "typename"/"struct"/"class"/"interface".
 * For value parameters: kind is "value", and value_type holds the explicit type.
 */
struct kdi_template_param {
    std::string kind;          ///< "typename", "struct", "class", "interface", "value"
    std::string name;          ///< parameter name (e.g. "T", "N")
    std::optional<kdi_type> constraint_type;  ///< base-type constraint (type params)
    std::optional<kdi_type> default_type;     ///< default type (type params)
    std::optional<kdi_type> value_type;       ///< explicit type for value params
    // Note: default_value for value params is stored as a string representation
    // to avoid complex variant serialization.  The importing compiler re-parses it.
    std::optional<std::string> default_value; ///< default value literal (value params)
};

/**
 * A concrete template argument used at an instantiation site.
 *
 * Exactly one of type_arg / value_arg is set:
 * - type_arg for type arguments (e.g. "int" in Pair<int>)
 * - value_arg for value arguments (e.g. "10" in Array<int, 10>), stored as string
 */
struct kdi_template_arg {
    std::optional<kdi_type>   type_arg;   ///< type argument (if type param)
    std::optional<std::string> value_arg;  ///< value argument as string (if value param)
    std::optional<kdi_type>   value_type;  ///< type of the value argument (if value param)
};

/**
 * Template origin metadata for a concrete instantiation.
 * Records which template definition produced this entity and with which arguments.
 */
struct kdi_template_origin {
    std::string base_name;    ///< original template short name (e.g. "Pair")
    std::string base_fq_name; ///< original template fully-qualified name (e.g. "containers::Pair")
    std::vector<kdi_template_arg> args; ///< concrete arguments used for this instantiation
};

/**
 * A complete template definition exported for cross-module re-instantiation.
 *
 * Contains the template parameter descriptors and the raw K source text of the
 * declaration so that an importing compiler can re-parse and re-instantiate it
 * locally with new type arguments.
 */
struct kdi_template_def {
    std::string name;          ///< short name (e.g. "Pair")
    std::string fq_name;       ///< fully-qualified name (e.g. "containers::Pair")
    std::string entity_kind;   ///< "struct", "class", "interface", "function"
    std::string visibility;    ///< "public" or "protected"
    bool is_generic = false;   ///< true for `generic<...>` declarations
    /**
     * True origin module namespace of a **re-exported** template, normalised
     * (no leading "::"), e.g. "k" for `::k::Optional`.
     *
     * Empty when the template is owned by the module that produced this KDI.
     *
     * A library that imports another module's template (e.g. `k::Optional`) and
     * uses it re-homes that template under its own namespace, which loses the true
     * origin. Recording it here lets a downstream importer tag the template with
     * its real origin, so every module that instantiates it synthesises the *same*
     * origin-absolute symbol (`::k::Optional<int>`) and the COMDAT dedup works
     * across a transitive diamond (A and B both import k; C imports A and B).
     */
    std::string origin_module;
    /**
     * For a member function template of a (non-template) aggregate: the fully-qualified
     * name of the hosting aggregate (e.g. "app::Registry"). Empty for a namespace-level
     * template. Classic member templates carry source; generic methods carry
     * a signature only and link against the host's erased synthesis.
     */
    std::string host_fq_name;
    std::vector<kdi_template_param> params; ///< template parameter descriptors
    std::string source;        ///< raw K source text (full declaration + body)
    std::shared_ptr<kdi_aggregate> aggregate_signature; ///< template declaration signature for aggregates
    std::shared_ptr<kdi_function>  function_signature;  ///< template declaration signature for free functions
};

// ─────────────────────────────────────────────────────────────────────────────
// Visibility
// ─────────────────────────────────────────────────────────────────────────────

enum class kdi_visibility : uint8_t {
    public_,
    protected_,
};

// ─────────────────────────────────────────────────────────────────────────────
// Parameter & variable
// ─────────────────────────────────────────────────────────────────────────────

struct kdi_param {
    std::string name;
    kdi_type    type;
    bool        is_varargs = false;  ///< True if declared with '...' (informational)
    std::optional<std::string> default_source; ///< K expression evaluated in the declaration's scope.
    bool        is_ffi_cstring = false; ///< Native CString parameter contract.
};

struct kdi_variable {
    std::string    name;
    std::string    fq_name;
    kdi_visibility visibility      = kdi_visibility::public_;
    kdi_type       type;
    bool           is_const        = false;
    bool           is_thread_local = false;
    std::string    mangled_name;
    std::optional<kdi_doc_block> doc;
};

// ─────────────────────────────────────────────────────────────────────────────
// Function / method
// ─────────────────────────────────────────────────────────────────────────────

/** Global or namespace-level function. */
struct kdi_function {
    std::string              name;
    std::string              fq_name;
    kdi_visibility           visibility   = kdi_visibility::public_;
    bool                     is_static    = false;
    bool                     is_operator  = false;
    kdi_type                 return_type;
    std::vector<kdi_param>   params;
    std::string              mangled_name;
    /// LLVM IR prototype for this function, e.g. "declare i32 @_ZN3foo3barEi(i32)".
    /// Used by importing compilers to reconstruct the exact LLVM Function declaration
    /// without re-deriving the ABI from the KDI type descriptors.
    std::string              llvm_def;
    /// Template origin metadata (set only for concrete template instantiations).
    std::optional<kdi_template_origin> template_origin;
    /// Exception types this function may throw (empty = noexcept).
    std::vector<kdi_type>    throws_spec;
    std::optional<kdi_doc_function> doc;
    bool                     is_extern = false; ///< Native C declaration, not a K ABI function.
    std::optional<kdi_redirect_target> redirect_target;
};

/** Member method. */
struct kdi_method {
    std::string              name;
    std::string              fq_name;
    kdi_visibility           visibility      = kdi_visibility::public_;
    bool                     is_static       = false;
    bool                     is_const_member = false;
    bool                     is_virtual      = false;
    bool                     is_abstract     = false;
    bool                     is_final        = false;
    bool                     is_operator     = false;
    bool                     is_deleted      = false;
    bool                     is_private      = false; ///< Private deleted declaration metadata.
    int32_t                  vtable_slot     = -1;   ///< -1 = not virtual
    kdi_type                 return_type;
    std::vector<kdi_param>   params;                 ///< excluding 'this'
    std::string              mangled_name;
    /// LLVM IR prototype (with implicit 'this' pointer as first arg), e.g.
    /// "declare i32 @_ZN3ns5Adder3addEi(%struct.ns.Adder* %this, i32)".
    std::string              llvm_def;
    /// Template origin metadata (set only for methods of template instantiations).
    std::optional<kdi_template_origin> template_origin;
    /// Exception types this method may throw (empty = noexcept).
    std::vector<kdi_type>    throws_spec;
    std::optional<kdi_doc_function> doc;
    bool                     is_extern = false; ///< Native C declaration, not a K ABI method.
    std::optional<kdi_redirect_target> redirect_target;
};

struct kdi_constructor {
    kdi_visibility           visibility          = kdi_visibility::public_;
    bool                     is_copy_constructor = false;
    bool                     is_defaulted        = false;
    bool                     is_deleted          = false;
    bool                     is_private          = false; ///< Private deleted declaration metadata.
    /// Materialized specialization of a member-template constructor, not a declared constructor.
    /// A consumer must not take a copy-shaped instance for a dedicated copy constructor.
    /// Omitted when false; absent in legacy files.
    bool                     is_member_template_instance = false;
    std::vector<kdi_param>   params;
    std::string              mangled_name;         ///< C1 variant
    std::string              mangled_name_c2;      ///< C2 (base-subobject) variant
    /// LLVM IR prototype of the C1 constructor variant, e.g.
    /// "declare void @_ZN3ns7CounterC1Ev(%struct.ns.Counter* %this)".
    std::string              llvm_def;
    /// Absent for legacy/unknown contracts; a present empty vector means noexcept.
    std::optional<std::vector<kdi_type>> throws_spec;
    std::optional<kdi_doc_function> doc;
};

struct kdi_destructor {
    kdi_visibility visibility             = kdi_visibility::public_;
    bool           is_virtual             = false;
    bool           is_compiler_generated  = false;
    /// Vtable slot index when is_virtual; always 0 (the universal destructor
    /// slot reserved by ::k::Object — see build_vtable_layout() in
    /// gen_class.cpp). -1 when not virtual.
    int32_t        vtable_slot            = -1;
    std::string    mangled_name;           ///< D1 variant
    std::string    mangled_name_d2;        ///< D2 (base-subobject) variant
    /// LLVM IR prototype of the D1 destructor variant, e.g.
    /// "declare void @_ZN3ns7CounterD1Ev(%struct.ns.Counter* %this)".
    std::string    llvm_def;
    std::optional<kdi_doc_function> doc;
};

// ─────────────────────────────────────────────────────────────────────────────
// Vtable
// ─────────────────────────────────────────────────────────────────────────────

struct kdi_vtable_slot {
    uint32_t    slot_index       = 0;
    std::string introducing_func;   ///< fq_name of the introducing function
    std::string override_symbol;    ///< mangled name; empty if abstract
    bool        is_abstract      = false;
};

struct kdi_thunk {
    uint32_t    slot_index       = 0;
    std::string real_func_symbol;   ///< mangled name of concrete override
    int32_t     this_adjustment  = 0;
    bool        needs_thunk      = false;
};

struct kdi_secondary_vtable {
    std::string            base_fq_name;
    uint64_t               base_offset   = 0;  ///< byte offset in derived layout
    std::string            vtable_symbol;       ///< mangled name (generated by derived compiler)
    std::vector<kdi_thunk> thunks;
};

struct kdi_vtable {
    std::string                       vtable_symbol;   ///< mangled name of primary vtable global
    std::string                       rtti_symbol;     ///< mangled name of RTTI global
    std::vector<kdi_vtable_slot>      slots;
    std::vector<kdi_secondary_vtable> secondary;
    /// LLVM IR type declaration for the vtable struct, e.g.
    /// "%vtable.ns.Counter = type { i8*, i8*, void (%struct.ns.Counter*)*, ... }".
    std::string                       llvm_def;
};

// ─────────────────────────────────────────────────────────────────────────────
// Layout fields
// ─────────────────────────────────────────────────────────────────────────────

/** Named, accessible member variable (public or protected). */
struct kdi_layout_member {
    std::string    name;
    std::string    fq_name;
    kdi_visibility visibility       = kdi_visibility::public_;
    uint32_t       llvm_field_index = 0;
    kdi_type       type;
    bool           is_const         = false;
    std::string    mangled_name;
};

/** Primary vptr (first field in classes/interfaces with a vtable). */
struct kdi_layout_vptr {
    uint32_t    llvm_field_index = 0;
    std::string vtable_symbol;     ///< mangled name of the vtable global
};

/** Secondary vptr for a non-primary base sub-object. */
struct kdi_layout_vptr_secondary {
    uint32_t    llvm_field_index = 0;
    std::string base_fq_name;
    std::string vtable_symbol;
};

/** Embedded non-virtual base sub-object (__base_X__). */
struct kdi_layout_base_subobject {
    uint32_t    llvm_field_index = 0;
    std::string base_fq_name;
};

/** Pointer-to-virtual-base slot (__vbptr_X__). */
struct kdi_layout_vbptr {
    uint32_t    llvm_field_index = 0;
    std::string vbase_fq_name;
};

/** Embedded virtual base sub-object (__vbase_X__, in the "collector" class). */
struct kdi_layout_vbase_subobject {
    uint32_t    llvm_field_index = 0;
    std::string vbase_fq_name;
};

/** Implicit parent reference (__parent__, non-static inner aggregates). */
struct kdi_layout_parent_ref {
    uint32_t    llvm_field_index = 0;
    std::string parent_fq_name;
};

/**
 * One or more consecutive private/hidden fields collapsed into an opaque block.
 * The consumer must reserve exactly size_bits in the struct layout but cannot
 * access individual fields by name.
 */
struct kdi_layout_opaque_block {
    uint32_t llvm_field_index = 0;  ///< index of first field in this block
    uint32_t field_count      = 0;  ///< number of LLVM fields in the block
    uint64_t size_bits        = 0;  ///< total bit-size of all fields
};

using kdi_layout_field = std::variant<
    kdi_layout_member,
    kdi_layout_vptr,
    kdi_layout_vptr_secondary,
    kdi_layout_base_subobject,
    kdi_layout_vbptr,
    kdi_layout_vbase_subobject,
    kdi_layout_parent_ref,
    kdi_layout_opaque_block
>;

// ─────────────────────────────────────────────────────────────────────────────
// Base spec
// ─────────────────────────────────────────────────────────────────────────────

struct kdi_base {
    std::string    fq_name;
    kdi_visibility visibility       = kdi_visibility::public_;
    bool           is_virtual       = false;
    int32_t        base_field_index = -1;   ///< LLVM field index of __base_X__; -1 for virtual bases
    uint64_t       byte_offset      = 0;    ///< byte offset in derived layout
};

// ─────────────────────────────────────────────────────────────────────────────
// Alias / typedef
// ─────────────────────────────────────────────────────────────────────────────

/**
 * An exported aliasing declaration ('alias' or 'typedef').
 *
 * An alias declares nothing new: it is always replaced by the entity it
 * renames. It is exported as written so an importing module can use the alias
 * name, and — for a strong alias — keep its nominal identity.
 */
struct kdi_alias {
    std::string                  name;        ///< short name
    std::string                  fq_name;     ///< fully-qualified K name
    kdi_visibility               visibility = kdi_visibility::public_;
    /// true for 'typedef' (strong, nominally distinct), false for 'alias' (soft).
    bool                         is_strong = false;
    /// The aliased type. Set when the alias targets a type (always for a typedef).
    std::optional<kdi_type>      target_type;
    /// Fully-qualified name of the aliased entity, as written in the source.
    /// Set for a soft alias targeting a function or a variable.
    std::optional<std::string>   target_fq_name;

    /// True for a parameterised alias ('template<typename T> alias Vec : ...').
    /// A parameterised alias denotes no type by itself: it is resolved at each
    /// use site by substituting the arguments into the renamed type, so it is
    /// round-tripped as source text rather than as a resolved kdi_type.
    bool                         is_template = false;
    /// Template parameter descriptors of a parameterised alias (documentation
    /// tooling); the compiler rebuilds them by re-parsing @ref source.
    std::vector<kdi_template_param> params;
    /// Raw K source text of a parameterised alias, from the 'template' keyword
    /// through the closing ';'. Re-parsed by an importing compiler.
    std::string                  source;
    /// Lexical namespace of the original template alias, preserved across re-export.
    /// Empty defaults to the namespace of fq_name (legacy schema 0.1 files).
    std::string                  origin_module;

    std::optional<kdi_doc_block> doc;
};

// ─────────────────────────────────────────────────────────────────────────────
// Aggregate
// ─────────────────────────────────────────────────────────────────────────────

enum class kdi_aggregate_kind : uint8_t {
    struct_,
    class_,
    interface_,
    annotation_,
};

/** How a consumer may copy a value of an aggregate. */
enum class kdi_copy_policy : uint8_t {
    bytewise,     ///< a bytewise copy is a valid copy
    constructor,  ///< copies must call an exported copy constructor
    none,         ///< no implicit copy exists
};

/** What releasing a zero-filled, never-constructed instance of an aggregate requires. */
enum class kdi_zero_state_kind : uint8_t {
    trivial,      ///< it never holds a releasable resource: no cleanup is needed
    destructor,   ///< the exported destructor releases it safely
    unsupported,  ///< resources written into it cannot be safely released
};

struct kdi_aggregate; // forward for nested aggregates
struct kdi_union;     // forward for nested unions

struct kdi_aggregate {
    // Identity
    kdi_aggregate_kind   kind         = kdi_aggregate_kind::struct_;
    std::string          name;
    std::string          fq_name;
    std::string          mangled_name;

    // Modifiers
    kdi_visibility       visibility   = kdi_visibility::public_;
    bool                 is_abstract  = false;
    bool                 is_final     = false;
    bool                 is_const_struct = false;
    bool                 is_static_nested = false;

    /// Annotations applied to this aggregate declaration.
    std::vector<kdi_annotation> annotations;

    /// Fully-qualified name of the enclosing aggregate, or empty if top-level.
    std::string          enclosing_fq_name;

    // Inheritance
    std::vector<kdi_base> bases;

    /// True when every declared direct base of the producer's aggregate was
    /// resolved and is listed in `bases`. Absent (older files) means false: a
    /// consumer must not conclude that this aggregate does NOT derive from a
    /// type merely because that type is missing from `bases`.
    bool bases_complete = false;

    // Lifecycle facts about the complete layout, private storage included.
    // Absent in legacy files: a consumer must then treat hidden storage as unknown.

    /// True when some storage owns or aliases an external resource (owner, owning
    /// callable, pointer, link, view, or union alternative needing cleanup).
    std::optional<bool>                has_resource_ownership;
    std::optional<kdi_copy_policy>     copy_policy;
    std::optional<kdi_zero_state_kind> zero_state_kind;

    // Physical layout (complete LLVM field list in index order)
    std::vector<kdi_layout_field> layout;

    // API
    std::vector<kdi_constructor>  constructors;
    std::optional<kdi_destructor> destructor;
    std::vector<kdi_method>       methods;
    std::vector<kdi_variable>     static_vars;

    // Vtable (class/interface only)
    std::optional<kdi_vtable>     vtable;

    /// Mangled name of the default (0-param) constructor, if one exists.
    /// Empty string if the aggregate has no public default constructor.
    /// Used by importing compilers to call the default constructor for
    /// designated struct initialization of inaccessible/unspecified members.
    std::string                   default_constructor_mangled_name;

    // Nested aggregates (public/protected)
    std::vector<kdi_aggregate>    nested;

    // Nested unions (public/protected)
    std::vector<kdi_union>        nested_unions;

    // Exported alias/typedef declarations
    std::vector<kdi_alias>        aliases;

    /// LLVM IR struct type definition, e.g.
    /// "%struct.ns.Counter = type { i32*, i32 }".
    /// Used by importing compilers to reconstruct the exact LLVM StructType
    /// without re-deriving the layout from the KDI layout fields.
    std::string                   llvm_def;

    /// Template origin metadata (set only for concrete template instantiations).
    std::optional<kdi_template_origin> template_origin;
    std::optional<kdi_doc_block> doc;
};

// ─────────────────────────────────────────────────────────────────────────────
// Enumeration
// ─────────────────────────────────────────────────────────────────────────────

/** A single entry in an exported enumeration. */
struct kdi_enum_entry {
    std::string name;
    int64_t     value      = 0;
    bool        is_default = false;
    /// Optional designated-init payload for object-backed enum entries.
    /// Keys are member names, values are integer literal constants.
    std::vector<std::pair<std::string, int64_t>> object_init_members;
};

/** An exported enumeration. */
struct kdi_enum {
    std::string                   name;            ///< short name
    std::string                   fq_name;         ///< fully-qualified K name
    kdi_visibility                visibility = kdi_visibility::public_;
    kdi_type                      underlying_type; ///< backing primitive int type
    /// Backing object type for typed object-backed enums (must be aggregate ref when set).
    std::optional<kdi_type>       object_type;
    /// Symbol name of the backing global table, or the runtime accessor.
    std::optional<std::string>    object_table_symbol;
    /// Absent means a constant table (including descriptors predating this field).
    /// "runtime" denotes a lazy no-argument accessor returning the table address.
    std::optional<std::string>    object_table_kind;
    std::optional<std::string>    base_fq_name;    ///< base enum fq_name (derivation)
    std::vector<kdi_enum_entry>   entries;
    std::optional<kdi_doc_block>  doc;
};

// ─────────────────────────────────────────────────────────────────────────────
// Union
// ─────────────────────────────────────────────────────────────────────────────

/** A single alternative in an exported union definition. */
struct kdi_union_alternative {
    std::string name;          ///< alternative name (e.g. "first")
    kdi_type    type;          ///< resolved type of this alternative
    bool        is_const = false; ///< true if the alternative is const-qualified
};

/** An exported discriminated (tagged) union. */
struct kdi_union {
    std::string                       name;          ///< short name
    std::string                       fq_name;       ///< fully-qualified K name
    std::string                       mangled_name;  ///< mangled LLVM symbol name
    kdi_visibility                    visibility = kdi_visibility::public_;
    std::vector<kdi_union_alternative> alternatives; ///< OWN (directly declared) alternatives
    /// Fully-qualified name of the parent union (empty = root union).
    std::string                       base_union_fq_name;
    /// Fully-qualified name of the polymorphic base class/interface (empty = non-polymorphic).
    std::string                       polymorphic_base_fq_name;
    /// LLVM IR struct type definition, e.g. "{ i32, [8 x i8] }".
    std::string                       llvm_def;
    /// Template origin (set when this union is a concrete template instantiation).
    std::optional<kdi_template_origin> template_origin;
    std::optional<kdi_doc_block>       doc;
};

} // namespace kdi

#endif // LIBKDI_AGGREGATES_HPP
