# KDI — K Description Interface — Abstract Schema

Version: **0.1** (schema_major=0, schema_minor=1)

## Overview

A `.kdi` file describes the public/protected API of a compiled K library (`.so`
or `.a`).  It contains enough information for a consumer module to:

* Resolve types and call signatures of exported symbols.
* Inherit from exported aggregates (`struct` / `class` / `interface`), including
  reconstructing the exact LLVM struct layout needed to inject base sub-objects.
* Generate correct vtable layouts, vptr stores and this-adjustment thunks.
* Link against the exported binary symbols.

The canonical on-disk format is **CBOR** (RFC 8949), file extension `.kdi`.
A human-readable **JSON** equivalent can be produced with the `kdi` tool,
extension `.kdi.json`.

---

## Top-level structure

```
KdiFile {
  header   : KdiHeader
  types    : KdiTypeTable          -- all aggregate types referenced anywhere
  unit     : KdiUnit               -- the module being described
}
```

---

## KdiHeader

```
KdiHeader {
  schema_major : uint              -- must be 0
  schema_minor : uint              -- must be 1
  module_name  : string            -- e.g. "math::utils"
  lib_base     : string            -- e.g. "math.utils"  (:: → .)
  lib_path     : string            -- relative path to the .so/.a (informational)
  target_triple: string            -- e.g. "x86_64-pc-linux-gnu"
  compiler_ver : string            -- klangc version string
  dependencies : [string]          -- canonical module names of direct imports
                                   -- (e.g. ["ival_lib", "aval_lib"]).  Used by
                                   -- consumers to load transitive KDIs.  Optional:
                                   -- omitted (empty) when the module has no imports.
}
```

---

## KdiTypeTable

A flat list of all aggregate types referenced in this KDI.
Primitive types and indirection types are encoded inline where they appear
(see *Type encoding* below) and do not appear in this table.

```
KdiTypeTable {
  aggregates : [KdiAggregateType]
  enums      : [KdiEnumType]        -- optional; omitted when empty
}

KdiAggregateType {
  fq_name      : string            -- fully-qualified K name, e.g. "math::Vec3"
  mangled_name : string            -- LLVM struct type name
}

KdiEnumType {
  fq_name      : string            -- fully-qualified K name, e.g. "math::Axis"
}
```

---

## Type encoding (inline, not in type table)

Types are encoded as tagged objects wherever they appear (parameter, return
type, field type, …).

```
KdiType = one of:
  { kind: "void" }
  { kind: "bool" }
  { kind: "int",   bits: uint, signed: bool }
  { kind: "float", bits: uint }
  { kind: "char" }
  { kind: "ref",    inner: KdiType }
  { kind: "ptr",    inner: KdiType }
  { kind: "link",   inner: KdiType }     -- + operator
  { kind: "view",   inner: KdiType }     -- ? operator
  { kind: "owner",  inner: KdiType }     -- ! operator
  { kind: "const",  inner: KdiType }
  { kind: "array",  elem: KdiType }
  { kind: "sized_array", elem: KdiType, size: uint }
  { kind: "callable", addresser: string, ret: KdiType?, params: [KdiType],
    throws: [KdiType]?, member_of: string? }
    -- A K callable type. "addresser" is one of "none" (a bare prototype,
    -- which only ever appears as the target of an alias), "ptr" (*),
    -- "view" (?), "link" (+) or "ref" (&). "ret" is absent for a callable
    -- returning nothing. "throws" carries the declared checked-exception
    -- set (absent or empty means "throws nothing") and is part of the type
    -- identity. "member_of" is the fully-qualified name of the owner
    -- aggregate of an unbound member-function reference.
  { kind: "aggregate", fq_name: string }  -- reference into KdiTypeTable
  { kind: "enum", fq_name: string }       -- reference into KdiTypeTable.enums
  { kind: "alias", fq_name: string }      -- reference to an exported typedef
    -- Only a strong alias ('typedef') is referenced this way: it is nominally
    -- distinct from the type it renames, so the distinction has to survive the
    -- round trip. A soft alias ('alias') is fully transparent and is always
    -- exported as the type it renames.
  { kind: "template_param", name: string } -- template-signature placeholder
  { kind: "erased_param" }                 -- erased stand-in of a generic type
    -- parameter (opaque pointer, `byte*` at the LLVM level) in the exported
    -- single synthesis of a generic aggregate/function
  { kind: "generic_ref", name: string, args: [KdiType] }
    -- Reference to another (possibly still-uninstantiated) named type applied
    -- with template type arguments, as it appears inside an uninstantiated
    -- template's own declaration (e.g. member type "MultiSlot<T>" inside
    -- "template<typename T> class Vector"). Only type arguments are
    -- represented; a value argument in such a nested reference falls back to
    -- a single "void" placeholder entry in `args`.
```

Consumers must preserve the order and recursive structure of `generic_ref`
arguments. A `void` placeholder does not encode the original value and must
not be treated as a recoverable template argument.

`template_param` must name a type parameter declared by the enclosing template
definition. It must not occur in a concrete declaration, including recursively
within constructor exception types. `erased_param` remains valid in a generic
synthesis.

Importers must preserve indirection kinds and their nested const qualifiers.
In particular, `link` denotes a non-null, rebindable `T+`, not a nullable `T*`.
Their shared LLVM pointer representation does not make the types interchangeable.

---

## KdiUnit

```
KdiUnit {
  name        : string              -- same as header.module_name
  annotations : [KdiAnnotation]     -- optional; omitted when empty
  root_ns     : KdiNamespace
}
```

---

## KdiNamespace

```
KdiNamespace {
  name       : string              -- short name ("" for root)
  fq_name    : string
  doc        : KdiDocBlock?        -- optional brief/description
  annotations : [KdiAnnotation]   -- optional; omitted when empty
  namespaces : [KdiNamespace]      -- nested namespaces
  aggregates : [KdiAggregate]      -- struct / class / interface / annotation
  enums      : [KdiEnum]
  aliases    : [KdiAlias]          -- exported 'alias' / 'typedef' declarations
  functions  : [KdiFunction]       -- global and static functions (PUBLIC only)
  variables  : [KdiVariable]       -- global and static variables (PUBLIC only)
  template_defs : [KdiTemplateDef] -- optional; omitted when empty
}
```

```
KdiAnnotation {
  name   : string                  -- resolved annotation type name as written
  source : string                  -- canonical applied annotation syntax (`@Name(...)`)
}
```

KDI annotation fields are additive within schema version 0.1. Older readers
that omit them load empty annotation lists; absent arrays decode as empty.
Producers must preserve declaration and source order. Imported namespace
annotations describe the imported declaration and must not become part of the
consuming unit's locally owned RTTI inventory. The anonymous unit root
namespace has no declaration annotations; module annotations belong only to
`KdiUnit.annotations`.

Annotations on `KdiAggregate` describe the aggregate declaration and must be
preserved when the aggregate is imported or re-exported, including declaration-
only template aggregate signatures.

---

## KdiAlias

An exported aliasing declaration (`alias` or `typedef`). An alias declares
nothing new: it is always replaced by the entity it renames, recursively, until
a non-alias entity is reached — no symbol is ever synthesised for it. It is
exported as written so that an importing module can use the alias name and, for
a strong alias, keep its nominal identity.

```
KdiAlias {
  name           : string          -- short name
  fq_name        : string          -- fully-qualified K name
  visibility     : KdiVisibility
  is_strong      : bool            -- true for 'typedef', false for 'alias'
  target_type    : KdiType?        -- the renamed type; always set for a typedef
  target_fq_name : string?         -- renamed entity, as written; set for a soft
                                   --   alias targeting a function or a variable
  is_template    : bool            -- true for a parameterised alias
  params         : [KdiTemplateParam]  -- parameterised alias only (informative)
  source         : string          -- raw K source of a parameterised alias
  origin_module  : string?         -- original lexical namespace, parameterised alias only
  doc            : KdiDocBlock?
}
```

Notes:
* Block-local and `private` aliases are never exported.
* A namespace cannot be aliased, so `target_fq_name` never names a namespace.
* A **parameterised** alias (`template<typename T> alias Vec : Array<T, 16>;`)
  denotes no type by itself: it is resolved at each use site by substituting the
  arguments into the renamed type. Its target carries template parameter
  placeholders, so it is round-tripped as raw K source text in `source` — like a
  `KdiTemplateDef` — and re-parsed by the importing compiler. `target_type` and
  `target_fq_name` are then unset.
* Parameterised aliases must retain their declaration namespace across import
  and re-export. `origin_module`, when present, identifies that namespace without
  a leading `::`; otherwise it is the namespace part of `fq_name`.
  Explicit arguments resolve at the use site, but defaults and non-parameter
  names in the substituted target resolve in the declaration scope.
  Qualified and unqualified uses of one alias specialization must yield the
  same canonical type. Imported aliases must not be replaced by duplicated
  aggregate or callable definitions.
* A `typedef` never changes the mangling of a symbol: mangled names always use
  the fully resolved (alias-free) type.

---

## Documentation payload

```
KdiDocBlock {
  brief       : string
  description : string
}

KdiDocFunction = KdiDocBlock + {
  params          : [ { name: string, description: string } ]
  returns         : string?
  throws          : [ { type_name: string, description: string } ]
  template_params : [ { name: string, description: string } ]
  tags            : [ { tag: string, value: string } ]
}
```

---

## KdiAggregate

Describes a `struct`, `class`, `interface` or annotation type.

```
KdiAggregate {
  kind         : "struct" | "class" | "interface" | "annotation"
  name         : string
  fq_name      : string
  visibility   : "public" | "protected"
  annotations  : [KdiAnnotation]?  -- annotations applied to this type
  ...                              -- aggregate layout, members and ABI declarations
}
```

When `KdiAggregate` is embedded inside a `KdiTemplateDef.aggregate_signature`, it
acts as a declaration-only signature carrier:

* `layout` contains only accessible named members needed for type-checking.
* `llvm_def`, `mangled_name`, and ABI-only fields may be empty.
* Method and constructor signatures may omit LLVM/mangling fields.

---

## KdiTemplateDef

```
KdiTemplateDef {
  name         : string
  fq_name      : string
  entity_kind  : "struct" | "class" | "interface" | "function"
  visibility   : "public" | "protected"
  is_generic   : bool?                 -- true for `generic<...>` declarations
  origin_module: string?               -- original lexical namespace, when different
  host_fq_name : string?               -- hosting aggregate for a member template
  params       : [KdiTemplateParam]
  source       : string                -- full source for classic templates and
                                       -- source-backed generic functions
  aggregate_signature : KdiAggregate?  -- declaration-only aggregate signature
  function_signature  : KdiFunction?   -- declaration-only function or method signature
}
```

Rules:

* Reconstructed function-template source recipes preserve `static` status,
  const-member qualification and the canonical compiler
  `::k::annotations::Intrinsic` annotation, including bodyless declarations.
  Intrinsic annotation type names are resolved lexically, including `using`
  aliases, and emitted fully qualified; their argument syntax is preserved
  without evaluating dependent expressions or resolving template bodies.
  Reconstruction of a function recipe, classic `template<...>` or `generic<...>`,
  and of a verbatim recipe's leading annotations, does not copy arbitrary
  annotations whose private declarations or dependencies may be absent from the
  consumer. It keeps only the canonical Intrinsic, native (`@k::ffi::Extern`)
  declarations and parameter `@k::ffi::CString` annotations, each resolved
  against its canonical declaration.
  The source-only intrinsic annotation remains source text, not a runtime applied
  annotation record.
* Classic `template<...>` definitions MUST NOT set `is_generic = true`, including
  bodyless intrinsic declarations whose source is reconstructed from the model
  rather than captured by the parser. Missing captured source does not change
  the template category.
  Classic definitions export their full `source` (the
  authoritative form used by the compiler to re-parse/re-instantiate the
  template cross-module) **and** a declaration-only `aggregate_signature` or
  `function_signature` matching `entity_kind`. The structured signature lets
  documentation tooling document a template's fields/constructors/methods the
  same way as a regular (non-template) aggregate/function, with
  template-parameter-dependent types tagged as `template_param` /
  `generic_ref` instead of only a raw source dump.
  An uninstantiated classic template's annotations are validated on
  instantiation, not when exporting this signature. Its native-call and
  CString fields therefore do not establish an ABI; the source is authoritative.

* Re-parsed templates retain the original namespace identified by
  `origin_module` (or their declaring namespace when it is absent). Import
  lookup exposes them without flattening their declarations into the consumer
  root. Non-parameter names in signatures, callable components, and bodies
  resolve lexically in that namespace.
* `generic<...>` **aggregate** definitions export `is_generic = true`, MUST leave `source`
  empty and MUST provide `aggregate_signature`. The single erased synthesis of the aggregate
  is exported as a regular `KdiAggregate` (layout, mangled names, methods) whose types use
  `erased_param` for the erased type parameters; importers link against it instead of
  re-instantiating the definition.
* A public or protected `template<...>` **method** of a (non-template) aggregate is
  exported as a `KdiTemplateDef` with `entity_kind = "function"` and `host_fq_name`
  identifying its aggregate. It retains its full `source` and declaration visibility.
  Importers rebuild the method in that host, not as a namespace-level function,
  so derived classes can instantiate protected methods without exposing them publicly.
  Interface hosts retain interface declaration rules, including `default` methods.
  Concrete classic method instances are generated in the consumer with mergeable
  template linkage; the host's original imported methods remain external.
  Member templates of a source-backed template aggregate remain in that template's
  `source`; their concrete specializations MUST NOT be emitted again as hosted
  `KdiTemplateDef` entries. Signature-only generic aggregates remain represented by
  their `aggregate_signature`.
* A `generic<...>` **method** of a (non-template) aggregate is exported as a `KdiTemplateDef`
  with `entity_kind = "function"`, `host_fq_name` set to the fully-qualified name of the
  hosting aggregate, an empty `source` and a `function_signature`; its single erased
  synthesis is exported as a regular method of the host named `<name><generic>`.
* `generic<...>` **function** definitions export `is_generic = true` and keep their `source`
  (the importing module re-synthesises the single erased body); `function_signature` is only
  provided as a fallback when no source is available.
* A signature-only `generic<...>` definition MUST leave `source` empty and
  provide exactly one applicable signature field. Aggregate definitions use
  `aggregate_signature`; free functions and generic member methods use
  `function_signature`. A generic member method also sets `host_fq_name` and is
  imported as a method of that host.
* Same-named function template definitions must all be retained when their
  parameter lists differ. Deduplication must identify a definition, not only
  its name.
* Template `source` of a classic template is the verbatim definition text. It MAY begin
  with `::`-rooted `using` directives (aliases or `using namespace`) copied from the
  producer's enclosing scopes for the names the text mentions; importers materialise them
  in the private definition namespace, never in consumer-visible scope.
* A template nested in a non-template aggregate is exported as a `KdiTemplateDef` with
  `entity_kind` `struct`/`class`/`interface`, `fq_name = <host>::<name>` and `host_fq_name`
  identifying the host; importers attach it to the imported host.
* Template `source` may include a private FFI declaration prelude in a
  compiler-generated namespace whose name begins with `__kdi_private_`.
  Such declarations are lexical dependencies of the originating template,
  not namespace-level exported API. Importers must preserve their native
  symbol names and private visibility, share identical declarations across
  templates from the same origin, and retain the definition scope when
  cloning template bodies. Consumer declarations must not replace these
  dependencies. This uses the existing `source` field; the schema remains `0.1`.
  Exporters must collect dependencies from actual symbol expressions using
  definition-site lexical lookup, including accessible enclosing namespaces
  and qualified declarations, not textual matches in comments or literals.
  References must identify their original target independently of consumer
  declarations and same-named native functions in other namespaces.
  Private native aliases, including producer declarations and dependency aliases
  in different definition scopes, may share one C symbol only
  with matching canonical parameter/return types, CString conversion flags and
  checked throws contracts. Code generation must reuse that symbol's compatible
  LLVM declaration, never silently rename an alias or accept an incompatible ABI.
  A consumer must not acquire definition privileges by naming, entering, or
  declaring a template in the generated dependency namespace.
  Dependency collection must retain the definition's original visibility rights;
  resolving a qualified name must not make an otherwise inaccessible private
  declaration available to that template.
  The prelude must use canonical K callable syntax (e.g. `*(byte*, byte*)`
  for a void-returning callback and `!(int):int` for an owned callback),
  preserving addressers, member owners, return types and checked `throws`
  contracts. FFI annotations must be fully qualified (`@k::ffi::Extern`,
  `@k::ffi::CString`); callback types must not be replaced with raw pointers.
  Root-qualified member-reference owners are valid K syntax (for example
  `::callbacks::Receiver::*(int):int`) and must retain their root prefix on
  re-parsing. Canonical resolved exception types may likewise be rooted, such
  as `throws(::k::Exception)`.
  Required private namespace-level aggregate definitions, including typed native
  handles used within nested callback/result types, are source dependencies too.
  Namespace declarations in those fragments must use legal K syntax (no leading
  `::`); import places the fragment at its fully qualified definition scope.
  Root-qualified expression references remain legal and must not be truncated.
  They retain declaration-scope type names and private visibility, are shared
  across templates from one origin, and do not become public aggregate DTOs.
  Private type preludes may use fully qualified namespace fragments to retain their
  original lexical ownership rather than relocating into the template namespace.
  Re-export must preserve the already-normalized template declaration and emit
  each dependency prelude once; consumer import exposure must not cause the
  declaration to be reconstructed with unrelated consumer `using` directives.
* Union templates are always classic (no signature payload exists for unions);
  they only ever export `source`.
KdiAggregate {
  -- Identity
  kind         : "struct" | "class" | "interface"
  name         : string            -- short name
  fq_name      : string
  mangled_name : string

  -- Modifiers
  visibility   : "public" | "protected"
  is_abstract  : bool
  is_final     : bool
  is_const_struct : bool
  is_static_nested : bool           -- true if this is a static nested aggregate

  -- Nesting
  enclosing_fq_name : string        -- fq_name of the enclosing aggregate; empty
                                    -- if this aggregate is not nested

  -- Inheritance
  bases        : [KdiBase]
  bases_complete : bool             -- true when `bases` lists EVERY declared direct
                                    -- base. Absent in older files => false. A consumer
                                    -- may conclude "does not derive from X" by walking
                                    -- the hierarchy only when every aggregate on it
                                    -- has bases_complete == true; otherwise the
                                    -- relation is unknown, not negative.

  -- Lifecycle metadata, optional; see "Lifecycle metadata" below
  has_resource_ownership : bool?
  copy_policy            : ("bytewise" | "constructor" | "none")?
  zero_state_kind        : ("trivial" | "destructor" | "unsupported")?

  -- Physical layout (LLVM field order, ALL fields including synthetic)
  layout       : [KdiLayoutField]

  -- Public/protected API
  constructors : [KdiConstructor]
  destructor   : KdiDestructor?
  methods      : [KdiMethod]
  static_vars  : [KdiVariable]

  -- Vtable (class/interface only, null for struct)
  vtable       : KdiVtable?

  -- Nested aggregates
  aliases      : [KdiAlias]        -- optional; omitted when empty
  nested       : [KdiAggregate]

  -- LLVM IR struct type definitions, e.g. "%struct.ns.Counter = type { ptr, i32 }"
  -- Used by importing compilers to reconstruct the exact LLVM StructType
  -- without re-deriving the layout from the KDI layout fields.
  llvm_def     : string
  doc          : KdiDocBlock?
}
```

`llvm_def` must retain the recursive by-value LLVM layout dependencies of the
aggregate, including private fields and concrete template specializations whose
arguments are private. It may contain several newline-separated named type
definitions, with the aggregate's own definition first. Importers must
deduplicate each definition separately and reject conflicting bodies for the
same LLVM name.

Newly generated non-template aggregates use the namespace-qualified structure
mangling for their LLVM name and `mangled_name`. Exporters retain the actual
materialised name when re-exporting imported layouts. Different K identities must
not claim the same LLVM name. This changes name values, not the `0.1` schema;
older artifacts must be rebuilt to obtain qualified identities.

A concrete specialization with a private template argument is not an accessible
API declaration. Its layout may be retained in `llvm_def`, but it must not become
an aggregate API record or expose constructors, methods, or private field names.
Member-template constructors remain part of the primary template source recipe;
they must not be encoded as concrete constructors with unresolved parameter types.
Concrete overloads whose signatures require inaccessible types are likewise not
API records. Specializations with accessible arguments retain their ordinary
public/protected API.

### Lifecycle metadata

`has_resource_ownership`, `copy_policy` and `zero_state_kind` are independent
optional fields describing the complete layout, private and base storage
included. They add no version change (schema stays `0.1`). Producers should emit
them for every concrete aggregate; generic template signatures omit them.

* `has_resource_ownership` is true when some storage owns or aliases an external
  resource: owner, owning callable, pointer, link, view, or a union with an
  alternative needing cleanup (checked recursively).
* `copy_policy`: `bytewise` — a bytewise copy is a valid copy; `constructor` —
  copies must call an exported copy constructor; `none` — no implicit copy exists.
* `zero_state_kind` describes a zero-filled, never-constructed instance:
  `trivial` — it has no releasable resource slot; `destructor` — the exported
  destructor releases it without running user code or reading a vptr;
  `unsupported` — resources written into it cannot be safely released.

A JSON or CBOR reader must reject a non-boolean `has_resource_ownership` and
unknown `copy_policy` / `zero_state_kind` values.

A consumer must not copy an imported aggregate bytewise when:

* it has a compiler-generated destructor;
* `has_resource_ownership` is true;
* `copy_policy` is `constructor`, or `none` for a struct (classes are never
  copied implicitly);
* `has_resource_ownership` is absent (legacy file) and the layout holds an
  `opaque_block` or a base that cannot be resolved.

It must treat an absent `zero_state_kind` as `unsupported`.

---

## KdiBase

```
KdiBase {
  fq_name          : string        -- resolved base type
  visibility       : "public" | "protected"
  is_virtual       : bool          -- true for diamond virtual bases
  base_field_index : uint          -- index of __base_X__ in the LLVM struct
                                   -- (-1 for virtual bases: no embedded field)
  byte_offset      : uint          -- byte offset in the derived layout
}
```

---

## KdiLayoutField

The COMPLETE LLVM field list in declaration order.  Every field is present,
whether it is a named K member, a synthetic compiler field, or an opaque
private block.

```
KdiLayoutField = one of:

  -- Named, accessible member (public or protected)
  { kind: "member",
    name: string,  fq_name: string,  visibility: "public"|"protected",
    llvm_field_index: uint,  type: KdiType,  is_const: bool,
    mangled_name: string }

  -- Primary vptr (first field in classes with vtable)
  { kind: "vptr",
    llvm_field_index: uint,
    vtable_symbol: string }         -- mangled name of the vtable global

  -- Secondary vptr for a non-primary base
  { kind: "vptr_secondary",
    llvm_field_index: uint,
    base_fq_name: string,
    vtable_symbol: string }

  -- Embedded base sub-object (non-virtual base)
  { kind: "base_subobject",
    llvm_field_index: uint,
    base_fq_name: string }

  -- Pointer-to-virtual-base slot
  { kind: "vbptr",
    llvm_field_index: uint,
    vbase_fq_name: string }

  -- Embedded virtual base sub-object (in the "collector" class)
  { kind: "vbase_subobject",
    llvm_field_index: uint,
    vbase_fq_name: string }

  -- Implicit parent reference (non-static inner aggregates)
  { kind: "parent_ref",
    llvm_field_index: uint,
    parent_fq_name: string }

  -- One or more consecutive private / hidden fields collapsed into a block
  { kind: "opaque_block",
    llvm_field_index: uint,    -- index of FIRST field in this block
    field_count: uint,         -- number of LLVM fields in the block
    size_bits: uint }          -- total bit-size of the block
```

Importers must retain nested aggregates' `enclosing_fq_name` relationship and
use `parent_ref.llvm_field_index` for the hidden enclosing-instance field.
Constructor `params` describe explicit source parameters, excluding the hidden
parent. A non-static inner constructor's native `llvm_def` still includes that
parent argument after the destination receiver. Copy invocation supplies it
from the source object's parent field, without changing the provider ABI.
Static nested aggregates have no hidden parent. These rules use the existing
schema version `0.1`; they introduce no fields or encoding changes.

---

## KdiVtable

```
KdiVtable {
  vtable_symbol  : string          -- mangled name of primary vtable global
  rtti_symbol    : string          -- mangled name of RTTI global
  llvm_def       : string          -- LLVM IR declaration of the vtable global,
                                   -- e.g. "@_ZTV7Counter = constant [3 x i8*]
                                   --   [...]"
  slots          : [KdiVtableSlot]
  secondary      : [KdiSecondaryVtable]
}

KdiVtableSlot {
  slot_index       : uint
  introducing_func : string        -- fq_name of the introducing function
  override_symbol  : string        -- provider symbol of the concrete implementation
                                   -- (empty string if abstract)
  is_abstract      : bool
}

KdiSecondaryVtable {
  base_fq_name   : string
  base_offset    : uint            -- byte offset of base in derived layout
  vtable_symbol  : string          -- mangled name of secondary vtable global
                                   -- (generated by derived-class compiler)
  thunks         : [KdiThunk]
}

KdiThunk {
  slot_index      : uint
  real_func_symbol: string         -- provider symbol of concrete override
  this_adjustment : int            -- bytes to subtract from 'this'
  needs_thunk     : bool
}
```

---

## KdiEnum

```
KdiEnum {
  name              : string
  fq_name           : string
  visibility        : "public" | "protected"
  underlying_type   : KdiType
  object_type       : KdiType?      -- aggregate ref for object-backed enums
  object_table_symbol : string?     -- required when object_type is set
  object_table_kind : "runtime"?    -- absent denotes a constant table
  base_fq_name      : string?       -- enum derivation base
  entries           : [KdiEnumEntry]
  doc               : KdiDocBlock?
}

KdiEnumEntry {
  name              : string
  value             : int
  is_default        : bool
  object_init_members : [KdiObjectInitMember]  -- only for object-backed enums
}

KdiObjectInitMember {
  name  : string
  value : int
}
```

Compatibility rules:

* Integer-backed enums omit `object_type`, `object_table_symbol`, and
  `object_table_kind`.
* Legacy payloads without typed-enum fields remain valid.
* If `object_type` is present, importers must treat the enum as object-backed.
* When `object_table_kind` is absent, `object_table_symbol` names the constant
  array, including in older descriptors. When it is `"runtime"`, the symbol
  names a no-argument function returning a pointer to the initialized array.
  Importers must call it before accessing an entry. Other kinds are invalid.

---

## KdiUnion

```
KdiUnion {
  name                     : string
  fq_name                  : string
  mangled_name             : string
  visibility               : "public" | "protected"
  alternatives             : [KdiUnionAlternative]
  base_union_fq_name       : string?   -- parent union for union inheritance
  polymorphic_base_fq_name : string?   -- base class or interface for polymorphic unions
  llvm_def                 : string    -- LLVM IR union layout, e.g. "%U = type { i64, [8 x i8] }"
  template_origin          : KdiTemplateOrigin?
  doc                      : KdiDocBlock?
}

KdiUnionAlternative {
  name     : string
  type     : KdiType
  is_const : bool
}
```

`llvm_def` is mandatory in practice. Its layout is always `{ i64, [N x i8] }` with
`N >= 1`: the `i64` header holds the discriminant and the lifecycle state, and the
byte payload holds the largest alternative. Importers must fail closed with a
diagnostic when the layout is missing, empty, malformed, uses another header (older
32-bit tag layouts), or when `N` is smaller than the size of an alternative they
can resolve. They must not fall back to a default payload size.

A private union nested in an exported aggregate is exported as a layout-only entry in
the aggregate's `nested_unions`: `llvm_def` is set, `alternatives` is empty, and no
importer-side union model is created. Its lifecycle is fully handled by the
aggregate's exported (possibly compiler-generated) destructor and copy operations,
so an importer never needs to inspect its alternatives. For the same reason, an
imported aggregate whose exported destructor is compiler-generated and which has no
exported copy constructor must be treated as holding hidden resources: importers
must not copy it bytewise.

---

## KdiFunction

```
KdiFunction {
  name         : string
  fq_name      : string
  visibility   : "public" | "protected"
  is_static    : bool
  is_extern    : bool?             -- absent means false
  return_type  : KdiType
  params       : [KdiParam]
  mangled_name : string
  llvm_def     : string            -- LLVM IR prototype, e.g.
                                   -- "declare i32 @_ZN3foo3barEi(i32)"
                                   -- Used by importing compilers to reconstruct
                                   -- the exact LLVM Function declaration.
  doc          : KdiDocFunction?
  redirect_target : KdiRedirectTarget?
}

KdiParam {
  name           : string
  type           : KdiType
  is_varargs     : bool?           -- defaults to false
  is_ffi_cstring : bool?           -- defaults to false
  default_source : string?         -- K expression, absent for required parameters
}
```

`is_extern` identifies a native C declaration, not a K ABI declaration.
It is independent of whether a declaration is imported from another module.
For a native declaration `mangled_name` is the exact C symbol, including an
explicit symbol alias. This also applies to signature-only generic functions
and methods; a native signature must retain the symbol even if `llvm_def` is
empty. `is_ffi_cstring` records the `@ffi::CString` parameter contract and
does not perform string conversion. These fields must be booleans when present.
Writers emit `is_extern` for both native and K declarations.
An `is_ffi_cstring` parameter must belong to a native declaration and, after
resolving aliases and substituting generic arguments, satisfy the same
character-addresser rules as a source `@ffi::CString` parameter.

For a concrete imported native declaration, the compiler requires an LLVM
prototype compatible with its resolved KDI signature and C calling convention.
The current compiler does not propagate LLVM declaration attributes to native
call sites and therefore rejects attributed native prototypes rather than
assuming that their ABI is equivalent. Native aliases may have distinct K
parameter contracts when their actual LLVM prototypes agree; the separate
private template-dependency contract rules still apply.
If the prototype cannot be parsed, a model-derived declaration may be used
only when its complete printed prototype proves equivalence; otherwise import
fails with a diagnostic. Signature-only generic records are exempt from the
prototype requirement until instantiated.

Older descriptors without these fields retain the previous false defaults.
They cannot distinguish an old native declaration from a K declaration and
therefore are not sufficient for an ABI that represents K observers differently
from C pointers. Rebuild producers and consumers together for such an ABI.
These semantic fields are not artifact-version or compatibility markers.

`default_source` preserves the default argument of functions, methods, and
constructors. Consumers must parse and type-check it in the declaring callable's
lexical scope, not the caller's scope, and evaluate it only when the argument is
omitted. Producers must preserve symbol bindings (including qualified enum
entries), using rooted names where needed to prevent consumer shadowing. This
optional field does not change the LLVM prototype or mangled symbol. Descriptors
without the field retain required-parameter behavior. JSON and CBOR carry the
same expression text; the schema version remains `0.1`.

---

## KdiMethod  (member function)

```
KdiMethod {
  name           : string
  fq_name        : string
  visibility     : "public" | "protected"
  is_static      : bool
  is_extern      : bool?          -- absent means false; native methods are static
  is_const_member: bool
  is_virtual     : bool
  is_abstract    : bool
  is_final       : bool
  is_deleted     : bool           -- absent means false
  is_private     : bool           -- absent means false; private deleted method metadata
  vtable_slot    : int             -- -1 if not virtual
  return_type    : KdiType
  params         : [KdiParam]     -- excluding 'this'
  mangled_name   : string          -- may be empty when deleted; the linkage symbol of the
                                   -- emitted body (see "Provider symbol of covariant twins")
  llvm_def       : string          -- empty when deleted, else prototype (with implicit 'this'
                                   -- as first arg), e.g.
                                   -- "declare i32 @_ZN2ns5Adder3addEi
                                   --   (%struct.ns.Adder* %this, i32)"
  doc            : KdiDocFunction?
  redirect_target : KdiRedirectTarget?
}
```

### Redirect provider contract

```
KdiRedirectTarget {
  symbol        : string         -- nonempty final native body symbol
  is_member     : bool           -- final provider has an implicit receiver
  receiver_type : KdiType?        -- actual receiver binding at effective argument zero
}
```

The containing function or method retains its source signature, parameter names,
defaults, and visibility. Its `mangled_name` names the callable linkage entry,
and `llvm_def` declares that entry using the actual body prototype and
attributes. For a locally defined provider the source symbol is a data alias
to the same body address, not an executable adapter. A re-export of an imported
declaration retains that existing entry symbol; it must not create an LLVM
alias to an undefined declaration or an executable forwarding stub.
`symbol` identifies the final provider independently; it need not name a public
declaration. Neither field contains a process address.

`receiver_type` is required when the source or provider has an implicit receiver.
It is a reference to an aggregate, optionally const-qualified inside the
reference, and denotes the provider's first effective parameter. Effective
parameters are the implicit receiver, when present, followed by explicit
parameters. A free source therefore binds its first explicit parameter.
The receiver binding must also be retained through flattened member/free chains,
even if both endpoint declarations are free functions.

Producers must validate every source redirect edge before flattening. Consumers
must preserve this symbolic receiver binding, resolve its nominal type, and
project the source effective argument zero to the provider's same or ancestor
subobject before ordinary typed calls. They must reject missing, unresolved, or
incompatible receiver contracts rather than use the source owner as a fallback.
Other effective parameters and the result retain exact semantic types.
Descriptors without `redirect_target` keep their previous nonredirect behavior.
JSON and CBOR carry the same optional object; the schema version remains `0.1`.

---

## KdiConstructor

```
KdiConstructor {
  visibility         : "public" | "protected"
  is_copy_constructor: bool
  is_member_template_instance : bool -- optional, absent means false
  is_defaulted       : bool
  is_deleted         : bool
  is_private         : bool        -- absent means false; private deleted constructor metadata
  params             : [KdiParam]
  mangled_name       : string      -- C1 variant; may be empty when deleted
  mangled_name_c2    : string      -- C2 variant; empty when deleted or when the producer
                                   -- exports no distinct C2 body (variant unavailable:
                                   -- consumers must not infer or substitute another symbol)
  throws_spec        : [KdiType]?  -- absent: unknown; present empty: no checked exceptions
  llvm_def           : string      -- empty when deleted, else C1 prototype, e.g.
                                   -- "declare void @_ZN7CounterC1Ev
                                   --   (%struct.Counter* %this)"
  doc                : KdiDocFunction?
}
```

For a class with shared virtual bases, the C2 constructor prototype is the C1
prototype plus a trailing `ptr` construction-context argument; D2 has no additional
parameter. The argument addresses four pointers (primary table, secondary-table
array, direct-base child array, virtual-base child array) followed by three `i64`
array element counts. Null is the legacy fallback. Providers must validate the
record before use, and artifacts exchanging non-null contexts must be rebuilt with
a matching compiler ABI. See `kdi-cbor-schema.md`, "Constructor and destructor
variants", for the complete variant and compatibility rules. The schema version
remains `0.1`.

`is_member_template_instance` preserves the origin of a concrete constructor
specialization. Producers emit it as `true` for instances of a member-constructor
template and may omit it when false. It is independent of copy-shaped parameter
types and `is_copy_constructor`: a copy-shaped member-template instance is still
available for explicit construction, but does not constitute a dedicated class
copy opt-in. A constructor declared ordinarily inside an aggregate template is
not a member-template instance merely because its enclosing type is specialized.
Importers and re-exporters must preserve this distinction without hiding the
concrete callable or changing its native prototype, variants or exception contract.

The optional field must be a boolean in JSON and CBOR. Legacy descriptors without
it retain the prior origin interpretation; consumers cannot recover missing
provenance from a parameter shape or mangled name. Regenerate providers and use an
updated importer to enforce dedicated class copy opt-in across these instances.
Older readers ignore this additive field. The schema remains `0.1`; this is not a
fail-closed compatibility change.

For a concrete constructor with a resolved contract (including the inferred contract of a
compiler-generated memberwise copy constructor) the producer must include
`throws_spec`, including an empty array for a known empty checked-exception
contract. It must omit the field if the contract is unknown. Entries use the
same type encoding as function and method exception specifications. If a
non-generic template signature has not resolved its exception types, it may
omit the field; its source recipe remains authoritative. Generic aggregate
signatures have no source recipe and must preserve constructor exception
types, including unresolved types resolved in the defining scope. A producer
must reject a generic signature if it cannot export that contract.
Aggregate exception types referenced by constructor contracts, including
types from dependencies, must be registered in the type table.
The compiler also omits the field if a constructor's exception type cannot be
exported, preserving the constructor record without asserting a false contract.

An absent field in an older descriptor means **unknown**, not noexcept.
Regenerate the defining library's KDI with an updated compiler and use an
updated importer before relying on constructor exception contracts. The current
compiler model preserves unknown separately from empty, but existing call-contract
checks do not reject unknown contracts; legacy imports therefore remain unsafe
for exception-sensitive ordinary calls. The same limitation applies when a
new descriptor omits a contract whose exception type cannot be exported.
Union lifecycle operations reject an
unknown constructor contract. Older readers ignore the new field and can
likewise miscompile throwing constructor calls even after regeneration.
Schema version remains `0.1`; this additive extension is not fail-closed.

`is_private` is reserved for private deleted declarations included solely
to enforce copy restrictions when importing an aggregate. When true it overrides
`visibility`; readers must not expose the declaration as public API. For older
readers the `visibility` fallback is `protected`, not `public`. If present,
constructor and method `is_private` and `is_deleted` fields must be booleans;
readers must reject other values.

The schema remains 0.1. Readers predating these optional fields ignore method
deletion and private markers: a protected fallback cannot guarantee rejection
of a copy, and such readers can accept unsafe operations or fail at link time.
Older descriptors may omit private deleted declarations or method deletion
metadata altogether; regenerate them with the updated producer and consume
them with an updated reader to enforce those restrictions. The additive encoding
does not provide fail-closed forward compatibility with older readers.

---

## KdiDestructor

```
KdiDestructor {
  visibility     : "public" | "protected"
  is_virtual     : bool
  is_compiler_generated : bool
  mangled_name   : string          -- D1 variant
  mangled_name_d2: string          -- D2 (base-subobject) variant; empty when the producer
                                   -- exports no distinct D2 body (variant unavailable:
                                   -- consumers must not infer or substitute another symbol)
  llvm_def       : string          -- LLVM IR prototype of the D1 variant, e.g.
                                   -- "declare void @_ZN7CounterD1Ev
                                   --   (%struct.Counter* %this)"
  doc            : KdiDocFunction?
}
```

---

## KdiVariable  (global, static, or member)

```
KdiVariable {
  name            : string
  fq_name         : string
  visibility      : "public" | "protected"
  type            : KdiType
  is_const        : bool
  is_thread_local : bool?        -- optional, true if thread-local storage (omitted when false)
  mangled_name    : string
  doc             : KdiDocBlock?
}
```

---

## CBOR encoding rules

* The top-level item is a CBOR **map** (major type 5).
* All string keys are **text strings** (major type 3).
* Booleans use CBOR simple values `true` / `false`.
* Integers are unsigned (major type 0) unless the value may be negative
  (e.g. `this_adjustment`, `vtable_slot`), in which case signed integers
  (major type 1) are used.
* Optional fields that are absent are **omitted** from the map (not encoded
  as `null`).
* Arrays use CBOR **definite-length arrays** (major type 4).
* The schema version is encoded as the very first two key/value pairs in the
  top-level map: `"schema_major"` and `"schema_minor"`.
* The `llvm_def` field is **mandatory** on `KdiFunction`, `KdiMethod`,
  `KdiConstructor`, `KdiDestructor`, `KdiAggregate`, and `KdiVtable`.
  It must not be empty except for a deleted method or constructor, which has
  no implementation and may also have an empty `mangled_name`. This field carries the exact LLVM IR text emitted
  by the exporting compiler and is authoritative for ABI-faithful import.
  Function, method, constructor and destructor `llvm_def` values are always a
  parseable bodiless `declare` prototype with external linkage (never a
  `define` header or an ODR linkage); they keep the calling convention, the
  return/parameter attributes (`sret`, `byval`, extension attributes) and the
  function attributes, written inline.
* **Provider symbol of covariant twins.** Two methods of one aggregate may
  share the same mangling when only their return types differ (covariant
  overrides, e.g. one `write(const char[])` returning each of two bases). They
  are distinct bodies, so the exporter writes the symbol of the body actually
  emitted for each method: `KdiMethod.mangled_name`, the `llvm_def` symbol,
  `KdiVtableSlot.override_symbol` and `KdiThunk.real_func_symbol` all carry that
  symbol, which may include an LLVM disambiguation suffix (`.N`) for the later
  twin. Consumers use the recorded symbol as is; they must not derive, strip or
  guess it, and must not bind two distinct methods to one body by name. A
  recorded symbol that is already declared incompatibly is a compile-time
  error, not a silent rename.
* The `dependencies` field in `KdiHeader` is **optional** (omitted when the
  module has no imports).  When present, it lists the canonical module names
  of all direct imports of the compiled module in declaration order.  A
  consumer **must** treat a missing transitive dependency as a fatal error:
  without all transitive KDIs the aggregate layouts and vtable slots cannot
  be fully reconstructed.
* For enums, `object_type`, `object_table_symbol`, and `object_init_members`
  are optional typed-enum extensions; consumers must remain backward-compatible
  with payloads that only contain integer-enum fields.
