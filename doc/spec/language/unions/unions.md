# Unions (Discriminated / Tagged)

[← Index](../index.md) · [Summary](../summary.md)

Unions provide **discriminated** (tagged) storage: a single value drawn from a
fixed set of alternatives, with a hidden discriminant that tracks which
alternative is currently active.

---

## Contents

1. [Declaration](#1-declaration)
2. [Alternatives](#2-alternatives)
3. [Memory Layout](#3-memory-layout)
4. [Construction](#4-construction)
5. [Member Access](#5-member-access)
6. [Casting and Type Adaptation](#6-casting-and-type-adaptation)
7. [Discriminant and `index()`](#7-discriminant-and-index)
8. [Kind Enum](#8-kind-enum)
9. [Destruction](#9-destruction)
10. [Passing to Functions](#10-passing-to-functions)
11. [Nested Unions](#11-nested-unions)
12. [Union Inheritance](#12-union-inheritance)
13. [Polymorphic Unions](#13-polymorphic-unions)
14. [Template Unions](#14-template-unions)
15. [Cross-Module Export and Import](#15-cross-module-export-and-import)
16. [Restrictions](#16-restrictions)

---

## 1. Declaration

```
UnionDecl:
    { AnnotationDef } { Specifier } 'union' Identifier
        [ ':' QualifiedIdentifier ]
        '{' { UnionMemberDecl } '}'

UnionMemberDecl:
    [ 'const' ] Identifier ':' TypeSpec ';'
```

Example:

```k
union Value {
    i: int;
    d: double;
    s: String;
}
```

- `union` is a keyword.
- The identifier names the union type.
- Distinct union declarations denote distinct types, even when their alternatives
  and memory layouts are identical. References to the same declaration retain
  that declaration's nominal identity.
- An optional `: BaseUnion` clause introduces [union inheritance](#11-union-inheritance).
- The body contains one or more *alternative* declarations.

---

## 2. Alternatives

Each member of a union body declares an **alternative** — a named variant that
the union can hold.

```k
union Payload {
    text: const char[]&;   // alternative 0
    number: int;           // alternative 1
    flag: bool;            // alternative 2
}
```

- Alternatives are ordered; each receives a zero-based **discriminant index**
  (0, 1, 2, …).
- An alternative may be marked `const`:

  ```k
  union Cfg {
      const name: const char[]&;
      value: int;
  }
  ```

  A `const` alternative cannot be re-assigned through the union after initial
  construction.
- Alternative types may be any valid K type: primitives, structs, classes,
  pointers, references, owners, callables, arrays — **except** the drain addresser (`#`).
- Type names in alternatives, including callable signatures and array elements,
  are resolved in the union's declaration scope. Same-layout types from different
  declarations are not interchangeable array element types.

---

## 3. Memory Layout

A union value occupies:

```
{ uint64_t tag_and_lifecycle; [max_size × i8] storage }
```

- The low 32 bits identify the active alternative; the remaining bits are
  reserved for lifecycle state.
- **storage** — a byte array sized to the largest alternative (considering
  alignment). All alternatives share this storage region (overlapping, like a
  C `union`).

The payload offset and total size follow the target LLVM data layout. The
current lifecycle implementation requires a little-endian target. Its lifecycle
state is incompatible with earlier code even when that code uses an identical
64-bit layout. Rebuild affected libraries, their KDI descriptors, and consumers
together; regenerating a descriptor alone does not update the library.

The importer rejects, with a diagnostic, descriptors whose union layout is missing,
malformed, not an `{ i64, [N x i8] }` header/payload pair, or smaller than one of
its alternatives. It does not yet identify older 64-bit lifecycle semantics, so
acceptance of a descriptor does not establish binary compatibility.

---

## 4. Construction

### Default construction

Declaring a union variable without an initializer:

```k
v: Value;
```

- Alternative 0 is active.
- Storage is zero-initialized (all bytes = 0).

A zero-filled class alternative has not run a constructor and has no valid
virtual dispatch state. Assigning a value to that alternative must construct it,
even when its index is already 0; it must not assign to or destroy the
unconstructed class payload.

### Explicit member assignment

```k
v: Value;
v.d = 3.14;   // activates alternative 'd', discriminant ← 1
```

Assigning to any alternative name updates the discriminant and stores the value.
For a struct or class alternative that is not active, this assignment must
construct the payload; it must not call `operator=` on unconstructed storage.
Switching alternatives must destroy the old live payload exactly once before
constructing the new one. The new alternative becomes active only after
construction succeeds. If that construction throws, no payload is active and
subsequent cleanup must not destroy the failed construction or the old payload
again. A later member assignment may activate an alternative normally.

Assignment to an already-active struct or class alternative uses its assignment
operator, when provided, rather than constructing over a live object.
Copying a live payload must respect the selected copy constructor's checked
exceptions, including when a union copy dispatches to that payload. A copy of
a `const` alternative uses const-source copy semantics even if the containing
union is mutable; const qualification is also preserved through array elements.
Payload copies use ordinary copy-overload ranking, including eligible member-constructor
templates and the dedicated class copy opt-in, independently of prior explicit instantiations.
The selected overload supplies both the call and its checked-exception contract.
Union copy checks the contracts of potentially active
alternatives; at runtime it copies only the active payload. A default-unconstructed
first class or struct alternative is not copied as a live object.

#### Default state of a resource-bearing first alternative

A zero-filled first alternative that is a struct, class or sized array and that
(transitively) contains owners, owning callables or nested resource-bearing unions
is tracked rather than invisible:

- While it is untouched, the union stays in the cheap *default* state: nothing
  is constructed, copied byte-wise, or destroyed.
- Any mutable access to the alternative (non-`const` member access, reference
  binding, address-of, element or field write) moves the union to the
  *default, escaped* state. The compiler cannot see what the access writes, so
  the owned slots are treated as potentially populated. `const` access does not
  escape the alternative.
- Cleanup of an escaped default alternative releases the owners and owning
  callables field by field, in reverse declaration order, exactly once. It does
  not run the constructor or destructor of the alternative, which never ran. A
  throwing release does not prevent the remaining slots from being released.
- Copying an escaped default alternative that has no user copy constructor
  succeeds, by value, only if every owned slot is empty; otherwise the copy
  fails with the union-copy `FatalError` (`UCOP`, code `0x55434f50`) and the source
  keeps its owners. With a user-declared copy constructor, that constructor is
  used; a deleted copy constructor rejects the copy.
- Assigning the first alternative of an escaped union releases the escaped
  owners, then copy-constructs the new value. Assigning the alternative's own
  storage to itself is a no-op.
- A destructor-less struct that only holds owner fields is released field by
  field when it is the active alternative of a union.
- First alternatives whose default state is trivial (no owned resources) keep
  byte-wise copy semantics.

```k
struct Pair { a: Resource!; b: Resource!; }
union U { pair: Pair; tag: int; }

f() {
    u: U;
    p: Pair& = u.pair;   // escapes the default alternative
    p.a = new Resource();
}                         // the owner in 'a' is released here
```

Known limits: aggregates that are imported, have virtual bases or inner
aggregates are not tracked in the default state. An imported first alternative
with private state (also inside a tracked aggregate or array) can be copied only
while its storage is still untouched; otherwise the copy raises `UCOP`. An
owner-element array that is itself the escaped default first alternative is
rejected when the union is copied, and unwinding during its cleanup does not
destroy the remaining elements.

Arrays nested in a tracked aggregate or array are walked over their declared
extent: their owned slots are released, and must be empty for a by-value copy.

Assigning an owner or owning callable must release the previous active resource,
including when the same alternative is assigned repeatedly. Assigning `null`
releases that resource and leaves a null value in the selected alternative.
Assigning a non-owning alternative must not retain ownership of the old payload.

### Copy and ownership transfer

Typed construction must select alternatives by semantic type identity, not by
their representation. An exact nominal match takes precedence over implicit
conversions: two strong typedefs of the same underlying type remain distinct
alternatives, including when they rename owner types. This rule applies equally
to variable initializers and temporary union construction.
Underlying values may still use the ordinary implicit conversions to an
alternative. Representation conversions must not change the selected nominal
alternative during construction.
Strong typedefs of owner types retain ordinary ownership semantics: transferring
such a value into an alternative transfers the allocation and nulls the source
owner without changing the selected alternative's nominal type.

```k
typedef Token : int;
typedef Other : int;
union Choice { first: Token; second: Other; }
item: Choice = (Other)42; // activates second, not first
```

#### Copyability of union alternatives

A union value can be **copied** (from an lvalue) only if **every** alternative
in its declaration is copyable. This rule applies uniformly, regardless of
which alternative is currently active or whether any alternative is ever used
at runtime. If any alternative is not copyable, copying the union is a
**compile-time error** with a diagnostic naming the offending alternative and
advising to add a copy constructor or avoid copying the union.

An alternative type is **copyable** when it is one of:

| Category | Examples | Copy mechanism |
|---|---|---|
| Primitives | `int`, `long`, `bool`, `double`, … | Value copy |
| Trivially copyable structs | Structs with only copyable fields and no user-provided constructors | Bytewise `memcpy` |
| Aggregates with an accessible copy constructor | Structs/classes with an explicit `T(const T&)` or `T(T&)` copy constructor, a `-> default` copy constructor, or the `@CopyConstructor` annotation | Call the copy constructor |
| Addressors | `T*` (pointer), `T+` (link), `T?` (view) | Copy the address value |
| Owners | `T!` | Ownership transfer (move semantics) |
| Sized arrays of copyable elements | `int[2]`, `String[4]` | Element-wise copy |

An alternative type is **not copyable** when it is:

- An aggregate (struct or class) without a copy constructor that is not
  trivially copyable (e.g., a struct with a raw resource field like `int*`
  and no copy constructor).
- An aggregate with an explicitly deleted copy constructor (`T(T&) -> delete;`).
- An aggregate whose copy constructor is not accessible from the copy site.
- Any type not listed in the copyable table above.

The copyability check is performed at **compile time** for all copy operations
on unions: assignment, by-value parameter passing, by-value return, and
initialization. It does not depend on runtime state, the active discriminant,
or whether any particular alternative is ever instantiated.

```k
struct Pt {
    public r : int*;
    Pt() : r(&g) {}
    // No copy constructor, not trivially copyable → NOT copyable
}

union Bad { n : int; p : Pt; }   // Union is not copyable
// invalid: Bad a; Bad b = a;    // Compile-time error: alternative 'p' is not copyable

struct PtFixed {
    public r : int*;
    PtFixed() : r(&g) {}
    PtFixed(other : const PtFixed&) : r(other.r) {}  // Copy constructor added
}

union Good { n : int; p : PtFixed; }  // Union is copyable
Good a; Good b = a;                    // OK
```

#### Move-only unions

A union containing an owner, owning callable, or recursively move-only
alternative other than the first one is move-only. Copying such a union from an
lvalue must be rejected at compile time, even when its current alternative is
non-owning. This rule also applies to owned elements in sized-array alternatives
and ownership nested in other unions or aggregates without a copy constructor.

The first alternative is excluded from this static rule because it is also the
default, unconstructed state of the union (see "Default state of a
resource-bearing first alternative"). Copying a union whose first alternative
holds resources therefore compiles, succeeds while the union is still in its
default or empty state, and raises the runtime copy failure as soon as a live
owner would be duplicated.

An explicit drain (`#source`) or a temporary may transfer the active payload.
Addressable constructed temporaries remain prvalues: initializing an aggregate
containing a move-only union from such a temporary must not require a copy
constructor. Construction into the final destination must not copy or destroy
that destination as an intermediate temporary.
After transfer, the source union has no active alternative and must not destroy
the transferred payload. It may be assigned a new alternative normally; reading
an alternative before reactivation fails the ordinary discriminant check.
Self-transfer leaves the value unchanged. Transferring a sized-array payload
empties the source array (its runtime size becomes zero).

```k
union Result { empty: int; value: int!; }

source: Result;
source.value = new int(42);
destination: Result = #source; // transfers ownership; source is inactive
// invalid: duplicate: Result = destination; // lvalue copy is forbidden
source.empty = 0;             // source may be reused
```

Copyable union alternatives must use their ordinary value-copy semantics,
including an aggregate's copy constructor, rather than duplicating owned
resources with a bytewise copy. Assignment must destroy the destination's old
active payload before activating the copied or transferred payload.
Transfers between related union types retain the inheritance compatibility and
runtime discriminant-range checks described below.

---

## 5. Member Access

```k
x: int = v.i;      // read alternative 'i'
v.d = 2.71;        // write alternative 'd'
```

- **Read**: returns a reference to the storage reinterpreted as the
  alternative's type.
- **Write**: stores the value and updates the discriminant.

Invoke a callable alternative through a callable variable. For example,
`view: &():int = callbacks.task;` borrows a live owning `!():int` alternative;
`view()` then invokes it without moving its environment. Direct union-method
syntax supports only `index()`, not `callbacks.task()`.

### Runtime discriminant check on read

Reading an alternative performs a **runtime discriminant check** before exposing
the storage as the requested alternative type.

- If the requested alternative is currently active, access succeeds.
- If the active discriminant does not match the requested alternative, the
  default behaviour is a **fatal trap**.

```k
union Value {
    i: int;
    d: double;
}

test() : int {
    v : Value;
    v.d = 3.14;
    return v.i;    // fatal trap: active alternative is 'd', not 'i'
}
```

### Special case: soft-fail inside classic `if-let`

When an explicit union alternative access is used to initialize a condition-variable
declaration in the classic `if-let` form, an alternative mismatch does **not** trap.
Instead, it follows the `if-let` soft-fail path:

- the condition evaluates to `false`,
- control branches to `else` (or continues after the `if` when there is no `else`),
- the condition variable is not created on that path.

```k
union Value {
    i: int;
    d: double;
}

test() : int {
    v : Value;
    v.d = 3.14;
    if (x : int = v.i) {
        return x;
    } else {
        return -1;   // entered because active alternative is 'd'
    }
}
```

This soft-fail exception applies to all condition-variable forms:

- `if (var : T = u.alt)`
- `if (var1 : T1 = ...; var2 : T2 = u.alt; ...)`
- `if (var : T = u.alt; test)`
- `if (var1 : T1 = ...; var2 : T2 = u.alt; ...; test)`

In all these forms, an alternative mismatch marks the binding as failed, skips
subsequent initializers and skips evaluation of the trailing test expression,
branching safely to `else` (or continuing past the `if`).

---

## 6. Casting and Type Adaptation

Unions support explicit casting and implicit type adaptation to their alternative types
or to the common base of a polymorphic union.

### 6.1 Explicit Casts

A union value or reference can be cast directly to an alternative type by value,
mutable reference, or const reference:

```k
union Value {
    i: int;
    d: double;
}

v : Value;
v.i = 42;

x : int = (int) v;               // Cast by value
(int&) v = 100;                  // Cast by reference (mutates active alternative)
cr : const int& = (const int&) v; // Cast by const reference
```

- **Runtime Check**: Casting evaluates the active discriminant. If the requested alternative
  is active, access succeeds. If mismatched, a fatal trap (`NullCastError`) is triggered.
- **Ambiguity Rule**: If multiple alternatives share the exact same type, casting to that type
  is rejected at compile-time (`ERR_UNION_CAST_AMBIGUOUS`). Explicit member access (`v.alt`)
  must be used instead.
- **Owner value**: extracting a `T!` alternative transfers its owner and sets the
  source alternative to `null`, while retaining the active discriminant. This
  applies to explicit value casts and implicit argument adaptation, including
  temporary unions. A `const` union or `const` alternative cannot be consumed
  this way. An owner of a const pointee remains movable from a mutable slot.
  Reference and observer conversions borrow instead of transferring ownership.

### 6.2 Implicit Type Adaptation

A union can be implicitly adapted to an alternative type in variable initializations,
assignments, and function arguments:

```k
print_int(x: int) : void { /* ... */ }

v : Value;
v.i = 10;

a : int = v;        // Variable initialization
b : int = 0;
b = v;              // Assignment
print_int(v);       // Function parameter passing
```

### 6.3 Soft-fail in `if` Conditions

When a union cast or implicit adaptation is used in an `if` condition-variable binding,
an alternative mismatch follows the soft-fail path (branches to `else` without throwing or trapping):

```k
v : Value;
v.d = 3.14;

if (x : int = v) {
    // Skipped because active alternative is 'd', not 'int'
} else {
    // Safely entered
}
```

### 6.4 Addresser Conversions with `&u`

Applying the address-of operator `&` to a union `u` allows converting to addressers (`*`, `?`, `+`):

- **Nullable addressers (`*` pointer, `?` view)**:
  - If the active alternative matches, returns a non-null pointer/view to the storage.
  - If the active alternative does not match, returns `null` (no exception/trap).
  - In an `if` condition, `if (p : int* = &u)` evaluates to `false` when `p == null`.
- **Non-nullable addressers (`+` link)**:
  - Requires the alternative to match; mismatch triggers a fatal trap (or soft-fail in `if`).

```k
v : Value;
v.d = 3.14;

p : int* = &v;   // p is null because 'd' is active (no trap)
if (q : int* = &v) {
    // Not executed because q == null
}
```

### 6.5 Polymorphic Union Base Casting

For a polymorphic union (`union AnyAnimal : Animal`), casting to the base type (`Animal&`, `Animal*`, `Animal?`, `Animal+`)
or any of its ancestors (`Object&`) is **guaranteed to succeed at runtime** for any active member,
automatically performing the dynamic upcast:

```k
a : AnyAnimal;
a.dog = Dog();

ref : Animal& = a;   // Always succeeds, binds to active Dog as Animal&
ptr : Animal* = &a;  // Produces non-null Animal* pointer
```

---

## 7. Discriminant and `index()`

Every union value exposes a synthetic member function:

```k
v.index()    // returns the uint32 discriminant of the active alternative
```

- Returns an `unsigned int` (matching the Kind enum's underlying type).
- After default construction: `0`.
- After assignment to an alternative: the alternative's index.

---

## 8. Kind Enum

The compiler synthesizes a **Kind** enum for each union:

```k
union Value {
    i: int;       // Kind::i = 0
    d: double;    // Kind::d = 1
    s: String;    // Kind::s = 2
}
// Compiler generates:  enum Value::Kind { i = 0; d = 1; s = 2; }
```

- Enum entries match the alternative names and their discriminant indices.
- The Kind enum can be used for comparisons:

  ```k
  if (v.index() == Value::Kind::d) { /* ... */ }
  ```

- For unions with [inheritance](#12-union-inheritance), the Kind enum covers
  the full inheritance chain (parent alternatives first, own alternatives after).

---

## 9. Destruction

When a union value goes out of scope, including during exception unwinding:

- Only the active alternative is destroyed, exactly once.
- Struct and class alternatives use their ordinary destructor semantics.
- An owner alternative destroys and frees its non-null allocation. An owning
  callable releases its non-null closure environment; null values do nothing.
- Sized-array alternatives destroy their live elements in reverse index order.
  This applies recursively to owners, owning callables, nested arrays and nested
  unions. An owner of an array also releases the array allocation.
- Primitives, pointers, references and borrowed callables must not acquire
  ownership cleanup merely because they are stored in a union.
- Destruction disarms each leaf before invoking a potentially throwing
  destructor. If normal destruction throws, remaining array/nested-union
  payloads must still be cleaned up without destroying completed leaves again.

This ensures correct resource management regardless of which alternative is
active. The same rules apply when replacing an active alternative or destroying
a union field inside an enclosing aggregate.

---

## 10. Passing to Functions

Unions can be passed to functions:

- **By value**: copyable lvalues are copied using their active payload's ordinary
  copy semantics. A drain or temporary transfers its payload. Move-only lvalues
  must not be implicitly copied. The callee owns and destroys its by-value
  parameter on normal exit or unwinding. If a later argument fails before
  entry, already-prepared by-value union arguments must be destroyed.
- **By reference** (`&`, `+`, `?`, `*`): a pointer to the union is passed.

```k
readValue(v: Value&) : int {
    return v.i;
}

consume(v: Value) : double {
    return v.d;
}
```

---

## 11. Nested Unions

A union may be declared **inside** a struct or class:

```k
struct Container {
    union Storage {
        i: int;
        d: double;
    }
    data: Storage;
    name: const char[]&;
}
```

- The nested union is a distinct type scoped to the enclosing aggregate.
- Access: `Container::Storage`.
- Instances of the enclosing struct contain the nested union as a regular field.
- Nested unions in **template** structs are fully supported: the union is cloned
  and its alternative types are substituted during template instantiation.

---

## 12. Union Inheritance

A union may inherit from **exactly one** parent union:

```k
union Base {
    i: int;
    d: double;
}

union Derived : Base {
    s: const char[]&;
    b: bool;
}
```

### 12.1 Rules

- Single inheritance only — at most one parent.
- The parent must itself be a union (not a struct, class, or enum).
- Multi-level chains are supported: `A → B → C`.
- Circular inheritance is detected and rejected.

### 12.2 Discriminant Numbering

- Parent alternatives keep their original discriminant values (0, 1, … for `Base`).
- New alternatives in the derived union are numbered starting at
  `parent.total_alternative_count()`.

Example (`Derived` above):

| Alternative | Discriminant |
|-------------|-------------|
| `i` (from Base) | 0 |
| `d` (from Base) | 1 |
| `s` (own) | 2 |
| `b` (own) | 3 |

### 12.3 Kind Enum

The derived union's synthesized Kind enum covers the full chain:

```
enum Derived::Kind { i = 0; d = 1; s = 2; b = 3; }
```

### 12.4 Storage

Storage is sized to the largest alternative across the **full** inheritance
chain. A derived union is always at least as large as its parent.

### 12.5 Alternative Access

All parent alternatives are directly accessible on the derived union:

```k
v: Derived;
v.i = 42;         // inherited alternative — valid
v.s = "hello";    // own alternative — valid
```

### 12.6 Upcast and Downcast

| Direction | Semantics |
|-----------|-----------|
| **Downcast** (parent → derived) | Always valid. Parent discriminant values are a subset of the derived range. Assignment copies the data directly. |
| **Upcast** (derived → parent) | Requires a **runtime discriminant check**. If the active alternative is derived-only (not in the parent's range), a fatal trap is emitted. If valid, the data is copied. |

```k
base: Base;
derived: Derived;

base.i = 10;
derived = base;     // downcast — always safe

derived.s = "hi";
base = derived;     // upcast — FATAL TRAP (alternative 's' not in Base)
```

### 12.7 Restrictions

- Template unions **cannot** have an inheritance clause (compile-time error).
- Inheriting from a type that is neither a union nor a class/interface is rejected.

---

## 13. Polymorphic Unions

A **polymorphic union** is a union of concrete class types that all inherit directly
or indirectly from a common base class (which may be concrete, or abstract and therefore
not directly an alternative) or an interface.

The common base class or interface is specified in place of the parent union in the
declaration:

```k
abstract class Animal {
public:
    abstract speak() : void;
}

class Dog : Animal {
public:
    override speak() : void { print("Woof!"); }
}

class Cat : Animal {
public:
    override speak() : void { print("Meow!"); }
}

union AnyAnimal : Animal {
    dog: Dog;
    cat: Cat;
}
```

### 13.1 Resolution and Disambiguation

At symbol resolution time, there is no ambiguity with traditional union inheritance:
- If the type named after `:` resolves to another union, union inheritance applies.
- If it resolves to a `class` or `interface`, it is a polymorphic union with that type as its base.
- If it resolves to any other type (such as a `struct`, `enum`, or primitive), compilation fails with an error.

### 13.2 Rules for Alternatives

1. Every alternative declared in a polymorphic union must be a **concrete class** (not an abstract class, interface, struct, primitive, or pointer).
2. Every alternative must directly or indirectly inherit from the common base class or interface.
3. If the base class is concrete, it may also be one of the alternatives.

### 13.3 Polymorphic Union Inheritance

A union may inherit from a polymorphic union:

```k
class Bird : Animal {
public:
    override speak() : void { print("Chirp!"); }
}

union ExtendedAnimal : AnyAnimal {
    bird: Bird;
}
```

- `ExtendedAnimal` inherits `Animal` as its polymorphic base.
- All new alternatives declared in `ExtendedAnimal` must also be descendants of `Animal`.

### 13.4 Operators `->` and `*`

Polymorphic unions provide direct polymorphic access to the active member without explicit downcasting:

- **Arrow operator (`->`)**: When applied to a polymorphic union value `u`, member access (methods, fields) is resolved directly against the common base class or interface:
  ```k
  a : AnyAnimal;
  a.dog = Dog();
  a->speak();   // calls Dog::speak() via virtual dispatch on Animal
  ```
- **Prefix dereference operator (`*`)**: When applied to a polymorphic union value `u`, it returns a reference to the active member upcast to the base type (`BaseType&` or `const BaseType&`):
  ```k
  feed(animal: Animal&) : void { /* ... */ }

  a : AnyAnimal;
  a.cat = Cat();
  feed(*a);     // passes Cat upcast to Animal&
  ```

If `u` is `const`, `*u` returns `const BaseType&`, and `u->` only permits access to `const` members of the base.

---

## 14. Template Unions

Unions can be parameterized with template type or value parameters:

```k
template<typename T>
union Optional {
    value: T;
    empty: byte;
}
```

### 14.1 Instantiation

```k
opt: Optional<int>;
opt.value = 42;
```

Each distinct set of template arguments produces a separate union type
(monomorphization), with its own Kind enum and discriminant numbering.

### 14.2 Template Unions in Template Structs

A union may be nested inside a template struct. During instantiation, the
union's alternatives have their types substituted along with the rest of the
enclosing struct:

```k
template<typename T>
struct Wrapper {
    union Storage {
        val: T;
        err: int;
    }
    _storage: Storage;
}

w: Wrapper<double>;
w._storage.val = 3.14;     // type of 'val' is double
```

### 14.3 Cross-Module Template Unions

Template union definitions are exported to `.kdi` files including their template
parameters and alternative declarations. Importing modules can instantiate
them with their own type arguments.

### 14.4 Restrictions

- Template unions cannot have an inheritance clause.

---

## 15. Cross-Module Export and Import

Union types are exported in `.kdi` files and can be imported by other modules:

```k
// Module A
module mylib;
union Result {
    ok: int;
    err: const char[]&;
}
```

```k
// Module B
module consumer;
import mylib;

check() : int {
    r: mylib::Result;
    r.ok = 0;
    return r.ok;
}
```

- Union layout (discriminant + storage size) is preserved across module
  boundaries. A missing or invalid layout is a compile-time error.
- A private union nested in an exported struct or class is cleaned up by that
  aggregate's exported destructor; the importing module never inspects it. An
  imported aggregate with such hidden resources and no exported copy constructor
  is not copyable: copying it is a compile-time error, and copying a union that
  holds it raises the `UCOP` fatal error.
- Template unions can also be exported and instantiated by importing modules.
- Union inheritance and polymorphic base relationships are preserved in KDI: a derived
  or polymorphic union's base is recorded and resolved at import time.

---

## 16. Restrictions

The following are **not** allowed inside a union body:

| Feature | Allowed? |
|---------|----------|
| Alternatives (typed members) | ✓ |
| Functions / methods | ✗ |
| Constructors | ✗ |
| Destructors | ✗ |
| Nested types (struct, class, enum, union) | ✗ |
| Static members | ✗ |
| Base type other than union, class, or interface | ✗ |
| Multiple base types | ✗ |
| Drain addresser (`#`) on alternative types | ✗ |
| Template union with inheritance / base clause | ✗ |

---

## See Also

- [Enumerations](../enums/enums.md) — related discriminated type concept
- [Templates](../templates/templates.md) — template parameters for unions
- [Nested Structures](../structs/nested.md) — nesting unions inside aggregates

---

*This specification describes the current state of unions as implemented by the K compiler.*
