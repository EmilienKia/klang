# RTTI Types

[← Standard Library](index.md)

**Module:** `k`  
**Source:** `libk/libk/src/rtti.k`, `libk/libk/src/rtti_invocation.k`
**Auto-imported:** yes (part of the base library)

This page documents the Runtime Type Information (RTTI) types provided by the
base standard library. These types form the reflection infrastructure of K,
allowing programs to inspect type metadata at runtime.

---

## Contents

1. [Overview](#1-overview)
2. [Visibility](#2-visibility)
3. [TypeInfo](#3-typeinfo)
4. [AggregateType](#4-aggregatetype)
5. [Class](#5-class)
6. [Interface](#6-interface)
7. [AnnotationType](#7-annotationtype)
8. [Annotation](#8-annotation)
9. [Function](#9-function)
10. [Unit](#10-unit)
11. [Type hierarchy](#11-type-hierarchy)
12. [Usage examples](#12-usage-examples)
13. [Meta-annotation types](#13-meta-annotation-types)
14. [Visitor API](#16-visitor-api)
15. [Exact semantic and native signatures](#17-exact-semantic-and-native-signatures)
16. [Explicit synchronous invocation](#18-explicit-synchronous-invocation)

---

## 1. Overview

Every K `class` and `interface` carries an RTTI descriptor in vtable slot 0.
The standard library provides types that let user code access this metadata
at runtime via `Object::getClass()` (for classes) or through base arrays
(for interfaces).

The RTTI system supports:

- **Type identification** — get a type's short name and fully qualified name.
- **Inheritance introspection** — enumerate base types.
- **Nested type introspection** — enumerate nested types.
- **Enclosing type introspection** — find the enclosing type (for nested types).
- **Visibility and modifiers** — query visibility, static-ness.
- **Annotation introspection** — enumerate annotations attached to a type.
- **Function introspection** — enumerate public member functions of a class or interface.
- **Namespace introspection** — enumerate locally owned child namespaces, types,
  and public free functions.
- **Unit introspection** — enumerate declarations owned by a compiler unit,
  including the root namespace and its direct types.
- **Image-owned unit views** — retrieve unit descriptors through
  `Module.units()` without assigning independent ownership to compiler-emitted
  RTTI globals.
- **Exact signatures** — inspect semantic type graphs, declared parameter
  positions/default markers, native argument mappings, and actual body
  relocations.
- **Explicit synchronous invocation** — validate and invoke an eligible
  descriptor using an ordinary `Argument[]`, optionally with a receiver,
  observer, or exact typed result destination. Current coverage and explicit
  incomplete families are listed in [section 18](#18-explicit-synchronous-invocation).

  [`Argument` and `ArgumentPack`](arguments.md) capture synchronous borrowed
  bindings and expose these exact semantic type descriptors. Capture is not
  ownership transfer; only an authorized checked take clears the original owner
  slot. Holders must not outlive or invalidate their source slots. They do not
  extend a source lifetime or provide asynchronous retention. `Function`'s
  invocation methods consume the borrowed bindings synchronously.

---

## 2. Visibility

```k
enum Visibility {
    PUBLIC = 0;
    PROTECTED = 1;
    PRIVATE = 2;
};
```

Enumerates the visibility levels of type and function declarations.

| Entry | Value | Description |
|-------|-------|-------------|
| `PUBLIC` | 0 | Accessible from any scope. |
| `PROTECTED` | 1 | Accessible from the declaring type and subclasses. |
| `PRIVATE` | 2 | Accessible only from within the declaring type. |

---

## 3. TypeInfo

```k
const interface TypeInfo {
    const getName() : const char[]?;
}
```

The base interface for all RTTI type descriptors. Provides the type's short
(unqualified) name.

### Methods

| Method | Returns | Description |
|--------|---------|-------------|
| `getName()` | `const char[]?` | Short name of the type (e.g. `"String"`, `"Object"`, `"MyClass"`). |

---

## 4. AggregateType

```k
const interface AggregateType : public TypeInfo {
    const getFullName()    : const char[]?;
    const getBases()       : const TypeInfo?[]?;
    const getNested()      : const TypeInfo?[]?;
    const getEnclosing()   : const TypeInfo?;
    const getVisibility()  : Visibility;
    const isStatic()       : bool;
}
```

Extended interface for aggregate type descriptors (classes, interfaces,
annotation types). Inherits `getName()` from `TypeInfo`.

### Methods

| Method | Returns | Description |
|--------|---------|-------------|
| `getFullName()` | `const char[]?` | Fully qualified name including module and namespaces (e.g. `"::k::String"`). |
| `getBases()` | `const TypeInfo?[]?` | Array of base type descriptors, or `null` if no bases. |
| `getNested()` | `const TypeInfo?[]?` | Array of nested type descriptors, or `null` if none. |
| `getEnclosing()` | `const TypeInfo?` | Enclosing type descriptor, or `null` if this is a top-level type. |
| `getVisibility()` | `Visibility` | Declared visibility of this type. |
| `isStatic()` | `bool` | `true` if this is a `static` nested type. |

---

## 5. Class

```k
final const class Class : public AggregateType
```

RTTI descriptor for class types. Each concrete class has exactly one
`Class` instance, generated by the compiler and stored in vtable slot 0.

### Fields (private)

| Field | Type | Description |
|-------|------|-------------|
| `name` | `const char[]?` | Short class name. |
| `fullName` | `const char[]?` | Fully qualified class name. |
| `bases` | `const TypeInfo?[]?` | Array of base type descriptors. |
| `nested` | `const TypeInfo?[]?` | Array of nested type descriptors. |
| `enclosing` | `const TypeInfo?` | Enclosing type descriptor (or `null`). |
| `flags` | `unsigned int` | Packed bit-flags (visibility + is_static). |
| `annotations` | `const Annotation?[]?` | Annotation instances attached to this class. |

### Methods

All methods from `AggregateType`, plus:

| Method | Returns | Description |
|--------|---------|-------------|
| `getAnnotations()` | `const Annotation?[]?` | Array of annotation instances, or `null` if unannotated. |
| `getFunctions()` | `const Function?[]?` | Array of public member function descriptors, or `null` if the class has no public member functions. Constructors and destructors are excluded. |
| `getSemanticType()` | `const rtti::Type?` | Exact semantic graph for this aggregate; see section 17. |

### Flags layout

| Bits | Meaning |
|------|---------|
| 0–1 | Visibility (matches `Visibility` enum: 0=PUBLIC, 1=PROTECTED, 2=PRIVATE). |
| 2 | `is_static` — `1` if the class is a `static` nested type. |
| 3+ | Reserved for future use. |

> **Implementation note:** The `functions` array is stored in the RTTI struct
> at a fixed byte offset past the K-level fields. It is read by a C runtime
> helper (`__k_class_get_functions`) to avoid a circular struct dependency
> between `Function` (which references `AggregateType`) and `Class` (which
> would reference `Function`).

---

## 6. Interface

```k
final const class Interface : public AggregateType
```

RTTI descriptor for interface types. Structure and API are identical to
`Class`.

### Fields (private)

Same as `Class`.

### Methods

Same as `Class`, including `getAnnotations()`, `getFunctions()`, and
`getSemanticType()`.

---

## 7. AnnotationType

```k
final const class AnnotationType : public AggregateType
```

RTTI descriptor for annotation types. Each annotation type declared in a
K program has exactly one `AnnotationType` instance, generated by the
compiler.

### Fields (private)

| Field | Type | Description |
|-------|------|-------------|
| `name` | `const char[]?` | Short annotation type name. |
| `fullName` | `const char[]?` | Fully qualified annotation type name. |
| `bases` | `const TypeInfo?[]?` | Base type descriptors (if any). |
| `nested` | `const TypeInfo?[]?` | Nested type descriptors (if any). |
| `enclosing` | `const TypeInfo?` | Enclosing type descriptor (or `null`). |
| `flags` | `unsigned int` | Packed bit-flags (visibility + is_static). |
| `annotations` | `const Annotation?[]?` | Meta-annotation instances attached to this annotation type. |

### Methods

All methods from `AggregateType`, plus:

| Method | Returns | Description |
|--------|---------|-------------|
| `getAnnotations()` | `const Annotation?[]?` | Array of meta-annotation instances attached to this annotation type, or `null` if unannotated. Used to inspect meta-annotations (`@Retention`, `@Inherited`, `@Target`) at runtime. |

---

## 8. Annotation

```k
const class Annotation {
public:
    final const getAnnotationType() : const AnnotationType&;
}
```

Root base class for all annotation instances. Every annotation type
implicitly inherits from `Annotation`.

### Methods

| Method | Returns | Description |
|--------|---------|-------------|
| `getAnnotationType()` | `const AnnotationType&` | Returns the `AnnotationType` descriptor for the concrete annotation type. Reads vtable slot 0 (RTTI pointer). |

The method is declared `final` — it cannot be overridden. It delegates to
the C runtime helper `__k_annotation_get_type()` which extracts the RTTI
pointer from the annotation instance's vtable.

---

## 9. Function

```k
final const class Function {
    name        : const char[]?;
    fullName    : const char[]?;
    owner       : const AggregateType?;
    flags       : unsigned int;
    annotations : const Annotation?[]?;

    const getName()        : const char[]?;
    const getFullName()    : const char[]?;
    const getOwner()       : const AggregateType?;
    const getVisibility()  : Visibility;
    const isStatic()       : bool;
    const isMember()       : bool;
    const getAnnotations() : const Annotation?[]?;
}
```

RTTI descriptor for a function (member or free). Each public function in a
class, interface, or compilation unit has a `Function` instance synthesized
by the compiler.

The `Function` class does **not** implement `TypeInfo` — it describes a
function, not a type.

### Scope

- **Member functions** — public methods of a class or interface (both static
  and non-static). Constructors and destructors are excluded.
- **Free functions** — public non-member functions defined at namespace or
  module level. Accessible via `Unit::getFunctions()`.

### Fields (private)

| Field | Type | Description |
|-------|------|-------------|
| `name` | `const char[]?` | Short (unqualified) function name. |
| `fullName` | `const char[]?` | Fully qualified name (e.g. `"::mymod::Foo::bar"`). |
| `owner` | `const AggregateType?` | Enclosing class or interface, or `null` for free functions. |
| `flags` | `unsigned int` | Packed bit-flags (see below). |
| `annotations` | `const Annotation?[]?` | Annotations applied to this function, or `null` if none. |

### Methods

| Method | Returns | Description |
|--------|---------|-------------|
| `getName()` | `const char[]?` | Short name (e.g. `"bar"`). |
| `getFullName()` | `const char[]?` | Fully qualified name (e.g. `"::mymod::Foo::bar"`). |
| `getOwner()` | `const AggregateType?` | Owning aggregate, or `null` for free functions. |
| `getVisibility()` | `Visibility` | Declared visibility (currently always `PUBLIC`). |
| `isStatic()` | `bool` | `true` if the function is declared `static`. |
| `isMember()` | `bool` | `true` if the function is a member of a class or interface. |
| `getAnnotations()` | `const Annotation?[]?` | Annotations applied to this function, or `null`. |
| `getParameters()` | `const Parameter?[]?` | Declared parameters in source order, excluding the receiver. |
| `getSignature()` | `const rtti::Signature?` | Exact semantic and native signature metadata. |
| `getReturnType()` | `const rtti::Type?` | Exact return type, including an explicit `VOID` descriptor. |
| `getArity()` | `unsigned int` | Full declared parameter count; source defaults do not reduce it. |

### Flags layout

| Bits | Meaning |
|------|---------|
| 0–1 | Visibility (matches `Visibility` enum: 0=PUBLIC, 1=PROTECTED, 2=PRIVATE). |
| 2 | `is_static` — `1` if the function is declared `static`. |
| 3 | `is_member` — `1` if the function belongs to a class or interface. |
| 4+ | Reserved for future use. |

### Compiler synthesis

The compiler emits one `Function` RTTI global for each qualifying function.
The mangled symbol name follows the pattern `_KTRFN<fq_name>E`.

Only **public** functions are exposed. Private and protected methods are
excluded from the RTTI to limit binary size and avoid exposing implementation
details.

---

## 10. Constructor

```k
final const class Constructor {
    paramCount  : int;
    annotations : const Annotation?[]?;

    const getParamCount()  : int;
    const getAnnotations() : const Annotation?[]?;
}
```

RTTI descriptor for class constructors. Each public, user-defined (non
compiler-generated, non-deleted) constructor produces one `Constructor`
instance in the owning class's RTTI.

### Fields (private)

| Field | Type | Description |
|-------|------|-------------|
| `paramCount` | `int` | Number of parameters (excluding the implicit `this`). |
| `annotations` | `const Annotation?[]?` | Annotations applied to this constructor, or `null` if none. |

### Methods

| Method | Returns | Description |
|--------|---------|-------------|
| `getParamCount()` | `int` | Number of user-facing parameters. |
| `getAnnotations()` | `const Annotation?[]?` | Annotations applied to this constructor, or `null`. |

### Compiler synthesis

The compiler emits one `Constructor` RTTI global for each qualifying
constructor of a class. Constructors that are `-> default`
(compiler-generated), `-> delete` (deleted), or non-public are excluded.

Annotations on constructors are validated against `@Target` using the
`CONSTRUCTOR` element type (not `FUNCTION`). Constructors are not
considered regular functions for `@Target` purposes.

Interfaces do not expose constructors.

---

## 11. Unit

```k
final const class Namespace {
    name       : const char[]?;
    fullName   : const char[]?;
    parent     : const Namespace?;
    unit       : const Unit?;
    namespaces : const Namespace?[]?;
    types      : const TypeInfo?[]?;
    functions  : const Function?[]?;
    annotations : const Annotation?[]?;

    const getName()       : const char[]?;
    const getFullName()   : const char[]?;
    const getParent()     : const Namespace?;
    const getUnit()       : const Unit?;
    const getNamespaces() : const Namespace?[]?;
    const getTypes()      : const TypeInfo?[]?;
    const getFunctions()  : const Function?[]?;
    const getAnnotations() : const Annotation?[]?;
}

final const class Unit {
    name          : const char[]?;
    fullName      : const char[]?;
    functions     : const Function?[]?;
    rootNamespace : const Namespace?;
    types         : const TypeInfo?[]?;
    annotations   : const Annotation?[]?;

    const getName()        : const char[]?;
    const getFullName()    : const char[]?;
    const getFunctions()   : const Function?[]?;
    const getRootNamespace() : const Namespace?;
    const getTypes()       : const TypeInfo?[]?;
    const getAnnotations() : const Annotation?[]?;
}
```

`Unit` describes one compiler model unit, not one source file. When several K
source inputs are merged into the same compiler unit, they share one unit
descriptor. Its root namespace is always present, including when the unit has
no user declarations.

`Namespace` describes a namespace owned by that unit. Its root namespace has
an empty local name and empty full name; nested namespace names are relative
and fully qualified respectively. Namespace inventories contain only direct
declarations: imported declarations are excluded, and nested aggregate types
remain owned by their enclosing aggregate rather than being repeated in a
namespace's type list. A namespace in one unit is distinct from a namespace
with the same qualified name in another unit.

Empty inventories are represented by a null array pointer. These arrays are
immutable compiler-emitted metadata; navigation does not transfer ownership
of the descriptor storage. A unit discovered from a native image is exposed
through `UnitView`, which retains the owning `Module`. `getDescriptor()` and
all namespace, type, and function references reached through that descriptor
are borrowed; keep the `UnitView` alive while using them. The current runtime
keeps images process-resident and has no unload operation, but clients must
observe this lease rule so navigation remains safe if releasable residency is
introduced later. Imported declarations are not part of a unit's direct
inventory and must not be treated as owned by that unit's image.

### Fields (private)

| Field | Type | Description |
|-------|------|-------------|
| `name` | `const char[]?` | Short module name (e.g. `"mymod"`). |
| `fullName` | `const char[]?` | Fully qualified module name (e.g. `"::mymod"`). |
| `functions` | `const Function?[]?` | Array of public free function descriptors, or `null`. |
| `rootNamespace` | `const Namespace?` | Non-null root namespace descriptor for the unit. |
| `types` | `const TypeInfo?[]?` | Direct types in the root namespace, or `null`. |
| `annotations` | `const Annotation?[]?` | Runtime-retained module annotations, or `null`. |

### Methods

| Method | Returns | Description |
|--------|---------|-------------|
| `getName()` | `const char[]?` | Short module name. |
| `getFullName()` | `const char[]?` | Fully qualified module name. |
| `getFunctions()` | `const Function?[]?` | Array of public non-member function descriptors, or `null` if none. |
| `getRootNamespace()` | `const Namespace?` | The unit's root namespace. |
| `getTypes()` | `const TypeInfo?[]?` | Direct type descriptors in the root namespace. |
| `getAnnotations()` | `const Annotation?[]?` | Runtime-retained module annotations, or `null`. |

### Namespace fields and methods

| Field | Type | Description |
|-------|------|-------------|
| `name` | `const char[]?` | Local name; empty for the root namespace. |
| `fullName` | `const char[]?` | Fully qualified name; empty for the root namespace. |
| `parent` | `const Namespace?` | Parent namespace, or `null` for the root. |
| `unit` | `const Unit?` | Unit that owns this namespace. |
| `namespaces` | `const Namespace?[]?` | Direct child namespaces, or `null` if none. |
| `types` | `const TypeInfo?[]?` | Direct class, interface, and annotation types, or `null` if none. |
| `functions` | `const Function?[]?` | Direct public free functions, or `null` if none. |
| `annotations` | `const Annotation?[]?` | Runtime-retained named namespace annotations, or `null`. |

| Method | Returns | Description |
|--------|---------|-------------|
| `getName()` | `const char[]?` | Local namespace name. |
| `getFullName()` | `const char[]?` | Fully qualified namespace name. |
| `getParent()` | `const Namespace?` | Parent namespace, or `null` for the root. |
| `getUnit()` | `const Unit?` | Owning compiler unit. |
| `getNamespaces()` | `const Namespace?[]?` | Direct child namespaces. |
| `getTypes()` | `const TypeInfo?[]?` | Direct types. |
| `getFunctions()` | `const Function?[]?` | Direct public free functions. |
| `getAnnotations()` | `const Annotation?[]?` | Runtime-retained namespace annotations, or `null`. |

### Compiler synthesis

The compiler emits one `Unit` RTTI global per compiler unit. The mangled symbol
name follows the pattern `_KTRUN<module_name>E`.

---

## 12. Type hierarchy

```
TypeInfo (interface)
  └── AggregateType (interface)
        ├── Class (final const class)
        ├── Interface (final const class)
        └── AnnotationType (final const class)

Annotation (const class)
  └── <user annotation types>

Function (final const class)

Namespace (final const class)

Unit (final const class)
```

All three concrete descriptor types (`Class`, `Interface`, `AnnotationType`)
implement `AggregateType` and therefore `TypeInfo`.

`Annotation` is a separate hierarchy: it is the base for user-defined
annotation instances (not for type descriptors).

`Function`, `Namespace`, and `Unit` are standalone classes — they do not
implement `TypeInfo` and are not part of the type descriptor hierarchy. They
describe functions, namespaces, and compiler units, respectively.

---

## 14. Usage examples

### Get the class name of an object

```k
import k;

test() : int {
    s : k::String("hello");
    name : k::String(s.getClass().getName());
    expected : k::String("String");
    if (name == expected) return 42;
    return 0;
}
```

### Get the fully qualified name

```k
import k;

test() : int {
    s : k::String("hello");
    fqn : k::String(s.getClass().getFullName());
    expected : k::String("::k::String");
    if (fqn == expected) return 42;
    return 0;
}
```

### Enumerate base types

```k
import k;

test() : int {
    s : k::String("hello");
    bases : const k::TypeInfo?[]? = s.getClass().getBases();
    if (bases == null) return 0;
    // String inherits from Object, so bases->size == 1
    return bases->size;   // → 1
}
```

### Polymorphic type identification

```k
import k;

get_class_name(o : k::Object&) : k::String {
    result : k::String(o.getClass().getName());
    return result;
}

test() : int {
    s : k::String("hello");
    name : k::String = get_class_name(s);
    expected : k::String("String");
    if (name == expected) return 42;
    return 0;
}
```

### Check for annotations

```k
import k;

annotation Marker {}

@Marker
class Target {
    public Target() {}
    public dummy() : int { return 0; }
}

test() : int {
    t : Target;
    anns : const k::Annotation?[]? = t.getClass().getAnnotations();
    if (anns == null) return 0;
    ann : const k::Annotation? = anns[0];
    if (ann == null) return 1;
    name : k::String(ann->getAnnotationType().getName());
    expected : k::String("Marker");
    if (name == expected) return 42;
    return 2;
}
```

### Inspect nested types

```k
import k;

class Outer {
    public Outer() {}
    public dummy() : int { return 0; }
    class Inner {
        public Inner() {}
        public value() : int { return 7; }
    }
}

test() : int {
    o : Outer;
    nested : const k::TypeInfo?[]? = o.getClass().getNested();
    if (nested == null) return 0;
    if (nested->size != 1) return 1;
    inner : const k::TypeInfo? = nested[0];
    if (inner == null) return 2;
    name : k::String(inner->getName());
    expected : k::String("Inner");
    if (name == expected) return 42;
    return 3;
}
```

### Enumerate public member functions

```k
import k;

class Calculator {
    public Calculator() {}
    public add() : int { return 0; }
    public sub() : int { return 0; }
    public mul() : int { return 0; }
}

test_count() : int {
    c : Calculator;
    fns : const k::Function?[]? = c.getClass().getFunctions();
    if (fns == null) return 0;
    return fns->size;   // → 3
}

test_name() : int {
    c : Calculator;
    fns : const k::Function?[]? = c.getClass().getFunctions();
    if (fns == null) return 0;
    fn : const k::Function? = fns[0];
    if (fn == null) return 1;
    name : k::String(fn->getName());
    expected : k::String("add");
    if (name == expected) return 42;
    return 2;
}
```

### Inspect function properties

```k
import k;

class Service {
    public Service() {}
    public static create() : int { return 1; }
    public process() : int { return 2; }
}

test() : int {
    s : Service;
    fns : const k::Function?[]? = s.getClass().getFunctions();
    if (fns == null) return 0;
    // Count static methods
    count : int = 0;
    idx : int = 0;
    while (idx < fns->size) {
        fn : const k::Function? = fns[idx];
        if (fn != null) {
            if (fn->isStatic()) count = count + 1;
        }
        idx = idx + 1;
    }
    return count;   // → 1 (only "create" is static)
}
```

### Get the owner of a function

```k
import k;

class Widget {
    public Widget() {}
    public doStuff() : int { return 0; }
}

test() : int {
    w : Widget;
    fns : const k::Function?[]? = w.getClass().getFunctions();
    if (fns == null) return 0;
    fn : const k::Function? = fns[0];
    if (fn == null) return 1;
    owner : const k::AggregateType? = fn->getOwner();
    if (owner == null) return 2;
    name : k::String(owner->getName());
    expected : k::String("Widget");
    if (name == expected) return 42;
    return 3;
}
```

### Enumerate constructors of a class

```k
import k;

class Shape {
    public Shape() {}
    public Shape(sides : int) {}
    public Shape(sides : int, color : int) {}
    public area() : int { return 0; }
}

test_count() : int {
    s : Shape;
    ctors : const k::Constructor?[]? = s.getClass().getConstructors();
    if (ctors == null) return 0;
    return ctors->size;   // → 3
}

test_params() : int {
    s : Shape;
    ctors : const k::Constructor?[]? = s.getClass().getConstructors();
    if (ctors == null) return 0;
    c : const k::Constructor? = ctors[2];
    if (c == null) return 1;
    return c->getParamCount();   // → 2
}
```

### Inspect function parameters

```k
import k;

class Calc {
    public Calc() {}
    public add(a : int, b : int) : int { return a + b; }
}

test_count() : int {
    c : Calc;
    fns : const k::Function?[]? = c.getClass().getFunctions();
    if (fns == null) return 0;
    fn : const k::Function? = fns[0];
    if (fn == null) return 1;
    params : const k::Parameter?[]? = fn->getParameters();
    if (params == null) return 2;
    return params->size;   // → 2
}

test_name() : int {
    c : Calc;
    fns : const k::Function?[]? = c.getClass().getFunctions();
    if (fns == null) return 0;
    fn : const k::Function? = fns[0];
    if (fn == null) return 1;
    params : const k::Parameter?[]? = fn->getParameters();
    if (params == null) return 2;
    p : const k::Parameter? = params[0];
    if (p == null) return 3;
    name : k::String(p->getName());
    expected : k::String("a");
    if (name == expected) return 42;
    return 4;
}
```

### Inspect constructor parameters

```k
import k;

class Point {
    public Point(x : int, y : int) {}
    public dummy() : int { return 0; }
}

test_count() : int {
    p : Point(0, 0);
    ctors : const k::Constructor?[]? = p.getClass().getConstructors();
    if (ctors == null) return 0;
    c : const k::Constructor? = ctors[0];
    if (c == null) return 1;
    params : const k::Parameter?[]? = c->getParameters();
    if (params == null) return 2;
    return params->size;   // → 2
}

test_name() : int {
    p : Point(0, 0);
    ctors : const k::Constructor?[]? = p.getClass().getConstructors();
    if (ctors == null) return 0;
    c : const k::Constructor? = ctors[0];
    if (c == null) return 1;
    params : const k::Parameter?[]? = c->getParameters();
    if (params == null) return 2;
    p0 : const k::Parameter? = params[0];
    if (p0 == null) return 3;
    name : k::String(p0->getName());
    expected : k::String("x");
    if (name == expected) return 42;
    return 4;
}
```

---

## 15. Meta-annotation types

**Namespace:** `k::annotations`  
**Source:** `libk/libk/src/annotations.k`

The K standard library provides three meta-annotation types that control
how the compiler processes annotation instances. They are declared in the
`k::annotations` namespace and are automatically available in every K
module (via the implicit `import k;`).

All three meta-annotations are themselves annotated with
`@Retention(Policy::RUNTIME)` and `@Target({ElementType::ANNOTATION})`,
making them available for runtime inspection and restricted to annotation
type declarations.

### 15.1. Retention

```k
@Retention(Policy::RUNTIME)
@Target({ElementType::ANNOTATION})
annotation Retention {
    enum Policy { SOURCE; RUNTIME; };
    policy : Policy = Policy::RUNTIME;
}
```

Controls whether instances of the annotated annotation type are emitted into
the binary as RTTI metadata.

#### Inner enum `Retention.Policy`

| Entry | Value | Description |
|-------|-------|-------------|
| `SOURCE` | 0 | Annotation kept in compiler model only — not emitted to binary. |
| `RUNTIME` | 1 | Annotation emitted as an LLVM global constant in the RTTI. Default. |

#### Field

| Field | Type | Default | Description |
|-------|------|---------|-------------|
| `policy` | `Policy` | `Policy::RUNTIME` | The retention policy. |

### 15.2. Inherited

```k
@Retention(Policy::RUNTIME)
@Target({ElementType::ANNOTATION})
annotation Inherited {}
```

Marker meta-annotation. When applied to an annotation type, instances of that
annotation are automatically propagated from a base class to its derived
classes (via class inheritance only — not interface implementation).

If the derived class explicitly provides its own instance of the same
annotation type, the explicit instance replaces the inherited one.

No fields.

### 15.3. Target

```k
@Retention(Policy::RUNTIME)
@Target({ElementType::ANNOTATION})
annotation Target {
    enum ElementType { CLASS; INTERFACE; ANNOTATION; FUNCTION; CONSTRUCTOR; };
    value : ElementType[];
}
```

Restricts the kinds of program elements to which the annotated annotation
type may be applied. The compiler checks this at compile time and emits
error `0x0609` on violations.

#### Inner enum `Target.ElementType`

| Entry | Value | Description |
|-------|-------|-------------|
| `CLASS` | 0 | `class` declarations. |
| `INTERFACE` | 1 | `interface` declarations. |
| `ANNOTATION` | 2 | `annotation` type declarations. |
| `FUNCTION` | 3 | Function declarations (member or free). |
| `CONSTRUCTOR` | 4 | Constructor declarations. |

#### Field

| Field | Type | Description |
|-------|------|-------------|
| `value` | `ElementType[]` | Set of allowed element types. |

If `@Target` is absent from an annotation type, the annotation can be applied
to any supported element type. If present with an empty array, the annotation
cannot be applied anywhere.

---

## 16. Visitor API

`RttiVisitor` has one callback for each concrete module and RTTI descriptor
kind: application, K library, and native library modules; units; namespaces;
classes; interfaces; annotation types; functions; constructors; parameters;
and annotation instances. Each descriptor's `accept(visitor)` dispatches only
to its matching callback. `TypeInfo::accept()` preserves concrete dispatch
through a `TypeInfo&`; `Annotation::accept()` is a direct, non-virtual call,
consistent with annotation member functions not being virtual.

`RecursiveRttiVisitor` is a ready-to-subclass implementation. Its default
callbacks walk containment depth-first in this order:

- module units;
- each unit's annotations, then its root namespace;
- namespace annotations, child namespaces, direct types, then free functions;
- class annotations, nested types, functions, then constructors;
- interface annotations, nested types, then functions;
- annotation-type meta-annotations, then nested types;
- function/constructor annotations, then parameters;
- parameter annotations.

Annotations are reported as leaves. Traversal does not follow module
dependencies or linked-module edges, namespace parents/units, type bases or
enclosing types, callable owners, or an annotation's type descriptor. Unit
root types and unit functions are not separately enumerated because they are
already represented by the root namespace.

Override a protected `enterX(descriptor)` hook to return `false` and prune that
node's children. The matching `leaveX(descriptor)` hook still runs; leave hooks
are not guaranteed if a callback throws. The visitor does not catch callback
exceptions.

`walkModule(Shared<Module>)`, `walkModules(const Vector<Shared<Module>>&)`, and
`walkLinkedModules(Shared<ApplicationModule>)` retain the root module handles
for the complete walk. `walkModules` snapshots and identity-deduplicates its
root list before callbacks begin; `walkLinkedModules` uses the application's
fixed startup snapshot. Neither entry point follows dependencies implicitly.
Empty module handles are rejected with `NullDereferenceError`.
`currentModule()` returns a strong handle for the module owning the descriptor
currently being visited, including correctly restored context during nested
walks. Descriptor references passed to callbacks remain borrowed: retain
`currentModule()` (or the corresponding `UnitView`/`NamespaceView` owner) if a
descriptor must outlive the callback.

### Example: observe annotations and prune a class subtree

```k
class AnnotationCollector : public k::RecursiveRttiVisitor {
protected:
    override annotationObserved(annotationDescriptor : const k::Annotation&) : void {
        typeName : k::String(annotationDescriptor.getAnnotationType().getName());
        // Store typeName while currentModule() retains the owning image.
    }

    override enterClass(typeDescriptor : const k::Class&) : bool {
        return k::String(typeDescriptor.getName()) != k::String("Internal");
    }
}

collect(moduleHandle : k::Shared<k::Module>) {
    visitor : AnnotationCollector;
    visitor.walkModule(moduleHandle);
}
```

---

## 17. Exact semantic and native signatures

`k::rtti` contains compiler-owned, immutable metadata records. They describe
semantic types and the actual compiled K function ABI. The explicit invocation
API in [section 18](#18-explicit-synchronous-invocation) uses these records and
the separate borrowed [`Argument`](arguments.md) API. Existing
`TypeInfo`, `Class`, `Interface`, annotation, and visitor APIs remain available.
The records require [module manifest ABI 3](module.md#k-rtti-manifest).

### 17.1. Semantic type graphs

`Function.getReturnType()`, `Parameter.getType()`, and
`Class.getSemanticType()` / `Interface.getSemanticType()` lead to `rtti::Type`
graphs. A descriptor preserves semantic distinctions even when multiple types
lower to the same LLVM pointer or integer representation.

| `TypeKind` | Meaning |
|------------|---------|
| `VOID`, `PRIMITIVE` | No value, or a primitive identified by `PrimitiveKind`. |
| `CONST` | A const-qualified type. |
| `REFERENCE`, `VIEW`, `LINK`, `POINTER`, `OWNER`, `DRAIN` | The six distinct K addressers; `getElement()` identifies the referent. |
| `ARRAY`, `SIZED_ARRAY` | Unsized/sized arrays; `getElement()` identifies the element and `getExtent()` the fixed extent when sized. |
| `CALLABLE`, `MEMBER_CALLABLE` | Callable prototype/addresser, parameter/return/throws types, and an unbound member's declaring type. |
| `STRUCT`, `CLASS`, `INTERFACE`, `ANNOTATION` | Nominal aggregate identity and associated metadata. |
| `ENUM`, `UNION`, `ALIAS` | Nominal enum, union, or strong-alias identity, without erasing it to its storage type. |
| `UNRESOLVED`, `ERASED` | A recipe or erased parameter rather than a resolved concrete value type. |

Important queries:

| Methods | Contract |
|---------|----------|
| `getKind()`, `getPrimitiveKind()` | Exact kind; the primitive query is meaningful only for `PRIMITIVE`. |
| `getIdentity()`, `getNominalType()` | Display/nominal identity and, where available, the existing aggregate `TypeInfo` descriptor. Names alone do not establish representation compatibility. |
| `getNominalIdentity()` | Producer ownership, declaration key, and template origin for every nominal kind, including plain structs, enums, unions, and strong aliases. Null for structural/non-nominal kinds. |
| `getCanonical()` | Representation-canonical graph, stripping strong aliases while preserving the exact graph separately. This is not permission for a semantic conversion. |
| `isResolved()` | Whether the graph represents a resolved semantic type rather than an unresolved recipe. |
| `hasLayout()`, `getSize()`, `getAlignment()` | Complete fixed value-layout availability and compiler DataLayout-derived size/alignment in bytes. Zero size alone does not mean unavailable layout. |
| `getElement()`, `getExtent()` | Referent/element/underlying type and fixed array extent, as appropriate for the kind. |
| `getReturnType()`, `getParameterTypes()`, `getThrowsTypes()`, `getMemberOf()` | A callable's complete prototype and unbound member owner. |
| `getArrayLengthOffset()`, `getArrayLengthBitWidth()`, `getArrayDataOffset()` | Array header/data layout; an unsized array does not claim a fixed total allocation size. |
| `getAlternatives()`, `getTagOffset()`, `getPayloadOffset()` | Union alternatives, exact alternative types/tags, and compiled discriminant/payload offsets. |
| `getTemplateOrigin()` | Concrete template identity and arguments, including enclosing origin data. |
| `getLifecycle()`, `getProjections()`, `getVirtualBodies()` | Lifecycle entries and receiver/dispatch recipes described below. |

Const qualification and strong aliases do not make an unsized array's value
allocation fixed. Such descriptors report `hasLayout() == false`, even when
their size/alignment describe a native array-header prefix. Addressers to these
values retain their own complete, fixed pointer storage and report its layout.

Graphs may be recursive. Consumers must not assume that following every
reference forms a tree. The recursive visitor retains its existing containment
walk; it does not automatically traverse these graph edges. Ordinary public
field-layout introspection is not part of this API.

An erased generic synthesis can have compiled storage and ordinary executable
bodies without identifying a concrete semantic instantiation. Its type remains
unresolved; a finalized native storage layout may still be reported by
`hasLayout()`, `getSize()` and `getAlignment()`. Its lifecycle, receiver-projection
and virtual-body recipes are unavailable. Source base clauses do not establish
physical receiver subobjects. Signatures depending on that receiver report
`UNRESOLVED`, with no trusted entry or native call recipe. A concrete static
signature independent of that receiver retains its actual native metadata and
entry.

Declarations lexically contained in an uninstantiated template remain recipes,
even when they have no template parameters of their own. They must not publish
concrete layout or receiver/dispatch recipes.

A generic function's usage-site facade retains its concrete logical signature
and identifies the erased implementation symbol, but reports `UNRESOLVED`
without a trusted entry or native call recipe until that erasure binding is
supported. Erased parameters retain `ERASED` even when their physical stand-in
is pointer-shaped; they are not ordinary byte pointers. These metadata
restrictions do not affect ordinary compiled generic calls.

#### Producer-qualified nominal identity

`NominalIdentity.getOwner()` references an address-significant, immutable
`Producer` anchor for the unit/image that owns this descriptor's storage.
`Producer.getUnit()` reuses the existing image-local `Unit` root when a
producer-local relocation is supported;
`getUnitName()`, `getTarget()`, `getDataLayout()`, and `getRttiAbi()` preserve
the compiler's unit identity and ABI context. Two loaded definitions of the
same unit name do not thereby share an anchor.

`NominalIdentity.getProducer()` is the proven declaration producer for a local
declaration. `hasResolvedProducer()` is false, and `getProducer()` is null,
when an imported declaration or imported-template origin has not been bound
to its producer. The descriptor owner must **not** be substituted for that
missing declaration producer. Repeated references to the same imported model
type retain its shared semantic graph and unresolved provenance.

`getDeclaration()` is a kind-qualified symbolic declaration key, not an ABI
classifier. `getTemplateOrigin()` preserves the exact concrete and enclosing
template arguments; strong aliases keep their declaration and arguments even
when their representation-canonical type is identical.

Cross-unit/image nominal equality requires proven resolution to the same
producer declaration/instantiation and compatible manifest ABI, target,
DataLayout, and relevant native contract. Resolution must retain the owning
image, validate the producer/unit association, and disambiguate declaration
and template identity. Names, sizes, alignments, raw template-storage bytes,
or private descriptor addresses alone are not proof. A symbolic key is a
binding input, not a successful binding. These immutable records do not
implement the cross-image resolver or mutate unresolved imports into resolved
ones, and no general owning type registry is provided.

### 17.2. Parameters and declared arity

`Parameter` keeps `getName()`, `getAnnotations()`, and `accept()` and adds:

| Method | Returns | Contract |
|--------|---------|----------|
| `getPosition()` | `unsigned int` | Zero-based position in the declared parameter list, excluding the receiver. |
| `getType()` | `const rtti::Type?` | Exact semantic type, including const/addressing/ownership distinctions. |
| `getConstraints()` | `unsigned int` | Source default=1, source vararg=2, template pack expansion=4, foreign C-string annotation=8. |
| `hasSourceDefault()` | `bool` | A default was declared in source. No default expression evaluator is provided. |
| `isVararg()` | `bool` | The existing typed-vararg source marker. |

`Function.getArity()` and `Signature.getArity()` count **every** declared
parameter, including source-defaulted parameters. Every reflective call
must supply all of them explicitly. The metadata does not copy source ASTs or
generate default-evaluation helpers.

The existing typed-vararg declaration is one declared array parameter. Its
marker does not turn the actual K body into a native C variadic function and
does not implement reflective argument packing.

### 17.3. Function signatures and native entries

`rtti::Signature` provides exact return, ordered parameter and throws types,
full arity, receiver information, template origins, eligibility, and native
metadata. `getSymbol()` identifies the actual compiled symbol and `getEntry()`
is its producer-image relocation, not a generated invocation adapter.
The relocation alone does not imply eligibility.

On Linux x86-64 ELF, metadata references an existing local body through a
private, non-preemptable symbol alias. The alias has exactly the existing
definition's address and adds no executable code; it does not name a PLT entry.
Loading another `RTLD_GLOBAL` image with the same public symbol must not
substitute that image's body for the descriptor producer's body. Public symbols,
ordinary calls, and ordinary vtable slot relocations retain their existing ELF
interposition semantics and may consequently select a different image.
An undefined/imported body must not acquire a local alias or a trusted entry.
Other object formats have no verified producer-local relocation recipe here;
their externally visible entries remain absent and cannot be `DIRECT`.

`Signature.getNative()` returns a `NativeSignature` with:

- a native-description revision, the actual LLVM calling convention, target
  triple, and producer DataLayout string;
- the physical return `NativeValue` and physical argument list;
- explicit hidden-result, source-receiver, and actual body-receiver argument
  indices (`-1` if absent);
- semantic result storage size/alignment and cleanup responsibility flags.

Each `NativeValue` records its LLVM shape, integer/floating/pointer width,
allocation size/alignment, exact semantic type, attributes, and logical
parameter mapping. Negative logical indices identify the hidden result
(`-1`), receiver (`-2`), physical return (`-3`), or a nested native field
(`-4`). Physical aggregate return shapes also retain field offsets and shapes;
native arrays retain their exact extent, including zero-sized elements.
The argument mapping is captured when the compiler constructs the actual
LLVM declaration; it is not inferred from a C structure ABI.

The existing K lowering places a hidden `sret` result first, then a non-static
receiver, then declared arguments. An `sret` pointer describes transport, not
the semantic return type: the latter remains the exact aggregate type.
Static methods have no receiver entry. Primitive and addresser arguments keep
their individual semantics even when their native storage shapes match.

Redirects retain the alias's full declared parameter list and source receiver,
but native semantic types and owner-cleanup flags describe the actual provider.
`getReceiverIndex()` locates the source implicit receiver;
`getBodyReceiverIndex()` locates the actual body's implicit receiver. A
member-to-free redirect can therefore have indices `0` and `-1`; the inverse
can have `-1` and `0`. The physical argument mapping preserves source parameter
positions across both forms.

A receiver projection binding is explicitly marked by native-value flag 128
(`requiresReceiverProjection()`). It can apply to an implicit source receiver
or explicit parameter zero, including transitively flattened aliases whose
source and final provider are both free functions. The source semantic type,
actual provider semantic type, and existing type projection graph describe
the adjustment. Such bindings require the compiler's validated receiver
contract; matching LLVM pointer shapes do not authorize them. Other parameters
and return types remain semantically exact, and provider throws must be covered
by the source declaration. Reflection emits no executable projection helper.

Physical flags describe `sret` (1), `byval` (2), sign extension (4), zero
extension (8), `inreg` (16), `noalias` (32), and transferred-owner callee
cleanup (64), plus validated receiver projection (128). Native-signature flags describe callee owner cleanup (1),
caller result cleanup (2), an unverified imported declaration (4), and native
variadic status (8, also exposed by `isVariadic()`). The native engine requires
signature flag 1 exactly when some native argument carries physical flag 64 (never
together with 128); any mismatch is invalid metadata, and flag 64 on a non-pointer
cell is rejected.
Cleanup metadata does not grant access to private or deleted operations.

### 17.4. Eligibility and unsupported shapes

`Signature.getEligibility()` is explicit:

| `Eligibility` | Meaning |
|---------------|---------|
| `DIRECT` | A concrete actual K entry and supported native recipe are described. |
| `VIRTUAL_ONLY` | An abstract virtual declaration requires a concrete selected body; it is not a null raw-call target. |
| `DELETED` | The declaration is deleted. |
| `UNRESOLVED` | A template recipe, erased receiver, or generic facade has no supported concrete binding for this signature. |
| `NO_ENTRY` | There is no actual compiled body available. |
| `BY_VALUE_AGGREGATE_INPUT` | Aggregate-valued input preparation is deferred. |
| `UNSUPPORTED_NATIVE_TYPE` | The actual native shape/attributes are described but are not supported by the current direct-call recipe. |
| `UNSUPPORTED_ABI` | The target/calling convention is outside the verified native recipe. |
| `FOREIGN` | A foreign-C declaration belongs to the separate public FFI contract. |
| `PRODUCER_METADATA_REQUIRED` | A consumer-side imported declaration is not authoritative producer native metadata. |
| `INCOMPATIBLE_PROVIDER` | The source/provider semantic or registered-entry contract cannot be verified; no callable entry is published. |

The currently verified native recipe is Linux x86-64, little-endian,
64-bit pointers and the ordinary LLVM C calling convention, with scalar and
pointer physical arguments, exact 128-bit integers, `sret` aggregate results,
and direct non-owning callable results. This does **not**
defer semantic aggregate returns or aggregate references, views, links,
pointers, owners, or drains. By-value aggregate inputs, including existing
fat callable values, remain explicitly ineligible. Other unverified native
shapes, such as arbitrary direct LLVM aggregate returns, retain their exact
native descriptors and an unsupported reason;
they must not be silently reclassified as pointer/scalar calls.
This unsupported status describes provisional native-backend coverage, not a
semantic exclusion. Direct invocation support must cover all primitive values,
including 128-bit integers, and all aggregate returns, including direct native
callable returns. Only by-value aggregate inputs are deferred.

### 17.5. Receiver, dispatch, and lifecycle data

`Signature.getReceiver()` identifies the declaring type, const qualification,
virtual flag, and slot. A concrete type's `getVirtualBodies()` describes each
selected actual body, its receiver type, source subobject/concrete vtable, and
a `ReceiverProjection`. The concrete vtable disambiguates repeated base
subobjects. An imported type can report `hasExternalVirtualBodies()` when the
consumer requires the producer's complete body map.

The published concrete-vtable address also references the producer's existing
table through a private, non-preemptable data alias on Linux x86-64 ELF.
Body-map signatures describe the producer's selected definitions, not replacements
selected by ordinary public-symbol interposition. This does not rewrite the
ordinary table's slots or change its dispatch behavior.

`Type.isAbstractAggregate()` identifies an abstract class/interface declaration.
It retains nominal RTTI, layout, method signatures, and lifecycle descriptions;
implemented methods can retain actual native entries. Ordinary codegen does not
emit an abstract instance vtable, so its body map is empty and virtual dispatch
requires a concrete receiver's map. This does not make the declaration unresolved
or imported. A missing concrete local vtable remains a compilation error.

Body-map slots are zero-based function positions in the identified concrete
vtable, excluding its leading RTTI pointer. Primary and secondary maps retain
the selected source contract, including generated destructor slots and
inherited implementations, rather than substituting a same-address alias.
A populated slot without a verifiable semantic contract is a compilation
error, not an omitted body-map entry.

A projection is either a signed byte delta applied to the selected source
subobject or an ordered path of byte offsets and pointer loads. These recipes
come from the same finalized class layout and subobject locator as ordinary
casts and virtual dispatch. They reuse existing cast maps and vtables.
Existing language-required receiver-adjustment thunks are normalized to their
actual K body and a data recipe; reflection adds no executable target thunk,
projection wrapper, lifecycle wrapper, or JIT invocation stub.

`Type.getLifecycle()` lists destructor, copy-constructor, and drain-constructor
signatures where the finalized model provides them. Each entry records its
operation, visibility, deletion/generated status, and actual native signature.
Copy operations are identified from their exact resolved reference-to-self
parameter, including private and deleted declarations; they do not depend on
a body-generation marker. Deleted operations retain their semantic signature
and deletion status but have no callable entry.
Only cached name bindings and const qualifiers are transparent to same-type
copy/drain classification. A strong alias of the aggregate, or of the complete
reference/drain type, remains nominally distinct: a constructor taking that
alias is reflected normally but is not a same-type lifecycle operation. Soft
aliases remain transparent. Multiple distinct copy/drain overloads retain
their individual signatures and access constraints; listing them does not
perform overload selection.
`hasTrivialAggregateDestruction()` identifies aggregates whose finalized model
requires no aggregate destructor. Metadata is descriptive: it does not
bypass access checks or implement construction, destruction, or result storage.

### 17.6. Templates, imports, and lifetime

`TemplateOrigin` preserves identity and ordered concrete arguments.
Its identity and each nominal declaration key name the primary declaration,
not a synthetic specialization namespace/name. Concrete arguments, including
enclosing host arguments, remain separate structured origin data.
Primary identities use their lexical namespace/aggregate scope and available
import origin even when an uninstantiated recipe has no cached qualified name.
Same-named declarations in different namespaces of one producer therefore have
different declaration keys; nested declarations retain their primary host path
and the host's concrete arguments separately.
`TemplateArgument` distinguishes an exact type (kind 0), an exact typed
constant stored in the producer image (kind 1), and a type pack (kind 2,
including an empty pack). Constant arguments expose their semantic type,
address, allocation size, and alignment, not debug-rendered substitutes.
Enum constants retain the enum declaration's exact namespace and nominal identity,
including through const qualifiers and strong aliases. Their stored values use
the declared underlying integer width and signedness; a scalar constexpr payload
does not replace the semantic enum type.
Function member-template arguments and their enclosing host-template
arguments are available separately through `getTemplateOrigin()` and
`getEnclosingTemplateOrigin()`. Unresolved recipes remain explicitly
ineligible and have no actual entry. Concrete strong aliases retain their
resolved type arguments separately from the underlying representation;
nested enum, union, and alias descriptors retain available host-template
origins too.

[KDI schema 0.1](../kdi/kdi-schema-abstract.md) continues to carry symbolic
semantic signatures, source markers, and template origins. Runtime addresses
are never serialized. A target triple and LLVM declaration text alone are
not producer DataLayout/native-ABI proof: consumer reconstructions require
producer metadata before direct reflective preparation. Module enumeration
already exposes the producer-owned runtime descriptors and their relocations;
no local imported invocation wrapper is generated.
Symbolic redirect-provider/receiver contracts used by ordinary typed imports
do not themselves prove the producer native ABI. Imported reflective entries
remain unavailable until authoritative producer metadata is resolved.

All descriptors, referenced arrays, template constant storage, symbols, and
entry/vtable relocations are borrowed from their producer image. Keep the
owning module handle or owner-retaining unit/namespace view alive throughout
inspection and any later use. Copying a metadata pointer does not retain or
pin the image.

---

## 18. Explicit synchronous invocation

`Function` provides the following **const** methods. All argument lists are
ordinary homogeneous arrays with the parameter type `const Argument[]&`;
`ArgumentPack` remains an alias for an ordinary array, not a second container.

| Method | Result |
|--------|--------|
| `validateArgs(arguments)` | `rtti::InvocationValidation` |
| `validateOnArgs(receiver, arguments)` | `rtti::InvocationValidation` |
| `invokeArgs(arguments)` | Discard the supported result. |
| `invokeOnArgs(receiver, arguments)` | Invoke with a receiver and discard the supported result. |
| `invokeWithResultArgs(observer, arguments)` | Observe the result while call storage is alive. |
| `invokeOnWithResultArgs(receiver, observer, arguments)` | Observe a member-call result. |
| `invokeAs<R>(arguments)` | Return an exact `R` through typed uninitialized storage. |
| `invokeOnAs<R>(receiver, arguments)` | Return an exact `R` with an explicit receiver. |

Receiver parameters have type `const Argument&`; observers have type
`rtti::InvocationObserver&`. A free/static descriptor rejects an extraneous
receiver, and a non-static member requires one. Constructors and destructor
overload search are not exposed through these methods.

For example, given a descriptor for an eligible local `(int) : int` function:

```k
apply(function : const Function&, value : int) : int {
    arguments : Argument[1]{Argument::capture(value)};
    report : rtti::InvocationValidation = function.validateArgs(arguments);
    if (!report.isValid()) throw rtti::InvocationError(report);
    return function.invokeAs<int>(arguments);
}
```

Validation is a snapshot, **not** a lifetime lease or permission to skip checks
on a later invocation. It validates a discard result request; typed invocation
also verifies exact `R`, including nominal identity, before entry. Capture and
invocation do not copy or box an owned argument.

### 18.1. Arity, borrowing, and supported bindings

Every reflected parameter must be supplied. A source default is only a marker:
its expression is never evaluated by reflection. A typed-vararg declaration
has one array parameter, which must be supplied as one captured K array,
including when the array is empty. There is no C ellipsis, omitted tail,
heterogeneous vararg syntax, spread operation, or concise `invoke(...)` API.
Ordinary compiled calls retain their existing defaults and typed-vararg rules.

The current exact-value slice supports bool, signed/unsigned 8/16/32/64-bit
integers, K `char` (unsigned 32-bit), float/double, enums, and strong aliases
whose representation is supported. It preserves primitive kind, enum and
strong-alias identity; an ABI-identical signedness or nominal mismatch is not
an implicit conversion.

Non-consuming bindings support exact non-owning addressers, permitted observer
weakening, value-lvalue borrowing, and accessible nominal upcasts. Required
read/slot/mutation capabilities are checked independently. Null remains valid
for nullable pointer/view destinations, but is rejected for references, links,
and receivers. Referent const is never removed. An owner can be borrowed into
a supported non-owning formal without clearing its original slot.
Reference/view-to-link/pointer conversions outside this slice are explicitly
incomplete, not guessed from their common pointer representation.

Owner (`T!`) and drain (`T#`) formals bind the capabilities of an explicit
source holder:

- An owner formal requires an owner source with take permission (`capture`
  of an owner lvalue, not `borrow`), the exact or an accessible-base referent,
  and no const-removal. A null owner is a valid source. The callee owns
  cleanup from entry, including when the target throws.
- A drain formal requires a drain source (`capture(#x)` or a drain variable).
  Drain is permission to steal resources of the referenced object; it is never
  an implicit owner transfer, and the object stays in place and live.
- An owner of an array (`T[]!`, `T[N]!`) is one pointer to the array header,
  exactly like any other owner pointer, and binds through the same path when the
  actual and formal array types are exactly equal (element, qualification and
  extent). Owner conversions between array shapes, generic erasure and
  sized-to-unsized widening are later finite conversions and report
  `TYPE_MISMATCH` with `INCOMPLETE_S4_CONVERSION`. Per-element destruction of the
  array is the callee's ordinary cleanup, not the reflection layer's.
- Drain permission is not consumption: the same object may be drained through
  several formals of one call (`f(#x, #x)` is legal ordinary K) and is bound
  identically. Only two owner bindings of the same slot conflict.
- A formal is accepted as a consuming owner only when the producer marks it as
  cleaned by the callee (native argument flag 64, signature flag 1), which is the
  case for `T!`, `const T!` (an owner of a const referent), and typedef-owner
  formals, including a const-qualified typedef name. Owner and drain *results*
  remain deferred.
- An owner of an accessible class or interface base subobject, including one at a
  non-zero offset, binds the projected pointer as ordinary owner initialization
  does. The callee's virtual destructor identifies the complete object so its
  allocation is destroyed and freed once.
- An owner of a plain (non-vtable) struct base projection, such as a secondary
  base at a non-zero offset or a differently-typed base at offset zero, has no
  virtual destructor to find the complete object, and the callee releases through
  the formal's static type. Dynamic invocation therefore keeps a **release
  record** for the projected pointer that the callee's owner release consults; see
  "Projected struct owner release".

Owner binding is staged, then committed. Every fallible step (capability, type,
const, null, duplicate-consumption, native-mapping, plan, frame allocation and
per-source re-validation) runs first, and the only mutation of a source slot is a
single commit performed immediately before the native entry call: all staged
slots are verified to still hold the staged pointer, then cleared, with no
fallible work in between. If a source changed, `SOURCE_CHANGED` is reported
with the argument index and no slot is cleared. The reflection frame never owns
the transferred object, so releasing it cannot destroy or double-free it; the
callee's by-value cleanup is the only destruction. A borrow and a take of the
same source in one call share one staged pointer (ordinary K aliasing: the
borrowed view dangles once the callee has destroyed the owner). An owner slot
nested inside an object that is also drained is cleared by the commit like any
other slot, so the callee observes the ordinary left-to-right result. The
commit is not atomic with respect to other threads, matching K's data-race rules.

#### Projected struct owner release

For a plain-struct owner whose actual source type differs from the formal's
referent, the library keeps a dynamic-invocation-only *release record* for the
projected pointer. Class and interface owners do not need one (their virtual
destructor finds the complete object), and a class can never project to a plain
struct because class/struct cross-inheritance is rejected by the language.

- The record names the complete allocation and the actual source type's
  destructor. The destructor call is prepared during staging, before any source
  slot is cleared, with the same native-call machinery as ordinary targets, so
  the later release neither plans nor allocates, and honors the destructor's
  actual signature.
- A refused call (including `SOURCE_CHANGED` or `ALLOCATION_FAILED`) publishes no
  record and clears no slot. Whether every record of one call is still consistent
  (a record inherited from a chained owner is still the one that was staged, no
  other release claims the same projected address) is verified immediately
  before the commit, as one step with the source verification: a changed or
  vanished chained record is `SOURCE_CHANGED`, an address collision is reported
  as invalid mapping, both with the argument index, and the call enters nothing.
  After this check the records of all owners are published together and the
  source slots are then cleared, so the commit is all-or-nothing.
- The record outlives the invocation: the call frame never owns the consumed
  object. It stays valid while the callee holds, moves on, stores, or hands the
  owner to another thread, and is consumed exactly once by the first release of
  that owner. A later reflective call whose source owner is a still-recorded
  projected pointer continues the same record.
- The compiler-emitted release of a plain-struct owner checks, with one cheap
  atomic read and a predictable branch, whether a record may exist for the
  pointer. Only then does it consume the record, run the actual destructor and
  free the complete allocation, even when the destructor throws (the original
  exception propagates). Releases without a record, and class, interface, array,
  union and primitive owners, take the ordinary path unchanged; native layout,
  allocation and calling convention are not changed.
- Modules with live records must remain loaded: a record keeps the destructor
  entry of its image (module unloading is not implemented).

The same projection created by ordinary native code (`target : Base! = new
Derived();` for a non-vtable struct) is not covered: the native release of that
interior owner is a separately tracked ordinary-code defect.

K array addressers retain the array header, element qualification, and extent
rules; they are never substituted with an element-data pointer. Public base
projections must be unambiguous. Virtual dispatch uses the dynamic source
subobject's metadata and its actual body/receiver projection, including
secondary bases and interfaces. It does not call a vtable adjustment thunk
as a reflection fallback.

For an eligible ordinary method called during construction or destruction,
virtual dispatch must match an ordinary call of the same declared method
through the same declaring receiver subobject. Different subobjects can retain
different virtual tables during construction; invocation uses the actual
receiver's table, not a guessed most-derived table. Receiver adjustment follows
live base links. Missing authoritative binding fails before target entry.
Constructors and destructors are not themselves eligible reflected targets.

All source slots, pointees and metadata must remain live throughout the call.
Holder copies still observe original source slots; copying an argument array
does not extend their lifetime. Invocation checks live pointer bindings before
entry but does not make concurrent mutation or invalidated storage safe.

### 18.2. Results and observers

Supported results are void, the supported exact scalar families (including
128-bit integers), non-owning addressers and callable values, supported owner
addressers, and fixed-layout
aggregates returned through the emitted hidden `sret` slot. Aggregate destruction
must be verified trivial, or the result must be a struct with a public, non-deleted
complete-object destructor available for native invocation.

Sized-array and union results are supported when every recursive leaf is a plain
value. Delivery descends through sized-array elements and union alternatives to
primitives, enums and structs whose descriptor already reports trivial aggregate
destruction. Such an existing eligible struct is an opaque leaf: its fields are not
inspected again, so a non-owning pointer field does not disqualify it. Delivery uses
the same discard, observer and exact typed-storage paths as other results. There is
no invocation-specific element-count or extent limit; ordinary representability and
allocation bounds of the value still apply. The observer receives a read-only borrowed
`Argument` that exposes no copy, move or take, because an array or union value is not
an owner. A union whose alternative is directly an owner, drain, class or interface,
struct with destruction, pointer, reference, view, link, callable or unsized array stays
incomplete, as does an array of such unions.

A sized array (at any nesting depth) whose leaves are structs with a public,
non-deleted complete-object destructor, or supported owner results, is a resource array
and is delivered with the same paths. The runtime reads the stored element count of each
array level, bounded by its static extent (a larger count is an invariant failure, never
clamped), and releases the constructed prefix in reverse order, nested levels included;
absent elements are never destroyed. A destructor that throws does not stop the release
of the remaining elements, and when several throw, the exception that propagates is the
one an ordinary call of the same function propagates (the last one thrown, the earlier
ones being released). The release runs as a compiler-synthesized retry loop: it uses
constant native stack and no allocation however many leaves throw, and only the nesting
depth of the array type adds frames. The disposal resources, one
reusable destruction frame per distinct leaf signature, are prepared before target entry
and do not depend on the extent or element count. A leaf whose type has no data but a
destructor (size zero) is supported: every stored element still runs its destructor.
A typed result belongs to the caller's variable or full-expression temporary and is
destroyed exactly like the ordinary call result. An array of unions, pointers or callables
that needs destruction is still refused.

A resource array result delivers the callee's stored prefix, not its declared extent. A
borrowed observer value reports the stored element count as its `size` (it may be smaller
than the extent, or zero when the callee drained its result). A typed result assigned to an
existing destination follows the ordinary array assignment rules: the destination keeps its
full live prefix, only the stored prefix is assigned over it, and replaced elements are
destroyed before the incoming ones are installed. A target that throws before returning leaves no result to destroy, and the prepared
frames are released exactly once on every path.
There is no public take of an array result.

Owner results may refer to primitives/enums, plain structs with supported native
destruction, or classes/interfaces with the native virtual destructor contract.
Strong owner aliases and const referents retain their exact identity and access
constraints. Null owner results are valid and require no destruction.

Discard and observer forms destroy a constructed nontrivial struct or owner result exactly
once, including when the observer throws. A target that throws has not produced
a result to destroy. Typed results belong to the caller's variable or
full-expression temporary. All disposal resources are prepared before target
entry; unwinding does not first allocate them or discover lifecycle metadata.
A non-owning projection of a typed owner-result temporary does not extend its
lifetime: the observer must not access the object after that full expression.
Discarding a result still receives its real native return, rather than pretending
the function returns void.

```k
namespace rtti {
    interface InvocationObserver {
        onVoid();
        onValue(value : const Argument&);
    }
}
```

An observer receives `onVoid()` for void, or a borrowed holder for the exact
result. A null pointer result is bound-null, not unbound or void. The holder and
any address into call-result storage **must not escape the callback's dynamic
extent**. A supported owner result grants a writable owner slot and explicit
`takeOwner<T>()` or exact-alias `take<Alias>()`. Taking clears the original result
slot; holder copies observe null, and taking again returns null. A take followed
by an observer exception must not destroy the transferred object a second time.
Const referents do not prevent an explicit owner take, but prohibit mutable access.
Other result kinds grant no owner transfer. A pointer/reference result does not
extend the lifetime of its pointee.

```k
class IntegerOwnerObserver : public rtti::InvocationObserver {
public:
    result : int! = null;
    IntegerOwnerObserver() {}
    override onVoid() {}
    override onValue(value : const Argument&) {
        result = value.takeOwner<int>(); // Valid only for an exact int! result.
        // value.isNull() is now true; result owns the integer.
    }
}
```

Calling `takeOwner<int>()` for an `int*` result throws `ArgumentError` rather
than creating an owner. Taking a strong owner alias as its underlying owner
also fails; use `take<Alias>()` instead.

Untaken plain-struct owner results honor existing projected-owner release records.
Virtual owner disposal selects the actual object's destructor and records its
complete allocation before destruction, including for nonzero secondary bases.
Destruction releases the allocation even if that destructor throws.

`invokeAs<R>` and `invokeOnAs<R>` are canonical bodyless
`@annotations::Intrinsic("invocation.result_storage.v1")` declarations.
Their compiler operation only creates/binds typed destination storage and
calls the shared engine. It performs no reflected target call or lookup.
For a supported trivial `sret` result, construction targets that destination
directly, without an extra default construction or result copy.
Descriptor, receiver and array expressions are evaluated once in ordinary
call order, with existing normal/unwind temporary cleanup.
An annotation string on an arbitrary declaration does not create this intrinsic.

### 18.3. Reports, errors, and first-failure indices

`InvocationValidation` exposes `isValid()`, `getReason()`, `getDetail()`,
`getIndex()`, `getExpectedCount()`, and `getActualCount()`. Count fields describe
an arity mismatch. Invocation failures throw unchecked
`rtti::InvocationError : FatalError`, with `getReason()`, `getDetail()`, and
`getIndex()`; `getCode()` also contains the reason ordinal.

| `InvocationReason` | Value | Meaning |
|--------------------|-------|---------|
| `VALID` | 0 | This validation snapshot succeeded. |
| `NOT_INVOKABLE` | 1 | Missing/ineligible/untrusted declaration or body. |
| `UNSUPPORTED_NATIVE_ABI` | 2 | Unsupported native recipe or explicit incomplete family. |
| `ARGUMENT_COUNT` | 3 | Exact reflected arity was not supplied. |
| `UNBOUND_ARGUMENT` | 4 | A holder has no source slot. |
| `TYPE_MISMATCH` | 5 | Exact type or supported binding conversion does not match. |
| `NULL_NOT_ALLOWED` | 6 | Null cannot satisfy the required non-null binding. |
| `CONST_VIOLATION` | 7 | Const or read/slot/mutation capability would be weakened. |
| `OWNER_TAKE_FORBIDDEN` | 8 | The source grants no owner take. |
| `DRAIN_FORBIDDEN` | 9 | The source grants no drain. |
| `DUPLICATE_CONSUMPTION` | 10 | Two bindings of the same consuming kind (owner/owner) alias the same original slot. Drain bindings never conflict. |
| `RECEIVER_MISMATCH` | 11 | Receiver presence, type, or projection is invalid. |
| `RESULT_TYPE_MISMATCH` | 12 | Exact requested result or typed storage does not match. |
| `SOURCE_CHANGED` | 13 | A checked live pointer binding, or a staged owner source slot, changed before entry; nothing was consumed. |
| `INVALID_METADATA` | 14 | A semantic/native mapping or storage contract is malformed. |
| `ALLOCATION_FAILED` | 15 | Native planner/frame allocation failed. |

Indices are parameter ordinals `0..arity-1`, `-1` for the whole call/arity/ABI,
`-2` for the receiver, and `-3` for the result. The report records a deterministic
first failure, not a list. Publication/eligibility, arity and receiver checks
precede parameter binding. Consuming-source alias checks precede the first
remaining unsupported-phase failure. All preflight rejection occurs before
target entry or owner movement; the only source mutation is the owner commit
immediately before entry.

`InvocationDetail` separates missing signature, visibility, deleted/unresolved,
missing entry, foreign declaration, incompatible provider, malformed native
mapping, ABI, capability, ambiguous projection, missing virtual body,
result-storage, allocation and source-binding failures. Incomplete support
has the following explicit details:

| Detail | Current boundary |
|--------|------------------|
| `DEFERRED_BY_VALUE_AGGREGATE_INPUT` | By-value aggregate inputs are explicitly deferred. |
| `INCOMPLETE_S4_OWNER` | An owner referent has no supported release contract, or an owner formal lacks the supported callee-cleanup contract. |
| `INCOMPLETE_S4_DRAIN` | Drain results are not yet implemented. |
| `INCOMPLETE_S4_NONTRIVIAL_RESULT` | No supported accessible result destructor is available, or a union result has an alternative whose leaf is not a plain value; nontrivial struct results with a published native destructor and plain-value unions are supported. |
| `INCOMPLETE_S4_ARRAY_RESULT` | An unsized array result, or a sized array result whose leaf is not a plain value, a destructor-bearing struct or a supported owner (for example a resource union), has no supported delivery yet. |
| `INCOMPLETE_S4_CALLABLE_RESULT` | Owning and unbound member callable result delivery is not yet implemented. |
| `INCOMPLETE_S4_DIRECT_RESULT` | Direct native aggregate returns other than non-owning callable results are not yet classified. |
| `INCOMPLETE_S4_I128` | Reserved; exact 128-bit inputs and results no longer report this detail. |
| `INCOMPLETE_S4_CONVERSION` | A finite conversion is outside the current exact slice. |
| `PRODUCER_METADATA_REQUIRED` | S6 producer/import binding is required; names/layout are not identity proof. |

These phase failures are not permanent exclusions of result/scalar families.
Remaining ownership/lifecycle families (array and union results with direct owner,
destructor, pointer or callable leaves), finite conversions, nontrivial class value returns
and owning callable returns remain required follow-up work; only by-value aggregate **inputs**
are explicitly deferred.

### 18.4. Native boundary, exceptions, and image lifetime

Semantic policy remains in K. The private native substrate validates revision,
the supported Linux x86-64 ELF triple/DataLayout/convention, numeric physical
layout, attributes and logical mappings before constructing a data-only plan.
It fails closed for unknown attributes or unsupported ABI contracts rather than
deriving lowering from diagnostic attribute strings.
Plans own normalized physical data and copied key text; they retain no entry,
type/signature/producer/image, receiver, holder, source-slot, or observer pointer.
Each call has separate aligned argument cells, padded native return storage
and a logical/native/backend mapping. A single shared libffi call executes the
existing actual K body. Reflection generates no per-function executable
wrapper, trampoline, closure, JIT stub, or executable allocation.

Target and observer K exceptions propagate unchanged through the shared C
unwind tables and ordinary K cleanup guards. The engine does not translate,
swallow or replace them, and does not replace K's thrown-type TLS dispatch.
The separate public foreign-C FFI API and its prohibition on exceptions
crossing that boundary are unchanged.

Imported reflected targets without authoritative producer binding fail closed;
there is no declaration-name, symbol-lookup, layout-equality or consumer-wrapper
fallback. Keep the owning module handle or retaining view alive for every
borrowed descriptor and call. Image leases and cross-image producer resolution
are not implemented by this local synchronous slice.
The checks assume valid, live compiler-produced metadata and source storage;
they cannot prove that an arbitrary native pointer addresses mapped memory.

---

*See also:* [Object](object.md) · [Annotations](../language/annotations/annotations.md) · [Meta-annotation reference](../language/annotations/annotations.md#15-meta-annotation-reference) · [Classes — RTTI](../language/structs/classes.md#14-rtti-and-dynamic-downcast)
