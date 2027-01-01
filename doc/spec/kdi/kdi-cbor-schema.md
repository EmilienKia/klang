# KDI CBOR Encoding Schema — v0.1

## Overview

A `.kdi` file is a **single CBOR item** at the top level: a definite or
indefinite-length CBOR map (major type 5).

Conventions used in this document:
* `map { key: type }` — a CBOR map with text-string keys.
* `uint`  — CBOR unsigned integer (major type 0).
* `int`   — CBOR integer, positive (major type 0) or negative (major type 1).
* `text`  — CBOR text string (major type 3).
* `bool`  — CBOR simple value `true` (0xf5) or `false` (0xf4).
* `array[T]` — CBOR array (major type 4) of items of type T.
* `?T`    — optional: the key is omitted from the map when the value is absent
            or is the zero/false default.
* `enum(N)` — encoded as a CBOR unsigned integer equal to the enum index.

---

## Top-level map

```
{
  "header"  : Header,
  "types"   : TypeTable,
  "unit"    : Unit
}
```

The keys `"schema_major"` and `"schema_minor"` are **not** at the top level;
they reside inside `Header` (first two pairs of the Header map).

---

## Header

```
Header = {
  "schema_major"  : uint,     -- MUST be 0
  "schema_minor"  : uint,     -- MUST be 1
  "module_name"   : text,
  "lib_base"      : text,
  "lib_path"      : text,
  "target_triple" : text,
  "compiler_ver"  : text,
  ?"dependencies" : array[text]  -- canonical module names of direct imports;
                                 -- omitted when the module imports nothing
}
```

---

## TypeTable

```
TypeTable = {
  "aggregates" : array[AggregateTypeEntry],
  ?"enums"     : array[EnumTypeEntry]
}

AggregateTypeEntry = {
  "fq_name"      : text,
  "mangled_name" : text
}

EnumTypeEntry = {
  "fq_name"      : text
}
```

---

## Unit

```
Unit = {
  "name"          : text,
  ?"annotations"  : array[Annotation],
  "root_ns"       : Namespace
}
```

---

## Namespace

```
Namespace = {
  "name"       : text,
  "fq_name"    : text,
  ?"doc"       : DocBlock,
  ?"annotations" : array[Annotation],
  "aggregates" : array[Aggregate],
  "enums"      : array[Enum],
  ?"aliases"   : array[Alias],
  "functions"  : array[Function],
  "variables"  : array[Variable],
  "namespaces" : array[Namespace],
  ?"template_defs" : array[TemplateDef]
}
```

```
Annotation = {
  "name"   : text,  -- resolved annotation type name
  "source" : text   -- canonical applied K annotation syntax
}
```

Annotation arrays on namespaces and aggregates are omitted when empty and decode
as empty when absent, preserving compatibility with existing 0.1 files. Their
order is declaration order. Namespace annotation metadata describes the
exported namespace only; aggregate annotation metadata describes that aggregate
declaration and is also carried by declaration-only template aggregate
signatures. Neither transfers RTTI ownership to an importer.
The anonymous unit root namespace has no declaration annotations; module
annotations belong only to `Unit.annotations`.

---

## Alias

An exported `alias` (soft) or `typedef` (strong) declaration. Emitted in both
`Namespace` and `Aggregate` maps, and omitted when the scope declares none.

```
Alias = {
  "name"            : text,
  "fq_name"         : text,
  "visibility"      : Visibility,
  ?"is_strong"      : bool,    -- present and true only for 'typedef'
  ?"target_type"    : Type,    -- always present for a 'typedef'
  ?"target_fq_name" : text,    -- soft alias targeting a function or a variable
  ?"is_template"    : bool,    -- present and true for a parameterised alias
  ?"params"         : array[TemplateParam],  -- parameterised alias only
  ?"source"         : text,    -- raw K source, parameterised alias only
  ?"origin_module"  : text,    -- original lexical namespace, parameterised alias only
  ?"doc"            : DocBlock
}
```

Block-local and `private` aliases are never exported. A `typedef` never changes
the mangling of a symbol: mangled names always use the fully resolved
(alias-free) type.

A **parameterised** alias (`template<typename T> alias Vec : Array<T, 16>;`)
renames a family of types. Its renamed type contains template parameter
placeholders and therefore cannot be expressed as a resolved `Type`: it is
round-tripped as raw K source text in `source`, exactly like a `TemplateDef`,
and re-parsed by the importing compiler. `target_type` and `target_fq_name` are
then absent; `params` is informative only (documentation tooling), the compiler
rebuilds the parameters from `source`.
`origin_module` preserves the alias's original declaration namespace across
re-export. When absent, the namespace part of `fq_name` is used. Parameter
arguments resolve at the use site; defaults and non-parameter target names
resolve in that declaration namespace. This optional field remains in schema 0.1
and has the same meaning in JSON.

---

## Documentation payloads

```
DocBlock = {
  "brief"       : text,
  "description" : text
}

DocFunction = DocBlock + {
  ?"params"          : array[{ "name": text, "description": text }],
  ?"returns"         : text,
  ?"throws"          : array[{ "type_name": text, "description": text }],
  ?"template_params" : array[{ "name": text, "description": text }],
  ?"tags"            : array[{ "tag": text, "value": text }]
}
```

---

## Type encoding

Types are encoded as inline CBOR maps, distinguished by the `"kind"` key.

```
Type =
  { "kind": "void"  }
| { "kind": "bool"  }
| { "kind": "char"  }
| { "kind": "int",   "bits": uint, "signed": bool }
| { "kind": "float", "bits": uint }
| { "kind": "ref",    "inner": Type }
| { "kind": "ptr",    "inner": Type }
| { "kind": "link",   "inner": Type }
| { "kind": "view", "inner": Type }
| { "kind": "const",  "inner": Type }
| { "kind": "array",  "elem": Type }
| { "kind": "sized_array", "elem": Type, "size": uint }
| { "kind": "callable", "addresser": text, "ret": Type?, "params": array[Type],
|   "throws": array[Type]?, "member_of": text? }
| { "kind": "aggregate", "fq_name": text }
| { "kind": "enum", "fq_name": text }
| { "kind": "alias", "fq_name": text }
| { "kind": "template_param", "name": text }
| { "kind": "generic_ref", "name": text, "args": array[Type] }
| { "kind": "erased_param" }
```

`alias` references an exported strong alias (`typedef`) by its fully-qualified
K name. Only a strong alias is referenced this way: it is nominally distinct
from the type it renames. A soft alias (`alias`) is fully transparent and is
always encoded as the type it renames.

`template_param` references a template parameter by name (e.g. `T`) as it
appears inside an uninstantiated template's own declaration. The name must
identify a type parameter of the enclosing template, not a value parameter;
concrete declarations must not contain `template_param`.

`erased_param` is the erased stand-in of a generic type parameter: the opaque pointer
(`byte*` at the LLVM level) that every type parameter of a `generic<...>` declaration is
replaced by in its single synthesised body. It appears in the signatures of the exported
synthesis of a generic aggregate or function (e.g. `T*` is `ptr{erased_param}`), so that an
importing module can tell an erased parameter from a `byte*` written by the user.

`generic_ref` references another named type applied with template type
arguments, as it appears inside an uninstantiated template's own declaration
(e.g. the member type `MultiSlot<T>` inside `template<typename T> class
Vector`). Unlike `aggregate`, the referenced name may not resolve to a
concrete aggregate outside of an instantiation context — it can name another
template (own or imported) that has not been (and may never be)
instantiated with concrete arguments. Each entry in `args` is itself a full
`Type`, so nested template-parameter references (e.g. `Node<T>` inside
`List<T>`) are preserved structurally. Only type arguments are represented;
a non-type (value) argument in such a nested reference falls back to a
`void` placeholder entry. Consumers must preserve the order and recursive
structure of the arguments; a `void` placeholder does not encode the original
value and must not be treated as a recoverable template argument.

---

## Visibility (enum)

```
0 = public
1 = protected
```

Encoded as a CBOR uint.

---

## Param

```
Param = {
  "name" : text,
  "type" : Type,
  ? "is_varargs" : bool,
  ? "is_ffi_cstring" : bool,
  ? "default_source" : text
}
```

`default_source` is the K default-argument expression defined by `KdiParam`
in the abstract schema. Absence means the parameter is required. It has the
same declaration-scope semantics as JSON and does not affect the ABI. The
optional field is part of schema version `0.1`.

---

## Variable

```
Variable = {
  "name"             : text,
  "fq_name"          : text,
  "visibility"       : Visibility,
  "type"             : Type,
  ?"is_const"        : bool,       -- omitted when false
  ?"is_thread_local" : bool,       -- omitted when false
  "mangled_name"     : text,
  ?"doc"             : DocBlock
}
```

---

## Function

```
Function = {
  "name"         : text,
  "fq_name"      : text,
  "visibility"   : Visibility,
  ?"is_static"   : bool,
  ?"is_extern"   : bool,          -- absent means false
  "return_type"  : Type,
  "params"       : array[Param],
  "mangled_name" : text,
  "llvm_def"     : text,          -- mandatory LLVM IR prototype, e.g.
                                  -- "declare i32 @_ZN3foo3barEi(i32)"
  ?"doc"         : DocFunction
  ?"redirect_target" : RedirectTarget
}
```

`is_extern` and parameter `is_ffi_cstring` have the semantics and false
defaults defined in the abstract schema. If present they must be booleans.
Producers emit `is_extern`; native declarations use the exact C symbol in
`mangled_name`, including in signature-only generic records. Old unmarked
records do not establish native versus K classification for a changed observer
ABI; rebuild producers and consumers together.
Concrete native prototypes must be parseable or provably equivalent to the
resolved signature; unprovable declarations are rejected with a diagnostic.

---

## Method

```
Method = {
  "name"             : text,
  "fq_name"          : text,
  "visibility"       : Visibility,
  ?"is_static"       : bool,
  ?"is_extern"       : bool,   -- absent means false; native methods are static
  ?"is_const_member" : bool,
  ?"is_virtual"      : bool,
  ?"is_abstract"     : bool,
  ?"is_final"        : bool,
  ?"is_deleted"      : bool,   -- absent means false; deleted methods have no callable implementation
  ?"is_private"      : bool,   -- private deleted method metadata; absent means false
  ?"vtable_slot"     : uint,   -- omitted when -1
  "return_type"      : Type,
  "params"           : array[Param],
  "mangled_name"     : text,   -- may be empty when deleted; provider linkage symbol of the
                               -- emitted body (a same-mangling covariant twin keeps its own
                               -- symbol, see kdi-schema-abstract.md)
  "llvm_def"         : text,   -- empty for deleted methods; otherwise bodiless `declare` prototype
  ?"doc"             : DocFunction
  ?"redirect_target" : RedirectTarget
}
```

`is_private` overrides `visibility`. Producers use `protected` as the legacy
visibility fallback, but pre-extension 0.1 readers ignore these flags and may
accept a deleted operation or fail during linking. Regenerate older descriptors
and use an updated reader to enforce copy restrictions; the extension is not
fail-closed for old readers. If present, `is_deleted` and `is_private` must be
booleans; other values must be rejected.

### RedirectTarget

```
RedirectTarget = {
  "symbol"          : text,
  "is_member"       : bool,
  ?"receiver_type"  : Type
}
```

Both `symbol` and the boolean `is_member` are mandatory when the object is
present. `receiver_type` preserves a validated receiver binding at effective
argument zero, including a first explicit argument of a free source and a
flattened chain whose endpoints are both free. It must be an aggregate reference
type and is required whenever either endpoint has an implicit receiver.
The callable linkage `mangled_name` and matching `llvm_def` remain distinct from
the actual provider identity. An imported re-export retains the existing entry
symbol rather than creating an alias to an external declaration.
These fields have identical JSON keys and semantics;
see the abstract schema's redirect provider contract. Schema version `0.1`
is unchanged.

---

## Constructor

```
Constructor = {
  "visibility"           : Visibility,
  ?"is_copy_constructor" : bool,
  ?"is_member_template_instance" : bool, -- absent means false
  ?"is_defaulted"        : bool,
  ?"is_deleted"          : bool,
  ?"is_private"          : bool,   -- private deleted constructor metadata; absent means false
  "params"               : array[Param],
  "mangled_name"         : text,     -- C1 variant; may be empty when deleted
  "mangled_name_c2"      : text,     -- C2 (base-object) variant; empty when deleted or when the producer
                                     -- exports no distinct C2 body (unavailable: do not infer or substitute)
  ?"throws_spec"         : array[Type], -- absent: unknown; empty: no checked exceptions
  "llvm_def"             : text,     -- empty for deleted constructors; otherwise C1 prototype
  ?"doc"                 : DocFunction
}
```

`is_member_template_instance` records a concrete member-constructor template's
origin, independently of copy shape. Emit `true` for such a specialization;
omit false. An imported copy-shaped instance remains callable explicitly but
does not opt its class into implicit copying. Ordinary constructors declared in
an aggregate template do not acquire this flag from their enclosing specialization.
Preserve the flag on re-export and do not remove the concrete constructor record.
JSON and CBOR use the same boolean; reject non-boolean values.
Legacy absence retains the old interpretation. Older readers ignore the field,
so reliable cross-module class copy gating requires regenerated providers and an
updated importer. Schema version `0.1` is unchanged.

Updated producers include `throws_spec` for concrete constructors with resolved
contracts, including the inferred contract of a compiler-generated memberwise copy
constructor (exported even if the copy is unused in the defining module), including an empty array for an empty contract; unknown contracts
are omitted, including when an exception type cannot be exported. A template
non-generic template signature may omit unresolved exception types because its
source recipe remains authoritative. Generic aggregate signatures have no
source recipe and must preserve constructor exception types; a producer must
reject a generic signature if it cannot export that contract. Constructor
`is_deleted` and `is_private`, if present, must be booleans.
Legacy descriptors without the field do not establish an empty contract.
Regenerate their KDI and use an updated compiler to preserve constructor throws.
The current compiler model retains legacy unknown contracts but call-contract
checks do not reject them for ordinary calls, while union lifecycle operations
reject unknown constructor contracts. Older readers ignore the new field; neither
ordinary imports with an omitted contract nor older readers are exception-safe
for a throwing constructor. The schema remains `0.1` and
this extension is not fail-closed.

---

## Destructor

```
Destructor = {
  "visibility"              : Visibility,
  ?"is_virtual"             : bool,
  ?"is_compiler_generated"  : bool,
  "mangled_name"            : text,  -- D1 variant
  "mangled_name_d2"         : text,  -- D2 variant; empty when the producer exports no distinct D2
                                     -- body (unavailable: do not infer or substitute)
  "llvm_def"                : text,  -- mandatory LLVM IR prototype of D1 variant
  ?"doc"                    : DocFunction
}
```

### Constructor and destructor variants

A class that owns shared virtual bases (a virtual base anywhere in its inheritance closure)
exports two variants of each constructor and destructor. C1/D1 and D2 have the same prototype;
the C2 constructor has one additional trailing `ptr` parameter:

- C1/D1 (`mangled_name`): the complete-object variant.
  It builds (C1) or releases (D1) the shared virtual bases the object owns and delegates the
  rest to the base-object variant.
- C2/D2 (`mangled_name_c2`, `mangled_name_d2`): the base-object variant. It assumes the virtual
  bases are already live and linked by the complete-object variant. C2 appends a construction-
  context pointer to the C1 prototype; D2 does not gain a parameter.

A consumer must call C2/D2 when it initializes or destroys such a class as a base subobject of
another object, using the symbol exported by the provider and its `llvm_def`-derived prototype
(including the C2 trailing pointer). When that entry is empty, the consumer must report a
diagnostic asking for a rebuilt provider; it must not substitute the C1/D1 symbol. A consumer
that only creates, copies or uses complete objects of an imported class does not need C2/D2.
Classes without shared virtual bases export a single complete-object variant and an empty C2/D2
entry. Imported layouts remain authoritative: a consumer never recomputes the layout of an
imported class.

The trailing C2 pointer addresses a construction-context record with four pointer fields
(primary table, secondary-table array, direct-base child array, virtual-base child array)
followed by three `i64` element counts for those arrays. A null pointer is permitted for legacy
callers and retains the previous fallback behavior; it does not provide containing-layout
construction tables. Providers must validate the pointer, arrays and counts before dereferencing
them. Producers and consumers that exchange non-null contexts must be rebuilt with a matching
compiler ABI. The schema version remains `0.1`.
Persistent inline virtual-base storage changes intermediate class sizes. Affected libraries,
descriptors and consumers must be rebuilt together; schema version `0.1` alone does not establish
binary layout compatibility with older artifacts.

---

## VtableSlot

```
VtableSlot = {
  "slot_index"       : uint,
  "introducing_func" : text,    -- fq_name
  "override_symbol"  : text,    -- provider symbol; empty string if abstract
  ?"is_abstract"     : bool
}
```

---

## Thunk

```
Thunk = {
  "slot_index"       : uint,
  "real_func_symbol" : text,    -- provider symbol of the concrete override
  "this_adjustment"  : int,
  ?"needs_thunk"     : bool
}
```

---

## SecondaryVtable

```
SecondaryVtable = {
  "base_fq_name"  : text,
  "base_offset"   : uint,
  "vtable_symbol" : text,
  "thunks"        : array[Thunk]
}
```

---

## Vtable

```
Vtable = {
  "vtable_symbol" : text,
  "rtti_symbol"   : text,
  "llvm_def"      : text,           -- mandatory LLVM IR declaration of vtable global
  "slots"         : array[VtableSlot],
  "secondary"     : array[SecondaryVtable]
}
```

---

## Base

```
Base = {
  "fq_name"          : text,
  "visibility"       : Visibility,
  ?"is_virtual"      : bool,
  "base_field_index" : int,    -- -1 for virtual bases
  "byte_offset"      : uint
}
```

---

## LayoutField

Layout fields are discriminated by the `"kind"` key.

```
LayoutField =
  { "kind": "member",
    "llvm_field_index" : uint,
    "name"             : text,
    "fq_name"          : text,
    "visibility"       : Visibility,
    "type"             : Type,
    ?"is_const"        : bool,
    "mangled_name"     : text }

| { "kind": "vptr",
    "llvm_field_index" : uint,
    "vtable_symbol"    : text }

| { "kind": "vptr_secondary",
    "llvm_field_index" : uint,
    "base_fq_name"     : text,
    "vtable_symbol"    : text }

| { "kind": "base_subobject",
    "llvm_field_index" : uint,
    "base_fq_name"     : text }

| { "kind": "vbptr",
    "llvm_field_index" : uint,
    "vbase_fq_name"    : text }

| { "kind": "vbase_subobject",
    "llvm_field_index" : uint,
    "vbase_fq_name"    : text }

| { "kind": "parent_ref",
    "llvm_field_index" : uint,
    "parent_fq_name"   : text }

| { "kind": "opaque_block",
    "llvm_field_index" : uint,
    "field_count"      : uint,
    "size_bits"        : uint }
```

---

## Aggregate

```
Aggregate = {
  "kind"           : "struct" | "class" | "interface" | "annotation",
  "name"           : text,
  "fq_name"        : text,
  "mangled_name"   : text,
  "visibility"     : Visibility,
  ?"is_abstract"   : bool,
  ?"is_final"      : bool,
  ?"is_const_struct": bool,
  ?"is_static_nested": bool,
  ?"annotations"   : array[Annotation],
  ?"enclosing_fq_name": text,        -- fq_name of enclosing aggregate; omitted
                                     -- when not nested
  "bases"          : array[Base],
  ?"bases_complete": bool,           -- true when `bases` lists every declared
                                     -- direct base; absent means false
  ?"has_resource_ownership": bool,   -- lifecycle metadata; absent in legacy files
  ?"copy_policy"   : "bytewise" | "constructor" | "none",
  ?"zero_state_kind": "trivial" | "destructor" | "unsupported",
                                     -- semantics and reader rules: see
                                     -- kdi-schema-abstract.md "Lifecycle metadata";
                                     -- unknown values must be rejected
  "layout"         : array[LayoutField],
  "constructors"   : array[Constructor],
  ?"destructor"    : Destructor,
  "methods"        : array[Method],
  "static_vars"    : array[Variable],
  ?"vtable"        : Vtable,
  ?"aliases"       : array[Alias],
  "nested"         : array[Aggregate],
  "llvm_def"       : text,          -- mandatory LLVM IR struct type definition,
                                    -- e.g. "%struct.ns.Counter = type { i32*, i32 }"
  ?"doc"           : DocBlock
}
```

`llvm_def` holds the aggregate's own definition first, followed by one definition
per by-value layout dependency (one per line). The dependency lines may include the
fat callable layout `%__k.callable = type { ptr, ptr }`, which the importer also
supplies itself. An importer must therefore accept that definition in any bundle
and must reject, rather than ignore, a combined set of definitions that LLVM
refuses to parse: a partial parse leaves referenced dependencies opaque (unsized).

For a newly generated non-template aggregate, the LLVM struct name, `mangled_name` and the
`llvm_def` header are the namespace-qualified structure mangling of `fq_name`
(e.g. `_KN15visitor_fixture9container5GammaE`), so classes sharing a simple name in
different namespaces have distinct LLVM identities. The exporter emits the name of
the materialised LLVM type, so imported layouts keep their original names. Template
instantiations keep their instantiation naming. The schema stays at `0.1`; only
the text values change, with no DTO or codec change. Rebuild older KDI files
and their corresponding compiled artifacts to obtain qualified LLVM identities.

When embedded under a generic `TemplateDef.aggregate_signature`, this payload is
declaration-only: ABI fields such as `mangled_name` and `llvm_def` may be empty,
and `layout` only needs the accessible named members required for type-checking.

---

## TemplateDef

```
TemplateDef = {
  "name"        : text,
  "fq_name"     : text,
  "entity_kind" : text,
  "visibility"  : text,
  ?"is_generic" : bool,
  ?"origin_module" : text,
  ?"host_fq_name" : text,     ; member template: fully-qualified name of the hosting aggregate
  "params"      : array[TemplateParam],
  "source"      : text,
  ?"aggregate_signature" : Aggregate,
  ?"function_signature"  : Function
}
```

Rules:

* `host_fq_name` identifies the hosting (non-template) aggregate for a public or
  protected member template. With `entity_kind = "function"` it is a member function
  template; with `entity_kind` `struct`/`class`/`interface` it is an aggregate template
  nested in that host (`fq_name` is `<host>::<name>`), and the importer attaches it to
  the imported host. Classic methods retain
  their full `source` and are rebuilt in the imported host with their declared visibility.
  The host's kind remains authoritative for declaration checks (including interface
  `default` methods). Concrete classic method instances are generated locally in
  the consumer with mergeable template linkage, not as external library methods.
  Member templates of a source-backed template aggregate remain in that template's
  `source`; their concrete specializations are not emitted again as hosted
  `TemplateDef` entries. Signature-only generic aggregates remain represented by
  their `aggregate_signature`.
  A `generic<...>` method instead has an empty `source` and a `function_signature`,
  and its single erased synthesis is exported as a regular method of the host
  named `<name><generic>`.
* Classic (non-generic) templates MUST omit `is_generic` or set it to `false`,
  including bodyless intrinsic declarations with reconstructed source.
  Missing parser-captured source does not change the template category.
  Classic templates serialize their full `source` (the
  authoritative form used by the compiler to re-parse/re-instantiate the
  template cross-module) **and** a declaration-only `aggregate_signature` or
  `function_signature` matching `entity_kind`. The structured signature lets
  documentation tooling (e.g. `kditool docgen`) render a template's
  fields/constructors/methods the same way as a regular (non-template)
  aggregate/function — with template-parameter-dependent types tagged as
  `template_param` / `generic_ref` — instead of only a raw source dump.
  An uninstantiated classic template's native-call and CString signature fields
  do not establish an ABI: annotations are validated on instantiation and the
  source remains authoritative.
 Generic **aggregate** templates set `is_generic = true`, serialize an empty `source`,
  and provide `aggregate_signature`; the single erased synthesis of the aggregate is exported
  as a regular aggregate whose types use `erased_param`. Generic **function** templates set
  `is_generic = true` and keep their `source` (`function_signature` is a fallback when no
  source is available).
* `source` may include private FFI declarations in a compiler-generated
  `__kdi_private_...` namespace. These are definition-scope dependencies,
  not exported functions; importers must retain their privacy and native
  symbols across instantiation and re-export, deduplicating shared
  declarations. No additional CBOR fields or visibility values are needed.
  Prelude callable types must use canonical K syntax (`*(byte*, byte*)`,
  `!(int):int`), retain their addressers and exception contracts, and omit
  the return-type suffix for void. FFI annotations must be fully qualified;
  callable transport must not be reduced to raw C function pointers.
  Private namespace-level aggregate definitions required by those signatures,
  including typed native handles inside nested callable/result types, are carried
  as private source dependencies rather than public aggregate DTOs.
  Re-parsed templates and dependencies retain their lexical origin namespace;
  import lookup must not flatten them into the consumer root or replace their
  types with same-named consumer declarations.
* Union templates are always classic (no `union_signature` payload exists);
  they only ever serialize `source`.

---

## Enum

```
Enum = {
  "name"                : text,
  "fq_name"             : text,
  "visibility"          : Visibility,
  "underlying_type"     : Type,
  ?"object_type"         : Type,     -- aggregate ref for object-backed enums
  ?"object_table_symbol" : text,
  ?"object_table_kind"   : "runtime",
  ?"base_fq_name"        : text,
  "entries"             : array[EnumEntry],
  ?"doc"                : DocBlock
}

EnumEntry = {
  "name"                : text,
  "value"               : int,
  ?"is_default"          : bool,
  ?"object_init_members" : array[ObjectInitMember]
}

ObjectInitMember = {
  "name"                : text,
  "value"               : int
}
```

Compatibility:

- Integer-backed enums omit typed metadata fields.
- Older payloads (without typed-enum fields) remain valid and must be accepted.
- When `object_table_kind` is absent, `object_table_symbol` names the constant
  array, including in older descriptors. The value `"runtime"` identifies a
  no-argument accessor returning the initialized table address. Other values
  are invalid; integer-backed enums must not carry this field.

---

## Union

```
Union = {
  "name"                  : text,
  "fq_name"               : text,
  "mangled_name"          : text,
  "visibility"            : Visibility,
  ?"base_union"           : text,      -- base union for union inheritance
  ?"polymorphic_base"     : text,      -- base class or interface for polymorphic unions
  ?"llvm_def"             : text,
  "alternatives"          : array[UnionAlternative],
  ?"template_origin"      : TemplateOrigin,
  ?"doc"                  : DocBlock
}

UnionAlternative = {
  "name"      : text,
  "type"      : Type,
  ?"is_const" : bool
}
```

Layout rules (importer side, schema version unchanged):

- `llvm_def` is always emitted by the compiler as `%name = type { i64, [N x i8] }`
  with `N >= 1`. The CDDL keeps it optional only for the decoder; an importer must
  reject a union without it, with a malformed layout, with a non-`i64` header
  (legacy 32-bit tag layout), or whose payload is smaller than a resolvable
  alternative, and must not assume a default payload size.
- A private union nested in an exported aggregate is exported as a layout-only
  entry of the aggregate's `nested_unions` (`llvm_def` only, empty `alternatives`).
  Its lifecycle is owned by the aggregate's exported destructor and copy
  operations; importers do not create a union node for it.
- An imported aggregate with a compiler-generated destructor and no exported copy
  constructor holds hidden resources (private owners or unions) and is not
  bytewise copyable.
